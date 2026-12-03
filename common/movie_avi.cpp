#include "movie_avi.h"

#include "apu/apu.h"
#include "avi_audio.h"
#include "avi_writer.h"
#include "display.h"
#include "movie.h"
#include "pixform.h"
#include "snapshot.h"

#ifdef NATIVE_KAILLERA
#include "kaillera/native.h"
#endif

#ifdef ZLIB
#include <zlib.h>
#endif

#include <algorithm>

namespace
{
using Bytes = std::vector<uint8>;
constexpr unsigned video_width = SNES_WIDTH;
constexpr unsigned stereo_block_size = 256;
constexpr unsigned frames_per_block = stereo_block_size - 7;

struct ImaChannel
{
    int predictor = 0;
    int index = 0;

    uint8 encode(int sample);
};

struct MovieAvi
{
    AviWriter writer;
    MovieAviOptions options;
    unsigned height = 0;
    unsigned fps = 0;
    unsigned sample_rate = 0;
    uint64 sample_frames = 0;
    bool dynamic_rate = false;
    ImaChannel channels[2]{};
    std::vector<int16> frame_audio;
    std::vector<int16> pending_audio;
    std::vector<int16> timed_audio;
    Bytes pixels;
    Bytes compressed;

    bool audio_block();
};

MovieAvi avi;

void append_le(Bytes &out, uint32 value, int size)
{
    for (int i = 0; i < size; ++i)
        out.push_back(value >> (8 * i));
}

uint8 ImaChannel::encode(int sample)
{
    // IMA ADPCM step sizes and adaptation factors.
    constexpr int steps[] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34,
        37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157,
        173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
        658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
        2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
        5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
        15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
    };
    constexpr int adjustment[] = {-1, -1, -1, -1, 2, 4, 6, 8};
    const int step = steps[index];
    const int difference = sample - predictor;
    const int magnitude = std::min(7, std::abs(difference) * 4 / step);
    const int change = (2 * magnitude + 1) * step / 8;
    predictor = std::max(-32768, std::min(32767, predictor + (difference < 0 ? -change : change)));
    index = std::max(0, std::min(88, index + adjustment[magnitude]));
    return magnitude | (difference < 0 ? 8 : 0);
}

bool MovieAvi::audio_block()
{
    uint8 block[stereo_block_size];
    for (unsigned side = 0; side < 2; ++side)
    {
        auto &state = channels[side];
        state.predictor = pending_audio[side];
        block[side * 4] = uint8(state.predictor);
        block[side * 4 + 1] = uint16(state.predictor) >> 8;
        block[side * 4 + 2] = state.index;
        block[side * 4 + 3] = 0;
    }
    unsigned offset = 8;
    for (unsigned frame = 1; frame < frames_per_block; frame += 8)
    {
        for (unsigned side = 0; side < 2; ++side)
        {
            auto &state = channels[side];
            for (unsigned i = 0; i < 8; i += 2)
            {
                const auto sample = (frame + i) * 2 + side;
                const auto low = state.encode(pending_audio[sample]);
                const auto high = state.encode(pending_audio[sample + 2]);
                block[offset++] = low | (high << 4);
            }
        }
    }
    pending_audio.erase(pending_audio.begin(), pending_audio.begin() + frames_per_block * 2);
    return writer.audio(block, sizeof(block));
}

#ifdef ZLIB
void append_be(Bytes &out, uint32 value)
{
    for (int i = 3; i >= 0; --i)
        out.push_back(value >> (8 * i));
}

void png_chunk(Bytes &out, const char *type, const uint8 *data, size_t size)
{
    append_be(out, size);
    const auto start = out.size();
    out.insert(out.end(), type, type + 4);
    if (size)
        out.insert(out.end(), data, data + size);
    append_be(out, crc32(0, out.data() + start, size + 4));
}

