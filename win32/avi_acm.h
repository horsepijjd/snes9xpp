#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <msacm.h>

#include "../common/avi_writer.h"

class AviAcmEncoder
{
public:
    ~AviAcmEncoder();
    MMRESULT choose(const WAVEFORMATEX &pcm, HWND parent);
    bool use_pcm(WAVEFORMATEX pcm) { return open(pcm, pcm); }
    bool restart();
    bool append(const void *pcm, std::size_t size, AviWriter &writer);
    bool finish(AviWriter &writer);
    const AviStream &format() const { return output; }
    unsigned delay_samples() const { return codec_delay; }

private:
    bool open(const WAVEFORMATEX &pcm, WAVEFORMATEX &selected);
    bool convert(AviWriter &writer, bool end);
    bool write_encoded(AviWriter &writer, DWORD size);
    HACMSTREAM stream = nullptr;
    WAVEFORMATEX input_format{};
    std::vector<BYTE> codec_format;
    AviStream output;
    unsigned codec_delay = 0;
    unsigned pcm_sample_size = 0;
    std::size_t input_block = 0;
    std::size_t minimum_input = 0;
    WORD format_tag = 0;
    bool started = false;
    std::vector<BYTE> pending;
    std::vector<BYTE> compressed;
    std::vector<BYTE> encoded;
};
