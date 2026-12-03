#include "avi_acm.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>

namespace
{
constexpr WORD wave_format_ac3 = 0x2000;

bool convert_acm(HACMSTREAM stream, BYTE *source, DWORD amount, DWORD flags, DWORD &used,
                 std::vector<BYTE> &output)
{
    DWORD capacity = 0;
    if (acmStreamSize(stream, amount, &capacity, ACM_STREAMSIZEF_SOURCE) != MMSYSERR_NOERROR || !capacity)
        return false;

    output.resize(capacity);
    ACMSTREAMHEADER header{};
    header.cbStruct = sizeof(header);
    header.pbSrc = source;
    header.cbSrcLength = amount;
    header.pbDst = output.data();
    header.cbDstLength = capacity;
    if (acmStreamPrepareHeader(stream, &header, 0) != MMSYSERR_NOERROR)
        return false;

    const auto result = acmStreamConvert(stream, &header, flags | ACM_STREAMCONVERTF_BLOCKALIGN);
    const auto unprepared = acmStreamUnprepareHeader(stream, &header, 0);
    if (result != MMSYSERR_NOERROR || unprepared != MMSYSERR_NOERROR ||
        header.cbSrcLengthUsed > amount || header.cbDstLengthUsed > capacity)
        return false;

    used = header.cbSrcLengthUsed;
    output.resize(header.cbDstLengthUsed);
    return true;
}

bool transcode_probe(WAVEFORMATEX &source, WAVEFORMATEX &destination, BYTE *input, DWORD size,
                     DWORD chunk_size, std::vector<BYTE> &output)
{
    HACMSTREAM probe = nullptr;
    if (acmStreamOpen(&probe, nullptr, &source, &destination, nullptr, 0, 0,
                      ACM_STREAMOPENF_NONREALTIME) != MMSYSERR_NOERROR)
        return false;
    DWORD offset = 0;
    std::vector<BYTE> converted;
    while (offset < size)
    {
        const DWORD amount = std::min(chunk_size, size - offset);
        const DWORD flags = (offset ? 0 : ACM_STREAMCONVERTF_START) |
                            (amount == size - offset ? ACM_STREAMCONVERTF_END : 0);
        DWORD used = 0;
        if (!convert_acm(probe, input + offset, amount, flags, used, converted) || !used)
            break;
        offset += used;
        output.insert(output.end(), converted.begin(), converted.end());
    }
    acmStreamClose(probe, 0);
    return offset == size && !output.empty();
}

unsigned measure_codec_delay(WAVEFORMATEX pcm, WAVEFORMATEX &codec, unsigned block_samples)
{
    if (pcm.wBitsPerSample != 16 || !pcm.nChannels || pcm.nBlockAlign != pcm.nChannels * sizeof(std::int16_t) ||
        !block_samples || block_samples > pcm.nSamplesPerSec / 4)
        return 0;

    // A deterministic broadband marker avoids ambiguous offsets from a periodic tone.
    constexpr unsigned marker_size = 512;
    const unsigned window = (std::max(marker_size, block_samples) + block_samples - 1) / block_samples * block_samples;
    const unsigned search = std::max<unsigned>(window * 6, pcm.nSamplesPerSec / 10);
    const unsigned marker_start = window * 3;
    const unsigned probe_frames = (marker_start + search + window * 3 + block_samples - 1) / block_samples * block_samples;
    std::vector<std::int16_t> source(probe_frames * pcm.nChannels);
    std::uint32_t random = 1;
    std::int64_t source_energy = 0;
    for (unsigned i = 0; i < marker_size; ++i)
    {
        random = random * 1664525u + 1013904223u;
        const auto sample = static_cast<int>(random >> 17) - 16384;
        source_energy += sample * sample;
        std::fill_n(source.data() + (marker_start + i) * pcm.nChannels, pcm.nChannels, sample);
    }

    std::vector<BYTE> encoded, decoded;
    if (!transcode_probe(pcm, codec, reinterpret_cast<BYTE *>(source.data()),
                         static_cast<DWORD>(source.size() * sizeof(source[0])), window * pcm.nBlockAlign, encoded) ||
        !transcode_probe(codec, pcm, encoded.data(), static_cast<DWORD>(encoded.size()),
                         static_cast<DWORD>(encoded.size()), decoded))
        return 0;

    const auto frames = decoded.size() / pcm.nBlockAlign;
    if (frames < marker_start + marker_size)
        return 0;
    const auto limit = std::min<std::size_t>(search, frames - marker_start - marker_size);
    std::int64_t strongest = 0, strongest_energy = 0;
    unsigned delay = 0;
    for (unsigned offset = 0; offset <= limit; ++offset)
    {
        std::int64_t correlation = 0, energy = 0;
        for (unsigned i = 0; i < marker_size; ++i)
        {
            std::int16_t sample;
            std::memcpy(&sample, decoded.data() + (marker_start + offset + i) * pcm.nBlockAlign, sizeof(sample));
            correlation += int(sample) * source[(marker_start + i) * pcm.nChannels];
            energy += int(sample) * sample;
        }
        if (correlation > strongest)
        {
            strongest = correlation;
            strongest_energy = energy;
            delay = offset;
        }
    }
    // Require a normalized correlation of at least one half before using the estimate.
    return 4.0 * strongest * strongest > double(source_energy) * strongest_energy ? delay : 0;
}

unsigned mp3_frame_size(const BYTE *header, unsigned expected_rate)
{
    const unsigned version = (header[1] >> 3) & 3;
    const unsigned layer = (header[1] >> 1) & 3;
    const unsigned bitrate_index = header[2] >> 4;
    const unsigned rate_index = (header[2] >> 2) & 3;
    if (header[0] != 0xff || (header[1] & 0xe0) != 0xe0 || layer != 1 || version == 1 ||
        bitrate_index == 0 || bitrate_index == 15 || rate_index == 3)
        return 0;

    constexpr unsigned rates[] = {44100, 48000, 32000};
    constexpr unsigned bitrates[][15] = {
        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
        {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}
    };
    const bool mpeg1 = version == 3;
    const unsigned rate = rates[rate_index] >> (mpeg1 ? 0 : version == 2 ? 1 : 2);
    if (rate != expected_rate)
        return 0;
    return (mpeg1 ? 144000 : 72000) * bitrates[mpeg1][bitrate_index] / rate + ((header[2] >> 1) & 1);
}

unsigned ac3_frame_size(const BYTE *header, unsigned expected_rate)
{
    const unsigned rate_index = header[4] >> 6;
    const unsigned frame_size_code = header[4] & 63;
    constexpr unsigned rates[] = {48000, 44100, 32000};
    constexpr unsigned bitrates[] = {32, 40, 48, 56, 64, 80, 96, 112, 128, 160,
                                    192, 224, 256, 320, 384, 448, 512, 576, 640};
    if (header[0] != 0x0b || header[1] != 0x77 || rate_index >= 3 || frame_size_code >= 38 ||
        rates[rate_index] != expected_rate)
        return 0;
    const unsigned bitrate = bitrates[frame_size_code / 2];
    if (rate_index == 1)
        return (320 * bitrate / 147 + (frame_size_code & 1)) * 2;
    return bitrate * (rate_index == 0 ? 4 : 6);
}
}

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
        MessageBox(parent, TEXT("ACM could not open the selected audio format for this recording."),
                   dialog.pszTitle, MB_OK | MB_ICONWARNING);
    }
}