bool encode_png()
{
    Bytes png_header;
    append_be(png_header, video_width);
    append_be(png_header, avi.height);
    png_header.insert(png_header.end(), {8, 2, 0, 0, 0}); // RGB, 8 bits per channel

    uLongf length = compressBound(avi.pixels.size());
    avi.compressed.resize(length);
    if (compress2(avi.compressed.data(), &length, avi.pixels.data(), avi.pixels.size(), Z_BEST_SPEED) != Z_OK)
        return false;

    Bytes packet = {137, 80, 78, 71, 13, 10, 26, 10};
    png_chunk(packet, "IHDR", png_header.data(), png_header.size());
    png_chunk(packet, "IDAT", avi.compressed.data(), length);
    png_chunk(packet, "IEND", nullptr, 0);
    return avi.writer.video(packet.data(), packet.size());
}
#endif

AviStream video_format()
{
    AviStream video;
    video.rate = avi.fps;
    video.suggested_size = video_width * avi.height * 3;
    video.handler = avi.options.compress_video ? AviTag('M', 'P', 'N', 'G') : AviTag('D', 'I', 'B', ' ');
    const uint32 compression = avi.options.compress_video ? video.handler : 0;
    append_le(video.format, 40, 4);
    append_le(video.format, video_width, 4);
    append_le(video.format, avi.height, 4);
    append_le(video.format, 1, 2);
    append_le(video.format, 24, 2);
    append_le(video.format, compression, 4);
    append_le(video.format, video.suggested_size, 4);
    video.format.resize(40);
    return video;
}

AviStream audio_format()
{
    const bool compress = avi.options.compress_audio;
    AviStream audio;
    audio.rate = avi.sample_rate;
    audio.scale = compress ? frames_per_block : 1;
    audio.sample_size = compress ? stereo_block_size : 4;
    const auto bytes_per_second = audio.rate * audio.sample_size / audio.scale;
    audio.suggested_size = compress ? stereo_block_size : bytes_per_second / 50;
    append_le(audio.format, compress ? 0x11 : 1, 2); // IMA ADPCM or PCM
    append_le(audio.format, 2, 2);
    append_le(audio.format, avi.sample_rate, 4);
    append_le(audio.format, bytes_per_second, 4);
    append_le(audio.format, audio.sample_size, 2);
    append_le(audio.format, compress ? 4 : 16, 2);
    if (compress)
    {
        append_le(audio.format, 2, 2); // extra format bytes
        append_le(audio.format, frames_per_block, 2);
    }
    return audio;
}

void close_export(bool complete)
{
    const bool closed = avi.writer.close();
    Settings.DynamicRateControl = avi.dynamic_rate;
    S9xSetInfoString(complete && closed ? "AVI export complete." : "AVI export stopped after a write error.");
}
}

bool S9xMovieExportAVI(const char *movie, const char *filename, MovieAviOptions options)
{
    if (!movie || !filename || !*filename || strcmp(movie, filename) == 0 || S9xMovieAVIActive() ||
        Settings.StopEmulation || Settings.NetPlay || !Settings.SoundPlaybackRate)
        return false;
#ifdef NATIVE_KAILLERA
    if (S9xKailleraIsActive())
        return false;
#endif
    if (S9xMovieOpen(movie, true) != SUCCESS)
        return false;

#ifndef ZLIB
    options.compress_video = false;
#endif
    avi.options = options;
    avi.height = Settings.ShowOverscan ? SNES_HEIGHT_EXTENDED : SNES_HEIGHT;
    avi.fps = Settings.PAL ? 50 : 60;
    avi.sample_rate = Settings.SoundPlaybackRate;
    avi.sample_frames = 0;
    for (auto &channel : avi.channels)
        channel = {};
    avi.frame_audio.clear();
    avi.pending_audio.clear();
    const auto video = video_format();
    const auto audio = audio_format();
    if (!avi.writer.open(fopen(filename, "wb"), video_width, avi.height, video, &audio))
    {
        S9xMovieStop(true);
        return false;
    }

    avi.dynamic_rate = Settings.DynamicRateControl;
    Settings.DynamicRateControl = false;
    S9xClearSamples();
    IPPU.RenderThisFrame = true;
    return true;
}

bool S9xMovieAVIActive()
{
    return avi.writer.good();
}

void S9xMovieAVIFinish()
{
    if (!S9xMovieAVIActive())
        return;

    // An IMA block is indivisible. Pad only the final block, never individual frames.
    if (!avi.pending_audio.empty())
    {
        avi.pending_audio.resize(frames_per_block * 2);
        if (!avi.audio_block())
        {
            close_export(false);
            return;
        }
    }
    close_export(true);
}

