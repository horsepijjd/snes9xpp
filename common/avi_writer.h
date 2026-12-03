#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

constexpr std::uint32_t AviTag(char a, char b, char c, char d)
{
    return std::uint32_t(a) | (std::uint32_t(b) << 8) |
           (std::uint32_t(c) << 16) | (std::uint32_t(d) << 24);
}

struct AviStream
{
    std::uint32_t handler = 0;
    std::uint32_t scale = 1;
    std::uint32_t rate = 0;
    std::uint32_t sample_size = 0;
    std::uint32_t suggested_size = 0;
    std::vector<std::uint8_t> format;
    std::uint32_t start = 0;
};

class AviWriter
{
public:
    AviWriter() = default;
    AviWriter(const AviWriter &) = delete;
    AviWriter &operator=(const AviWriter &) = delete;
    ~AviWriter();

    // Takes ownership of the file, including on failure.
    bool open(FILE *file, int width, int height, const AviStream &video, const AviStream *audio,
              std::uint32_t riff_limit = 1024u * 1024 * 1024, bool use_opendml = true);
    bool video(const void *data, std::uint32_t size, bool keyframe = true);
    bool audio(const void *data, std::uint32_t size);
    bool close();
    bool good() const { return file && !failed; }
    std::uint32_t video_frames() const { return tracks[0].units; }
    bool legacy_split_due(std::uint32_t next_video_size) const;

private:
    using Offset = std::int64_t;

    struct IndexEntry
    {
        std::uint32_t stream;
        std::uint32_t offset;
        std::uint32_t size;
        bool keyframe;
    };

    struct Track
    {
        std::uint32_t tag = 0;
        std::uint32_t units = 0;
        std::uint32_t segment_units = 0;
        std::uint32_t segment_packets = 0;
        std::uint32_t sample_size = 0;
        std::uint32_t indexes = 0;
        Offset length = 0;
        Offset index_count = 0;
        Offset index_entries = 0;
    };

    FILE *file = nullptr;
    bool failed = false;
    bool first_riff = true;
    bool opendml = true;
    int track_count = 0;
    std::uint32_t segment_limit = 0;
    Offset riff_begin = 0;
    Offset riff = 0;
    Offset movi = 0;
    Offset legacy_frames = 0;
    Offset total_frames = 0;
    std::array<Track, 2> tracks{};
    std::vector<IndexEntry> entries;

    Offset position();
    bool seek(Offset offset);
    void write(const void *data, std::size_t size);
    void word(std::uint16_t value);
    void dword(std::uint32_t value);
    void qword(std::uint64_t value);
    Offset chunk(std::uint32_t id);
    void finish_chunk(Offset offset);
    void patch(Offset offset, std::uint32_t value);
    void begin_segment();
    void finish_segment();
    void stream_header(int stream, const AviStream &format, int width, int height);
    bool append(unsigned stream, const void *data, std::uint32_t size, bool keyframe);
};