bool AviAcmEncoder::open(const WAVEFORMATEX &pcm, WAVEFORMATEX &selected)
{
    if (!selected.nBlockAlign || !selected.nAvgBytesPerSec || selected.nChannels != pcm.nChannels ||
        selected.nSamplesPerSec != pcm.nSamplesPerSec)
        return false;

    WORD samples_per_block = 0;
    const bool mp3 = selected.wFormatTag == WAVE_FORMAT_MPEGLAYER3;
    const bool ac3 = selected.wFormatTag == wave_format_ac3;
    const auto *format = reinterpret_cast<const BYTE *>(&selected);
    if (selected.wFormatTag == WAVE_FORMAT_ADPCM || selected.wFormatTag == WAVE_FORMAT_DVI_ADPCM)
    {
        if (selected.cbSize < (selected.wFormatTag == WAVE_FORMAT_ADPCM ? 2 : 1) * sizeof(WORD))
            return false;
        std::memcpy(&samples_per_block, format + sizeof(selected), sizeof(samples_per_block));
        if (!samples_per_block)
            return false;
    }
    else if (mp3)
        samples_per_block = selected.nSamplesPerSec >= 32000 ? 1152 : 576;
    else if (ac3)
        samples_per_block = 1536;

    const bool direct_pcm = selected.wFormatTag == WAVE_FORMAT_PCM &&
                            selected.wBitsPerSample == pcm.wBitsPerSample && selected.nBlockAlign == pcm.nBlockAlign;
    codec_delay = 0;
    pcm_sample_size = pcm.nBlockAlign;
    if (!direct_pcm)
    {
        const auto byte_clock_samples = (std::uint64_t(selected.nBlockAlign) * pcm.nSamplesPerSec +
                                         selected.nAvgBytesPerSec / 2) / selected.nAvgBytesPerSec;
        const auto probe_block = samples_per_block ? samples_per_block :
                                 static_cast<unsigned>(std::max<std::uint64_t>(1, byte_clock_samples));
        codec_delay = measure_codec_delay(pcm, selected, probe_block);
    }
    if (!direct_pcm)
    {
        input_format = pcm;
        codec_format.assign(format, format + sizeof(selected) + selected.cbSize);
        if (acmStreamOpen(&stream, nullptr, &input_format, reinterpret_cast<WAVEFORMATEX *>(codec_format.data()), nullptr, 0, 0,
                          ACM_STREAMOPENF_NONREALTIME) != MMSYSERR_NOERROR)
            return false;
    }

    input_block = pcm.nBlockAlign;
    if (samples_per_block)
        input_block *= samples_per_block;
    else if (stream)
    {
        DWORD source_size = 0;
        if (acmStreamSize(stream, selected.nBlockAlign, &source_size, ACM_STREAMSIZEF_DESTINATION) == MMSYSERR_NOERROR &&
            source_size && source_size <= pcm.nAvgBytesPerSec / 10)
            input_block = (source_size + pcm.nBlockAlign - 1) / pcm.nBlockAlign * pcm.nBlockAlign;
    }
    minimum_input = std::max<std::size_t>(pcm.nAvgBytesPerSec / 40, input_block * 2);
    format_tag = selected.wFormatTag;
    // Known codec frames carry an exact sample count. Other ACM formats use the WAVE byte clock.
    output.scale = samples_per_block ? samples_per_block : selected.nBlockAlign;
    output.rate = samples_per_block ? selected.nSamplesPerSec : selected.nAvgBytesPerSec;
    output.sample_size = mp3 || ac3 ? 0 : selected.nBlockAlign;
    output.suggested_size = std::max<DWORD>(selected.nBlockAlign, selected.nAvgBytesPerSec / 50);
    output.format.assign(format, format + sizeof(selected) + selected.cbSize);
    if (mp3 || ac3)
    {
        // Give AVI readers a block alignment that treats each variable-sized packet as one sample.
        const unsigned max_frame = mp3 ? (selected.nSamplesPerSec >= 32000 ? 144000 * 320 : 72000 * 160) /
                                        selected.nSamplesPerSec + 1 :
                                        640 * 192000 / selected.nSamplesPerSec + 2;
        const WORD alignment = static_cast<WORD>(std::max<unsigned>(selected.nBlockAlign, max_frame));
        std::memcpy(output.format.data() + offsetof(WAVEFORMATEX, nBlockAlign), &alignment, sizeof(alignment));
        output.suggested_size = std::max<DWORD>(output.suggested_size, alignment);
    }
    return true;
}

