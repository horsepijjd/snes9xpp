"""Decode Snes9x AVI fixtures with FFmpeg and check picture/audio alignment."""

import argparse
import array
from fractions import Fraction
import json
import pathlib
import struct
import subprocess
import sys
import tempfile


ROOT = pathlib.Path(__file__).resolve().parents[1]
MARKS = (60, 200, 500)
FRAMES = 600


def run(*arguments):
    return subprocess.check_output(arguments)


def verify_sync(filename, sample_rate, fps, video_codec, audio_codec, block_samples, require_avix=False):
    info = json.loads(run("ffprobe", "-v", "error", "-show_streams", "-of", "json", filename))
    video, audio = info["streams"]
    assert video["codec_name"] == video_codec, video
    assert audio["codec_name"] == audio_codec, audio
    assert int(audio["sample_rate"]) == sample_rate, audio
    assert audio["channels"] == 2, audio
    assert int(video["nb_frames"]) == FRAMES, video
    assert Fraction(video["r_frame_rate"]) == fps, video
    assert abs(float(video["duration"]) - FRAMES / fps) < 0.001
    with open(filename, "rb") as file:
        header = file.read(12)
        assert header[:4] == b"RIFF" and header[8:] == b"AVI "
        file.seek(8 + struct.unpack_from("<I", header, 4)[0])
        if require_avix:
            assert file.read(12)[8:] == b"AVIX"

    rgb = run("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", filename,
              "-map", "0:v", "-vf", "scale=1:1", "-pix_fmt", "rgb24",
              "-f", "rawvideo", "-")
    assert len(rgb) == FRAMES * 3, len(rgb)
    assert tuple(index for index in range(FRAMES) if rgb[index * 3] > 128) == MARKS

    samples = array.array("h")
    samples.frombytes(run("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", filename,
                           "-map", "0:a", "-f", "s16le", "-"))
    if sys.byteorder == "big":
        samples.byteswap()

    expected = FRAMES * sample_rate // fps
    padding = len(samples) // 2 - expected
    assert 0 <= padding < block_samples, padding
    drift = []
    for frame in MARKS:
        position = frame * sample_rate // fps
        pulse = range(position - 8, position + 40)
        left = next(index for index in pulse if samples[index * 2] > 4000)
        right = next(index for index in pulse if samples[index * 2 + 1] < -4000)
        drift.append(max(abs(left - position), abs(right - position)))
    print(f"{pathlib.Path(filename).name}: {video_codec}, {sample_rate} Hz {audio_codec}, "
          f"{max(drift)}-sample maximum marker offset, {padding} samples of final padding.")

    if require_avix:
        seek_time = (MARKS[-1] - 0.25) / fps
        frame = run("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-ss", f"{seek_time:.6f}",
                    "-i", filename, "-map", "0:v", "-frames:v", "1", "-vf", "scale=1:1",
                    "-pix_fmt", "rgb24", "-f", "rawvideo", "-")
        assert frame[0] > 128, frame


def build_fixture(directory):
    source = directory / "fixture.cpp"
    source.write_text(r"""
#include "snes9x.h"
#include "apu/apu.h"
#include "common/movie_avi.h"
#include "movie.h"
#include "snapshot.h"

#include <array>
#include <cstdlib>

SSettings Settings;
InternalPPU IPPU;
int frame_number;
bool mixed;
void S9xSetInfoString(const char *) {}
int S9xMovieOpen(const char *, bool8) { return SUCCESS; }
void S9xMovieStop(bool8) {}
void S9xClearSamples() {}
int S9xGetSampleCount() { return mixed ? 0 : (775 + frame_number % 29) * 2; }
bool8 S9xMixSamples(uint8 *data, int count)
{
    mixed = true;
    auto *samples = reinterpret_cast<int16 *>(data);
    const bool marker = frame_number == 60 || frame_number == 200 || frame_number == 500;
    for (int i = 0; i < count; i += 2)
    {
        samples[i] = marker ? 14000 : 0;
        samples[i + 1] = marker ? -12000 : 0;
    }
    return true;
}
int main(int argc, char **argv)
{
    if (argc != 6)
        return 1;
    Settings.PAL = std::atoi(argv[2]);
    Settings.SoundPlaybackRate = std::atoi(argv[3]);
    if (!S9xMovieExportAVI("sample.smv", argv[1], {std::atoi(argv[4]) != 0, std::atoi(argv[5]) != 0}))
        return 2;

    std::array<uint16, 256 * 224> pixels{};
    for (frame_number = 0; frame_number < 600; ++frame_number)
    {
        const bool marker = frame_number == 60 || frame_number == 200 || frame_number == 500;
        pixels.fill(marker ? 0xffff : 0);
        mixed = false;
        S9xMovieAVISamples();
        S9xMovieAVIFrame(pixels.data(), 256, 256, 224);
        if (!S9xMovieAVIActive())
            return 3;
    }
    S9xMovieAVIFinish();
}
""")
    binary = directory / "fixture"
    subprocess.run(["c++", "-std=c++14", "-O2", "-DHAVE_STDINT_H", "-DZLIB", "-I", str(ROOT),
                    str(ROOT / "common/avi_writer.cpp"), str(ROOT / "common/movie_avi.cpp"),
                    str(source), "-lz", "-o", str(binary)], check=True)
    return binary


