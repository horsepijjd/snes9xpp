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
    bool append(const void *pcm, std::size_t size, AviWriter &writer);
    bool finish(AviWriter &writer);
    const AviStream &format() const { return output; }

private:
    bool open(const WAVEFORMATEX &pcm, WAVEFORMATEX &selected);
    bool convert(AviWriter &writer, bool end);
    HACMSTREAM stream = nullptr;
    AviStream output;
    std::size_t input_block = 0;
    bool started = false;
    std::vector<BYTE> pending;
    std::vector<BYTE> compressed;
};
