/*****************************************************************************\
     Snes9x - Portable Super Nintendo Entertainment System (TM) emulator.
                This file is licensed under the Snes9x License.
   For further information, consult the LICENSE file in the root directory.
\*****************************************************************************/

/*
  Win32 AVI Output module
  (c) 2004 blip
*/

#include "avi_acm.h"

#include <vfw.h>
#include <tchar.h>
#include <memory>
#include <string>

#include "AVIOutput.h"

struct AVIFile
{
    bool valid = false;
    bool video_added = false;
    bool sound_added = false;
    bool compressor_selected = false;
    bool compressing_video = false;
    int fps = 0;
    int scale = 0;
    unsigned initial_video_frames = 0;
    unsigned initial_audio_samples = 0;
    unsigned padding_frames = 0;
    unsigned padding_samples = 0;
    bool opendml = true;
    unsigned part = 1;
    std::basic_string<TCHAR> filename;
    BITMAPINFO bitmap{};
    WAVEFORMATEX pcm{};
    COMPVARS compressor{};
    AviStream video;
    AviWriter writer;
    std::unique_ptr<AviAcmEncoder> audio;
};

static bool open_part(AVIFile &avi)
{
    auto path = avi.filename;
    if (avi.part > 1)
    {
        const auto slash = path.find_last_of(TEXT("/\\"));
        const auto dot = path.find_last_of(TEXT('.'));
        const auto insert_at = dot != path.npos && (slash == path.npos || dot > slash) ? dot : path.size();
        TCHAR suffix[32];
        _stprintf_s(suffix, TEXT("_part%u"), avi.part);
        path.insert(insert_at, suffix);
    }
    constexpr std::uint32_t classic_limit = 2000u * 1024 * 1024;
    avi.initial_video_frames = avi.padding_frames;
    avi.initial_audio_samples = avi.padding_samples;
    return avi.writer.open(_tfopen(path.c_str(), avi.part == 1 ? TEXT("wb") : TEXT("wbx")),
                           avi.bitmap.bmiHeader.biWidth, avi.bitmap.bmiHeader.biHeight, avi.video,
                           avi.audio ? &avi.audio->format() : nullptr,
                           avi.opendml ? 1024u * 1024 * 1024 : classic_limit, avi.opendml);
}

static bool next_part(AVIFile &avi)
{
    const bool complete_audio = !avi.audio || avi.audio->finish(avi.writer);
    if (!avi.writer.close() || !complete_audio || (avi.audio && !avi.audio->restart()))
        return false;
    if (avi.compressing_video)
    {
        ICSeqCompressFrameEnd(&avi.compressor);
        avi.compressing_video = ICSeqCompressFrameStart(&avi.compressor, &avi.bitmap) != FALSE;
        if (!avi.compressing_video)
            return false;
    }
    ++avi.part;
    return open_part(avi);
}

void AVICreate(AVIFile **avi_out)
{
    *avi_out = new AVIFile;
}

bool AVIClose(AVIFile **avi_out)
{
    auto *avi = *avi_out;
    if (!avi)
        return true;
    const bool complete_audio = !avi->valid || !avi->audio || avi->audio->finish(avi->writer);
    const bool closed = avi->writer.close();
    if (avi->compressing_video)
        ICSeqCompressFrameEnd(&avi->compressor);
    if (avi->compressor_selected)
        ICCompressorFree(&avi->compressor);
    delete avi;
    *avi_out = nullptr;
    return complete_audio && closed;
}

void AVISetFramerate(int fps, int scale, AVIFile *avi)
{
    avi->fps = fps;
    avi->scale = scale;
}

void AVISetVideoFormat(const BITMAPINFOHEADER *bitmap, AVIFile *avi)
{
    avi->bitmap.bmiHeader = *bitmap;
    avi->video_added = true;
}

void AVISetSoundFormat(const WAVEFORMATEX *pcm, AVIFile *avi)
{
    avi->pcm = *pcm;
    avi->sound_added = true;
}

