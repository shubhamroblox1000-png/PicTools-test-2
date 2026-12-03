#ifndef PICTOOLS_BG_REMOVER_H
#define PICTOOLS_BG_REMOVER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pictools {

struct BgRemoveOutput {
    std::vector<uint8_t> pngBytes;
    int width = 0;
    int height = 0;
    std::string error;
};

/**
 * Refines an ML person-segmentation probability mask (0..255) using C++17:
 *   1. Shadow-aware CIE Lab background modeling along the entire image border
 *      (K-means K=4 clustering, prioritizing chroma a*, b* over luminance L*).
 *   2. Texture & Sobel edge-density analysis to distinguish smooth wall/shadow
 *      regions from clothing seams, collars, and folds.
 *   3. Seed-based GrabCut refinement + seed-connected component filtering (keeps
 *      only the foreground component connected to face, hair, and central torso).
 *   4. Hole filling, 1-2 px edge erosion, slight feathering, and edge color
 *      decontamination to eliminate halos cleanly.
 *
 * @param imageBytes       Raw uploaded JPG or PNG bytes.
 * @param imageLen         Length of imageBytes.
 * @param mlMaskBytes      Grayscale (0..255) person confidence mask from ML model (may be nullptr).
 * @param mlMaskLen        Length of mlMaskBytes (mlMaskW * mlMaskH).
 * @param mlMaskW          Width of ML confidence mask.
 * @param mlMaskH          Height of ML confidence mask.
 * @param sensitivity      0..100 controlling foreground/background mask strictness.
 * @param refineTolerance  0..100 controlling shadow/border color refinement tolerance.
 * @param bgColor          "transparent", "white", "blue", "red", or "#RRGGBB".
 */
BgRemoveOutput removeImageBackgroundWithMask(
    const uint8_t* imageBytes,
    size_t imageLen,
    const uint8_t* mlMaskBytes,
    size_t mlMaskLen,
    int mlMaskW,
    int mlMaskH,
    int sensitivity,
    int refineTolerance,
    const std::string& bgColor);

/**
 * Convenience overload when no external ML mask is provided (uses C++ structural prior).
 */
BgRemoveOutput removeImageBackground(
    const uint8_t* imageBytes,
    size_t imageLen,
    int sensitivity,
    const std::string& bgColor);

} // namespace pictools

#endif // PICTOOLS_BG_REMOVER_H