def verify_large_open_dml(directory):
    # Zero-filled video chunks become sparse extents so the test needs little disk space.
    source = directory / "large.cpp"
    source.write_text(r"""
#include "common/avi_writer.h"
#include <algorithm>
#include <fcntl.h>
#include <unistd.h>

struct SparseFile
{
    int fd;
    static ssize_t write(void *cookie, const char *data, size_t size)
    {
        const int fd = static_cast<SparseFile *>(cookie)->fd;
        if (size > 65536 && std::all_of(data, data + size, [](char ch) { return ch == 0; }))
            return lseek(fd, size, SEEK_CUR) < 0 ? -1 : static_cast<ssize_t>(size);
        return ::write(fd, data, size);
    }

    static int seek(void *cookie, off64_t *offset, int whence)
    {
        *offset = lseek(static_cast<SparseFile *>(cookie)->fd, *offset, whence);
        return *offset < 0 ? -1 : 0;
    }

    static int close(void *cookie)
    {
        return ::close(static_cast<SparseFile *>(cookie)->fd);
    }
};

void append(std::vector<uint8_t> &format, uint32_t value, int size = 4)
{
    for (int i = 0; i < size; ++i)
        format.push_back(value >> (8 * i));
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 1;
    SparseFile sink{open(argv[1], O_CREAT | O_EXCL | O_RDWR, 0600)};
    if (sink.fd < 0)
        return 2;
    FILE *output = fopencookie(&sink, "wb", {nullptr, SparseFile::write, SparseFile::seek, SparseFile::close});

    constexpr int width = 640, height = 480;
    AviStream video;
    video.handler = AviTag('D', 'I', 'B', ' ');
    video.rate = 60;
    video.suggested_size = width * height * 3;
    append(video.format, 40);
    append(video.format, width);
    append(video.format, height);
    append(video.format, 1, 2);
    append(video.format, 24, 2);
    append(video.format, 0);
    append(video.format, video.suggested_size);
    video.format.resize(40);

    AviWriter writer;
    if (!writer.open(output, width, height, video, nullptr))
        return 3;

    std::vector<uint8_t> frame(video.suggested_size);
    for (int i = 0; i < 6000; ++i)
    {
        if (i == 5999)
            std::fill(frame.begin(), frame.end(), 255);
        if (!writer.video(frame.data(), frame.size()))
            return 4;
    }
    return writer.close() ? 0 : 5;
}
""")
    fixture = directory / "large"
    subprocess.run(["c++", "-std=c++14", "-O2", "-I", str(ROOT),
                    str(ROOT / "common/avi_writer.cpp"), str(source), "-o", str(fixture)], check=True)
    avi = directory / "long.avi"
    subprocess.run([fixture, avi], check=True)
    extent = avi.stat()
    assert extent.st_size > 2**32
    assert extent.st_blocks * 512 < 80_000_000

    riff = []
    with avi.open("rb") as file:
        while file.tell() < extent.st_size:
            pos = file.tell()
            header = file.read(12)
            assert header[:4] == b"RIFF"
            riff.append((pos, header[8:]))
            file.seek(pos + 8 + struct.unpack_from("<I", header, 4)[0])
        assert file.tell() == extent.st_size

    assert riff[0][1] == b"AVI " and all(tag == b"AVIX" for _, tag in riff[1:])
    assert riff[-1][0] > 2**32
    assert list(directory.glob("*.avi")) == [avi]
    stream = json.loads(run("ffprobe", "-v", "error", "-show_streams",
                            "-of", "json", str(avi)))["streams"][0]
    assert int(stream["nb_frames"]) == 6000
    picture = run("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-ss", "99.98",
                  "-i", str(avi), "-frames:v", "1", "-vf", "scale=1:1",
                  "-pix_fmt", "rgb24", "-f", "rawvideo", "-")
    assert len(picture) == 3 and min(picture) > 240, picture
    print(f"One {extent.st_size / 2**30:.2f} GiB AVI with {len(riff) - 1} AVIX chunks. "
          "FFmpeg decoded the final frame after seeking beyond the 4 GiB boundary.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows", nargs=2, metavar=("AVI", "RATE"),
                        help="Verify a 600-frame, multi-RIFF Windows ACM marker fixture")
    parser.add_argument("--windows-audio", default="adpcm_ima_wav", metavar="CODEC",
                        help="FFmpeg name of the audio codec in the Windows fixture")
    parser.add_argument("--windows-block-samples", type=int, default=249, metavar="SAMPLES",
                        help="Number of PCM samples encoded in one Windows fixture block")
    parser.add_argument("--large-file", action="store_true",
                        help="Check a sparse AVI beyond 4 GiB in addition to the playback tests (Linux)")
    args = parser.parse_args()
    if args.windows:
        filename, rate = args.windows
        verify_sync(filename, int(rate), 60, "rawvideo", args.windows_audio,
                    args.windows_block_samples, require_avix=True)
        return

    with tempfile.TemporaryDirectory(prefix="snes9x-avi-") as temporary:
        directory = pathlib.Path(temporary)
        if args.large_file:
            verify_large_open_dml(directory)
        fixture = build_fixture(directory)
        for pal, rate, fps in ((0, 48000, 60), (1, 44100, 50)):
            for video, video_codec in ((1, "png"), (0, "rawvideo")):
                for audio, audio_codec, block in ((1, "adpcm_ima_wav", 249), (0, "pcm_s16le", 1)):
                    standard = "pal" if pal else "ntsc"
                    avi = directory / f"{standard}-{video_codec}-{audio_codec}.avi"
                    subprocess.run([fixture, avi, str(pal), str(rate), str(video), str(audio)], check=True)
                    verify_sync(str(avi), rate, fps, video_codec, audio_codec, block)
                    avi.unlink()


if __name__ == "__main__":
    main()
