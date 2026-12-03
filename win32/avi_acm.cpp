#include "avi_acm.h"

#include <algorithm>
#include <cstring>
#include <limits>

AviAcmEncoder::~AviAcmEncoder()
{
    if (stream)
        acmStreamClose(stream, 0);
}

MMRESULT AviAcmEncoder::choose(const WAVEFORMATEX &pcm, HWND parent)
{
    DWORD capacity = 0;
    const auto result = acmMetrics(nullptr, ACM_METRIC_MAX_SIZE_FORMAT, &capacity);
    if (result != MMSYSERR_NOERROR)
        return result;
    if (capacity < sizeof(WAVEFORMATEX))
        return ACMERR_NOTPOSSIBLE;

    WAVEFORMATEX source = pcm;
    std::vector<BYTE> buffer(capacity);
    auto *selected = reinterpret_cast<WAVEFORMATEX *>(buffer.data());
    ACMFORMATCHOOSE dialog{};
    dialog.cbStruct = sizeof(dialog);
    dialog.hwndOwner = parent;
    dialog.pwfx = selected;
    dialog.pszTitle = TEXT("AVI Audio Compression");
    dialog.fdwStyle = ACMFORMATCHOOSE_STYLEF_INITTOWFXSTRUCT;
    dialog.fdwEnum = ACM_FORMATENUMF_CONVERT | ACM_FORMATENUMF_NSAMPLESPERSEC | ACM_FORMATENUMF_NCHANNELS;
    dialog.pwfxEnum = &source;

    for (;;)
    {
        *selected = pcm;
        dialog.cbwfx = capacity;
        const auto choice = acmFormatChoose(&dialog);
        if (choice != MMSYSERR_NOERROR)
            return choice;
        if (selected->wFormatTag == WAVE_FORMAT_PCM)
            selected->cbSize = 0;
        if (sizeof(*selected) + selected->cbSize <= buffer.size() && open(pcm, *selected))
            return MMSYSERR_NOERROR;
        MessageBox(parent, TEXT("The selected audio format cannot be used for synchronized AVI recording. ")
                           TEXT("Choose PCM or a supported ACM format."),
                   dialog.pszTitle, MB_OK | MB_ICONWARNING);
    }
}

bool AviAcmEncoder::open(const WAVEFORMATEX &pcm, WAVEFORMATEX &selected)
{
    if (!selected.nBlockAlign || selected.nChannels != pcm.nChannels ||
        selected.nSamplesPerSec != pcm.nSamplesPerSec)
        return false;

    // AVI stream time advances by a fixed number of PCM samples per output block.
    WORD samples_per_block = 1;
    const auto *format = reinterpret_cast<const BYTE *>(&selected);
    switch (selected.wFormatTag)
    {
    case WAVE_FORMAT_PCM:
    case WAVE_FORMAT_ALAW:
    case WAVE_FORMAT_MULAW:
        if (selected.nBlockAlign * 8 != selected.wBitsPerSample * selected.nChannels)
            return false;
        break;
    case WAVE_FORMAT_ADPCM:
    case WAVE_FORMAT_DVI_ADPCM:
        if (selected.cbSize < (selected.wFormatTag == WAVE_FORMAT_ADPCM ? 2 : 1) * sizeof(WORD))
            return false;
        std::memcpy(&samples_per_block, format + sizeof(selected), sizeof(samples_per_block));
        if (!samples_per_block)
            return false;
        break;
    default:
        return false;
    }

    const bool direct_pcm = selected.wFormatTag == WAVE_FORMAT_PCM &&
                            selected.wBitsPerSample == pcm.wBitsPerSample;
    if (!direct_pcm)
    {
        WAVEFORMATEX source = pcm;
        HACMSTREAM conversion = nullptr;
        if (acmStreamOpen(&conversion, nullptr, &source, &selected, nullptr, 0, 0,
                          ACM_STREAMOPENF_NONREALTIME) != MMSYSERR_NOERROR)
            return false;
        stream = conversion;
    }

    input_block = std::size_t(samples_per_block) * pcm.nBlockAlign;
    output.scale = samples_per_block;
    output.rate = selected.nSamplesPerSec;
    output.sample_size = selected.nBlockAlign;
    output.suggested_size = std::max<DWORD>(selected.nBlockAlign, selected.nAvgBytesPerSec / 50);
    output.format.assign(format, format + sizeof(selected) + selected.cbSize);
    return true;
}

bool AviAcmEncoder::append(const void *pcm, std::size_t size, AviWriter &writer)
{
    if (!input_block || !pcm || size > std::numeric_limits<DWORD>::max())
        return false;
    if (!stream)
        return writer.audio(pcm, static_cast<DWORD>(size));
    const auto *bytes = static_cast<const BYTE *>(pcm);
    pending.insert(pending.end(), bytes, bytes + size);
    return convert(writer, false);
}

bool AviAcmEncoder::finish(AviWriter &writer)
{
    if (pending.empty())
        return true;
    const auto remainder = pending.size() % input_block;
    if (remainder)
        pending.resize(pending.size() + input_block - remainder);
    return convert(writer, true);
}

bool AviAcmEncoder::convert(AviWriter &writer, bool end)
{
    const auto amount = pending.size() - pending.size() % input_block;
    if (!amount)
        return true;
    if (amount > std::numeric_limits<DWORD>::max())
        return false;

    DWORD capacity = 0;
    if (acmStreamSize(stream, static_cast<DWORD>(amount), &capacity, ACM_STREAMSIZEF_SOURCE) != MMSYSERR_NOERROR ||
        capacity == 0)
        return false;

    compressed.resize(capacity);
    ACMSTREAMHEADER header{};
    header.cbStruct = sizeof(header);
    header.pbSrc = pending.data();
    header.cbSrcLength = static_cast<DWORD>(amount);
    header.pbDst = compressed.data();
    header.cbDstLength = capacity;
    if (acmStreamPrepareHeader(stream, &header, 0) != MMSYSERR_NOERROR)
        return false;

    const DWORD flags = ACM_STREAMCONVERTF_BLOCKALIGN |
                        (started ? 0 : ACM_STREAMCONVERTF_START) |
                        (end ? ACM_STREAMCONVERTF_END : 0);
    const auto result = acmStreamConvert(stream, &header, flags);
    const auto unprepared = acmStreamUnprepareHeader(stream, &header, 0);
    if (result != MMSYSERR_NOERROR || unprepared != MMSYSERR_NOERROR ||
        header.cbSrcLengthUsed != amount || header.cbDstLengthUsed != amount / input_block * output.sample_size)
        return false;

    started = true;
    pending.erase(pending.begin(), pending.begin() + amount);
    return writer.audio(compressed.data(), header.cbDstLengthUsed);
}
