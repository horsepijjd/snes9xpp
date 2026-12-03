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
    BITMAPINFO bitmap{};
    WAVEFORMATEX pcm{};
    COMPVARS compressor{};
    AviWriter writer;
    std::unique_ptr<AviAcmEncoder> audio;
};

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
                        bool compensate_mp3_delay, bool compensate_all_delays)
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
    AviStream video;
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
        const auto choice = avi->audio->choose(avi->pcm, parent, compensate_mp3_delay, compensate_all_delays);
        if (choice != MMSYSERR_NOERROR)
            return choice == ACMERR_CANCELED ? AVI_BEGIN_CANCELLED : AVI_BEGIN_FAILED;
        const auto delay = avi->audio->delay_samples();
        if (delay)
        {
            // AVI places video on whole-frame boundaries. Hold the first picture and add
            // only the remaining delay as silence, preserving the opening audio samples.
            const auto audio_clock = std::uint64_t(avi->pcm.nSamplesPerSec) * avi->scale;
            avi->initial_video_frames = static_cast<unsigned>((std::uint64_t(delay) * avi->fps + audio_clock - 1) /
                                                              audio_clock);
            avi->initial_audio_samples = static_cast<unsigned>(avi->initial_video_frames * audio_clock / avi->fps - delay);
        }
    }

    avi->valid = avi->writer.open(_tfopen(filename, TEXT("wb")), avi->bitmap.bmiHeader.biWidth,
                                  avi->bitmap.bmiHeader.biHeight, video,
                                  avi->audio ? &avi->audio->format() : nullptr);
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

void AVIAddVideoFrame(void *bitmap, AVIFile *avi)
{
    if (!avi->valid)
        return;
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
}

void AVIAddSoundSamples(void *pcm, int frames, AVIFile *avi)
{
    if (!avi->valid || !avi->sound_added || frames <= 0)
        return;
    const auto size = std::uint32_t(frames) * avi->pcm.nBlockAlign;
    avi->valid = avi->audio->append(pcm, size, avi->writer);
}
