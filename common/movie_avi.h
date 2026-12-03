#pragma once

#include "port.h"

struct MovieAviOptions
{
    bool compress_video = true;
    bool compress_audio = true;
};

bool S9xMovieExportAVI(const char *movie, const char *filename, MovieAviOptions options);
bool S9xMovieAVIActive();
void S9xMovieAVIFinish();
void S9xMovieAVIFrame(const uint16 *pixels, int pitch, int width, int height);
void S9xMovieAVISamples();