void S9xMovieAVIFrame(const uint16 *pixels, int pitch, int source_width, int source_height)
{
    if (source_width < (int)video_width || source_height <= 0)
        return;

    const bool hires = source_height > SNES_HEIGHT_EXTENDED;
    const unsigned lines = hires ? source_height / 2 : source_height;
    const unsigned step_y = hires ? 2 : 1;
    const unsigned step_x = source_width > (int)video_width ? 2 : 1;
    const unsigned top = lines > avi.height ? (lines - avi.height) / 2 : 0;
    const unsigned padded = lines < avi.height ? (avi.height - lines) / 2 : 0;
    const bool compress_video = avi.options.compress_video;
    const unsigned row_size = video_width * 3 + compress_video;
    avi.pixels.assign(row_size * avi.height, 0);
    for (unsigned y = 0; y < avi.height && y + top < lines && y + padded < avi.height; ++y)
    {
        const uint16 *line = pixels + (y + top) * step_y * pitch;
        const unsigned row = compress_video ? y + padded : avi.height - y - padded - 1;
        uint8 *dest = avi.pixels.data() + row * row_size;
        if (compress_video)
            *dest++ = 1; // PNG Sub row filter
        unsigned prev_red = 0, prev_green = 0, prev_blue = 0;
        for (unsigned x = 0; x < video_width; ++x)
        {
            unsigned red, green, blue;
            DECOMPOSE_PIXEL(line[x * step_x], red, green, blue);
            red = (red << 3) | (red >> 2);
            green = (green << 3) | (green >> 2);
            blue = (blue << 3) | (blue >> 2);
            if (compress_video)
            {
                *dest++ = red - prev_red;
                *dest++ = green - prev_green;
                *dest++ = blue - prev_blue;
                prev_red = red;
                prev_green = green;
                prev_blue = blue;
            }
            else
            {
                *dest++ = blue;
                *dest++ = green;
                *dest++ = red;
            }
        }
    }

#ifdef ZLIB
    const bool wrote_video = compress_video ? encode_png() :
                             avi.writer.video(avi.pixels.data(), avi.pixels.size());
#else
    const bool wrote_video = avi.writer.video(avi.pixels.data(), avi.pixels.size());
#endif
    if (!wrote_video)
    {
        close_export(false);
        return;
    }

    S9xMovieAVISamples();
    const uint64 expected = uint64(avi.writer.video_frames()) * avi.sample_rate / avi.fps;
    const auto frames = static_cast<size_t>(expected - avi.sample_frames);
    avi.timed_audio.resize(frames * 2);
    AviRetimeStereo(avi.frame_audio.data(), avi.frame_audio.size() / 2, avi.timed_audio.data(), frames);
    avi.sample_frames = expected;
    avi.frame_audio.clear();
    if (!avi.options.compress_audio)
    {
        auto *bytes = reinterpret_cast<uint8 *>(avi.timed_audio.data());
        const size_t size = avi.timed_audio.size() * sizeof(int16);
#ifdef MSB_FIRST
        for (size_t i = 0; i < size; i += 2)
            std::swap(bytes[i], bytes[i + 1]);
#endif
        if (size && !avi.writer.audio(bytes, size))
            close_export(false);
        return;
    }
    avi.pending_audio.insert(avi.pending_audio.end(), avi.timed_audio.begin(), avi.timed_audio.end());
    while (avi.pending_audio.size() >= frames_per_block * 2)
    {
        if (!avi.audio_block())
        {
            close_export(false);
            return;
        }
    }
}

void S9xMovieAVISamples()
{
    const int count = S9xGetSampleCount() & ~1;
    if (count <= 0)
        return;

    const auto offset = avi.frame_audio.size();
    avi.frame_audio.resize(offset + count);
    const auto mute = Settings.Mute;
    Settings.Mute = false;
    const bool mixed = S9xMixSamples(reinterpret_cast<uint8 *>(avi.frame_audio.data() + offset), count);
    Settings.Mute = mute;
    if (!mixed)
        avi.frame_audio.resize(offset);
}