bool AviAcmEncoder::restart()
{
    pending.clear();
    encoded.clear();
    started = false;
    if (!stream)
        return true;
    if (acmStreamClose(stream, 0) != MMSYSERR_NOERROR)
        return false;
    stream = nullptr;
    return acmStreamOpen(&stream, nullptr, &input_format, reinterpret_cast<WAVEFORMATEX *>(codec_format.data()),
                         nullptr, 0, 0, ACM_STREAMOPENF_NONREALTIME) == MMSYSERR_NOERROR;
}

bool AviAcmEncoder::append(const void *pcm, std::size_t size, AviWriter &writer)
{
    if (!input_block || !pcm || size > std::numeric_limits<DWORD>::max())
        return false;
    if (!stream)
        return writer.audio(pcm, static_cast<DWORD>(size));
    const auto *bytes = static_cast<const BYTE *>(pcm);
    pending.insert(pending.end(), bytes, bytes + size);
    return pending.size() < minimum_input || convert(writer, false);
}

bool AviAcmEncoder::finish(AviWriter &writer)
{
    if (!stream || pending.empty())
        return encoded.empty();
    // Preserve the last input samples through delayed encoders and round to whole codec blocks.
    std::size_t padding = std::size_t(codec_delay) * pcm_sample_size;
    if (format_tag == WAVE_FORMAT_MPEGLAYER3)
        padding = std::max(padding, input_block * 3);
    else if (format_tag == wave_format_ac3)
        padding = std::max(padding, input_block);
    const auto size = pending.size() + padding;
    pending.resize((size + input_block - 1) / input_block * input_block);
    return convert(writer, true) && encoded.empty();
}

