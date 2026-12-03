#ifndef PICTOOLS_COMPRESSOR_H
#define PICTOOLS_COMPRESSOR_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pictools {

struct CompressOutput {
    std::vector<uint8_t> jpegBytes;
    size_t originalSize = 0;
    size_t newSize = 0;
    int qualityUsed = 0;
    int width = 0;
    int height = 0;
    std::string error;
};

/**
 * Compresses an uploaded JPG or PNG image so the resulting JPEG fits at or
 * just under targetKb kilobytes (1 KB = 1024 bytes).
 *
 * Strategy:
 *   1. Binary search JPEG quality between MIN_SENSIBLE_QUALITY (15) and 100
 *      at the image's full dimensions.
 *   2. If even quality=15 exceeds targetKb, progressively scale dimensions down
 *      (step factor 0.85) and repeat the quality binary search at each step.
 *   3. If still over targetKb at small dimensions, search lower qualities (1..14)
 *      and further downscale until targetKb is met or minimum size is reached.
 */
CompressOutput compressImageToTargetKb(
    const uint8_t* imageBytes, size_t imageLen, int targetKb);

} // namespace pictools

#endif // PICTOOLS_COMPRESSOR_H