AviBeginResult AVIBegin(const TCHAR *filename, AVIFile *avi, HWND parent,
                        bool opendml, bool acm_compression, bool use_dwstart)
{
    if (!avi->video_added || avi->fps <= 0 || avi->scale <= 0)
        return AVI_BEGIN_FAILED;

    auto &compressor = avi->compressor;
    compressor.cbSize = sizeof(compressor);
    if (!ICCompressorChoose(parent, ICMF_CHOOSE_KEYFRAME | ICMF_CHOOSE_DATARATE,
                            &avi->bitmap, nullptr, &compressor, nullptr))
        return AVI_BEGIN_CANCELLED;
    avi->compressor_selected = true;

    const DWORD dib = AviTag('D', 'I', 'B', ' ');
    auto &video = avi->video;
    video.scale = avi->scale;
    video.rate = avi->fps;
    video.handler = dib;
    video.suggested_size = avi->bitmap.bmiHeader.biSizeImage;
    const auto *raw = reinterpret_cast<const BYTE *>(&avi->bitmap.bmiHeader);
    video.format.assign(raw, raw + sizeof(BITMAPINFOHEADER));

    if (compressor.hic && compressor.fccHandler && compressor.fccHandler != dib)
    {
        const auto size = ICCompressGetFormatSize(compressor.hic, &avi->bitmap.bmiHeader);
        if (size < sizeof(BITMAPINFOHEADER) || size > 1024 * 1024)
            return AVI_BEGIN_FAILED;
        video.format.resize(size);
        auto *compressed_format = reinterpret_cast<BITMAPINFOHEADER *>(video.format.data());
        if (ICCompressGetFormat(compressor.hic, &avi->bitmap.bmiHeader, compressed_format) != ICERR_OK ||
            !ICSeqCompressFrameStart(&compressor, &avi->bitmap))
            return AVI_BEGIN_FAILED;
        avi->compressing_video = true;
        video.handler = compressor.fccHandler;
        video.suggested_size = ICCompressGetSize(compressor.hic, &avi->bitmap.bmiHeader, compressed_format);
    }

    if (avi->sound_added)
    {
        avi->audio = std::make_unique<AviAcmEncoder>();
        const auto choice = acm_compression ? avi->audio->choose(avi->pcm, parent) :
            (avi->audio->use_pcm(avi->pcm) ? MMSYSERR_NOERROR : ACMERR_NOTPOSSIBLE);
        if (choice != MMSYSERR_NOERROR)
            return choice == ACMERR_CANCELED ? AVI_BEGIN_CANCELLED : AVI_BEGIN_FAILED;
        const auto delay = avi->audio->delay_samples();
        if (delay)
        {
            // Align the decoded audio to the next whole video frame. Use the AVI
            // stream start time or hold the first picture for AVI readers that ignore it.
            const auto audio_clock = std::uint64_t(avi->pcm.nSamplesPerSec) * avi->scale;
            const auto frames = static_cast<unsigned>((std::uint64_t(delay) * avi->fps + audio_clock - 1) / audio_clock);
            avi->padding_samples = static_cast<unsigned>(frames * audio_clock / avi->fps - delay);
            if (use_dwstart)
                video.start = frames;
            else
                avi->padding_frames = frames;
        }
    }

    avi->filename = filename;
    avi->opendml = opendml;
    avi->valid = open_part(*avi);
    return avi->valid ? AVI_BEGIN_STARTED : AVI_BEGIN_FAILED;
}

int AVIGetVideoFormat(const AVIFile *avi, const BITMAPINFOHEADER **format)
{
    const bool valid = avi->valid && avi->video_added;
    if (format)
        *format = valid ? &avi->bitmap.bmiHeader : nullptr;
    return valid;
}

int AVIGetSoundFormat(const AVIFile *avi, const WAVEFORMATEX **format)
{
    const bool valid = avi->valid && avi->sound_added;
    if (format)
        *format = valid ? &avi->pcm : nullptr;
    return valid;
}

bool AVIAddVideoFrame(void *bitmap, AVIFile *avi)
{
    if (!avi->valid)
        return false;
    if (avi->writer.legacy_split_due(avi->video.suggested_size) && !next_part(*avi))
        return avi->valid = false;
    if (avi->initial_audio_samples)
    {
        const std::vector<BYTE> silence(std::size_t(avi->initial_audio_samples) * avi->pcm.nBlockAlign);
        avi->valid = avi->audio->append(silence.data(), silence.size(), avi->writer);
        avi->initial_audio_samples = 0;
    }
    const unsigned copies = avi->initial_video_frames + 1;
    avi->initial_video_frames = 0;
    for (unsigned i = 0; i < copies && avi->valid; ++i)
    {
        if (avi->compressing_video)
        {
            LONG size = 0;
            BOOL keyframe = FALSE;
            const auto *bytes = ICSeqCompressFrame(&avi->compressor, 0, bitmap, &keyframe, &size);
            avi->valid = bytes && size >= 0 && avi->writer.video(bytes, size, size > 0 && keyframe != FALSE);
        }
        else
            avi->valid = avi->writer.video(bitmap, avi->bitmap.bmiHeader.biSizeImage);
    }
    return avi->valid;
}

bool AVIAddSoundSamples(void *pcm, int frames, AVIFile *avi)
{
    if (!avi->valid || !avi->sound_added || frames <= 0)
        return avi->valid;
    const auto size = std::uint32_t(frames) * avi->pcm.nBlockAlign;
    return avi->valid = avi->audio->append(pcm, size, avi->writer);
}
