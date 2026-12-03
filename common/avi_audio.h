#pragma once

#include <cstdint>
#include <vector>

inline void AviRetimeStereo(const std::int16_t *source, std::size_t frames,
                            std::int16_t *dest, std::size_t requested)
{
    if (!requested)
        return;
    for (std::size_t frame = 0; frame < requested; ++frame)
    {
        const auto position = frame * frames;
        const auto index = position / requested;
        const auto fraction = std::int64_t(position % requested);
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto first = frames ? source[index * 2 + channel] : 0;
            const auto second = index + 1 < frames ? source[(index + 1) * 2 + channel] : first;
            dest[frame * 2 + channel] = first + (second - first) * fraction / std::int64_t(requested);
        }
    }
}
