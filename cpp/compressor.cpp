#include "compressor.h"
#include "image_ops.h"

#include <algorithm>
#include <cmath>

namespace pictools {

namespace {

// Run binary search on JPEG quality [minQ, maxQ] for a given image buffer.
// Returns true if a JPEG <= targetBytes was found, filling bestBytes & bestQ.
bool binarySearchQuality(
    const Image& img, int minQ, int maxQ, size_t targetBytes,
    std::vector<uint8_t>& bestBytes, int& bestQ, std::string& err) {

    bool found = false;
    int lo = minQ;
    int hi = maxQ;

    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        std::vector<uint8_t> candidate = encodeJpeg(img, mid, err);
        if (!err.empty()) return false;

        if (candidate.size() <= targetBytes) {
            found = true;
            bestQ = mid;
            bestBytes = std::move(candidate);
            lo = mid + 1; // Try higher quality while staying under targetBytes
        } else {
            hi = mid - 1; // Too large, reduce quality
        }
    }
    return found;
}

} // namespace

CompressOutput compressImageToTargetKb(
    const uint8_t* imageBytes, size_t imageLen, int targetKb) {

    CompressOutput out;
    out.originalSize = imageLen;

    if (!imageBytes || imageLen == 0) {
        out.error = "Empty image input.";
        return out;
    }
    if (targetKb < 1 || targetKb > 50000) {
        out.error = "Target size must be between 1 KB and 50000 KB.";
        return out;
    }

    const size_t targetBytes = static_cast<size_t>(targetKb) * 1024u;
    std::string err;

    Image src = decodeImage(imageBytes, imageLen, err);
    if (!err.empty() || !src.valid()) {
        out.error = err.empty() ? "Failed to decode image." : err;
        return out;
    }

    // Lowest sensible quality before stepping down dimensions for better visual clarity
    constexpr int kMinSensibleQuality = 15;
    constexpr int kMinDimension = 16;

    Image current = src;
    std::vector<uint8_t> bestBytes;
    int bestQ = 0;

    // Step 1 & 2: Binary search quality [15..100], downscaling step-by-step if needed
    for (int step = 0; step < 32; ++step) {
        if (binarySearchQuality(current, kMinSensibleQuality, 100, targetBytes, bestBytes, bestQ, err)) {
            out.jpegBytes = std::move(bestBytes);
            out.newSize = out.jpegBytes.size();
            out.qualityUsed = bestQ;
            out.width = current.width;
            out.height = current.height;
            return out;
        }
        if (!err.empty()) {
            out.error = err;
            return out;
        }

        if (current.width <= kMinDimension && current.height <= kMinDimension) {
            break;
        }

        int nextW = std::max(kMinDimension, static_cast<int>(std::floor(current.width * 0.85)));
        int nextH = std::max(kMinDimension, static_cast<int>(std::floor(current.height * 0.85)));
        if (nextW == current.width && nextH == current.height) {
            nextW = std::max(kMinDimension, current.width - 1);
            nextH = std::max(kMinDimension, current.height - 1);
        }

        current = resizeImage(src, nextW, nextH, err);
        if (!err.empty() || !current.valid()) {
            out.error = err.empty() ? "Resize failed during compression." : err;
            return out;
        }
    }

    // Step 3: Fallback for ultra-tiny KB targets: search quality [1..14] and downscale further
    if (binarySearchQuality(current, 1, kMinSensibleQuality - 1, targetBytes, bestBytes, bestQ, err)) {
        out.jpegBytes = std::move(bestBytes);
        out.newSize = out.jpegBytes.size();
        out.qualityUsed = bestQ;
        out.width = current.width;
        out.height = current.height;
        return out;
    }
    if (!err.empty()) {
        out.error = err;
        return out;
    }

    // Return smallest achievable JPEG (quality=1 at minimum dimensions)
    std::vector<uint8_t> fallback = encodeJpeg(current, 1, err);
    if (!err.empty()) {
        out.error = err;
        return out;
    }
    out.jpegBytes = std::move(fallback);
    out.newSize = out.jpegBytes.size();
    out.qualityUsed = 1;
    out.width = current.width;
    out.height = current.height;
    return out;
}

} // namespace pictools