bool AviAcmEncoder::convert(AviWriter &writer, bool end)
{
    // Retain input for the END call, including when capture stops exactly on a block boundary.
    const auto reserved = end ? 0 : input_block;
    while (pending.size() >= input_block + reserved)
    {
        const auto amount = pending.size() / input_block * input_block - reserved;
        if (amount > std::numeric_limits<DWORD>::max())
            return false;

        const DWORD flags = (started ? 0 : ACM_STREAMCONVERTF_START) |
                            (end ? ACM_STREAMCONVERTF_END : 0);
        DWORD used = 0;
        if (!convert_acm(stream, pending.data(), static_cast<DWORD>(amount), flags, used, compressed))
            return false;

        started = true;
        pending.erase(pending.begin(), pending.begin() + used);
        if (!write_encoded(writer, static_cast<DWORD>(compressed.size())))
            return false;
        if (!used)
            return !end && pending.size() < minimum_input * 40;
    }
    return !end || pending.empty();
}

bool AviAcmEncoder::write_encoded(AviWriter &writer, DWORD size)
{
    if (!size)
        return true;
    if (output.sample_size && encoded.empty() && size % output.sample_size == 0)
        return writer.audio(compressed.data(), size);

    encoded.insert(encoded.end(), compressed.begin(), compressed.begin() + size);
    if (output.sample_size)
    {
        const auto complete = encoded.size() - encoded.size() % output.sample_size;
        if (complete && !writer.audio(encoded.data(), static_cast<DWORD>(complete)))
            return false;
        encoded.erase(encoded.begin(), encoded.begin() + complete);
        return true;
    }
    const bool mp3 = format_tag == WAVE_FORMAT_MPEGLAYER3;
    const unsigned header_size = mp3 ? 4 : 5;
    std::size_t start = 0;
    while (encoded.size() - start >= header_size)
    {
        const auto *frame = encoded.data() + start;
        const unsigned length = mp3 ? mp3_frame_size(frame, output.rate) : ac3_frame_size(frame, output.rate);
        if (!length)
            return false;
        if (length > encoded.size() - start)
            break;
        if (!writer.audio(frame, length))
            return false;
        start += length;
    }
    encoded.erase(encoded.begin(), encoded.begin() + start);
    return true;
}
