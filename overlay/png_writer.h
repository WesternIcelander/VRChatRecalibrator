#pragma once

// Writes 8-bit RGBA pixels to a PNG file with WIC (Windows Imaging Component).
// Shared by the overlay (texture dumps) and vrprobe (overlay image dumps).
// Initialises COM on the calling thread if needed.

#include <cstdint>
#include <filesystem>
#include <string>

namespace vrcr {

// `rgba`: width*height pixels, row stride `strideBytes` (>= width*4), top row first.
// The file is written to "<path>.tmp" and renamed over `path`, so a reader never
// sees a half-written PNG. Returns false and sets *error on failure.
bool WritePngRgba(const std::filesystem::path& path, const std::uint8_t* rgba, unsigned width,
                  unsigned height, unsigned strideBytes, std::string* error = nullptr);

} // namespace vrcr
