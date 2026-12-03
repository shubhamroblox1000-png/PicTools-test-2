#ifndef PICTOOLS_IMAGE_OPS_H
#define PICTOOLS_IMAGE_OPS_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pictools {

/**
 * Represents a decoded 8-bit RGBA image stored in row-major order.
 * Each pixel uses 4 bytes: [R, G, B, A].
 */
struct Image {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> data; // Size = width * height * 4

    bool valid() const {
        return width > 0 && height > 0 &&
               data.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    }
};

/**
 * Parses the EXIF Orientation tag (0x0112) from raw JPEG bytes.
 * Returns orientation 1..8 (1 = normal / not found).
 */
int parseExifOrientation(const uint8_t* bytes, size_t len);

/**
 * Applies the specified EXIF orientation transform (1..8) to an RGBA image.
 */
Image applyExifOrientation(const Image& img, int orientation);

/**
 * Decodes JPEG or PNG bytes from memory into an RGBA Image, automatically
 * correcting phone camera EXIF orientation if present.
 */
Image decodeImage(const uint8_t* bytes, size_t len, std::string& err);

/**
 * Encodes an Image to baseline JPEG bytes in memory (alpha is composited over white).
 * quality: 1 (lowest) to 100 (highest).
 */
std::vector<uint8_t> encodeJpeg(const Image& img, int quality, std::string& err);

/**
 * Encodes an Image to PNG bytes in memory, preserving alpha channel.
 */
std::vector<uint8_t> encodePng(const Image& img, std::string& err);

/**
 * Resizes an RGBA Image to (newW, newH) using stb_image_resize2 (Mitchell/Cubic).
 */
Image resizeImage(const Image& img, int newW, int newH, std::string& err);

/**
 * Crops a rectangular region [x, y, w, h] from an RGBA Image.
 */
Image cropImage(const Image& img, int x, int y, int w, int h, std::string& err);

/**
 * Flips an RGBA Image horizontally (mirror left-right).
 */
Image flipHorizontal(const Image& img);

/**
 * Flips an RGBA Image vertically (mirror top-bottom).
 */
Image flipVertical(const Image& img);

/**
 * Rotates an RGBA Image by 90 degrees clockwise.
 */
Image rotate90CW(const Image& img);

/**
 * Rotates an RGBA Image by 90 degrees counter-clockwise.
 */
Image rotate90CCW(const Image& img);

/**
 * Rotates an RGBA Image by 180 degrees.
 */
Image rotate180(const Image& img);

/**
 * Rotates an RGBA Image by an arbitrary angle in degrees (positive = clockwise)
 * using bilinear interpolation and expands the canvas to fit all rotated corners.
 */
Image rotateArbitrary(const Image& img, double angleDeg,
                      uint8_t bgR, uint8_t bgG, uint8_t bgB, uint8_t bgA);

/**
 * Adjusts brightness (-100..100), contrast (-100..100), and saturation (-100..100)
 * in-place on an RGBA pixel buffer.
 */
void adjustBCS(Image& img, double brightness, double contrast, double saturation);

/**
 * Converts an RGBA Image in-place to grayscale using Rec.601 luminance weights.
 */
void applyGrayscale(Image& img);

/**
 * Applies a warm sepia tone filter in-place to an RGBA Image.
 */
void applySepia(Image& img);

/**
 * Applies a separable two-pass Gaussian blur with the given pixel radius (1..15).
 */
Image applyBlur(const Image& img, int radius);

/**
 * Applies a 3x3 sharpening convolution kernel to an RGBA Image.
 * strength: 0.0 (no change) to 2.0 (strong sharpen).
 */
Image applySharpen(const Image& img, double strength);

/**
 * Composites an RGBA Image onto a solid RGB background color, making all pixels opaque.
 */
Image compositeOnBackground(const Image& img, uint8_t r, uint8_t g, uint8_t b);

/**
 * Parses a JSON array (or object with "operations" + "format") of image editing
 * operations and applies them sequentially in C++.
 *
 * Supported JSON format:
 *   {
 *     "format": "jpg" | "png",
 *     "operations": [
 *       {"op": "rotate", "angle": 90},
 *       {"op": "flipH"},
 *       {"op": "flipV"},
 *       {"op": "crop", "x": 10, "y": 10, "w": 200, "h": 200},
 *       {"op": "resize", "w": 800, "h": 600},
 *       {"op": "bcs", "brightness": 10, "contrast": 5, "saturation": -10},
 *       {"op": "grayscale"},
 *       {"op": "sepia"},
 *       {"op": "blur", "radius": 3},
 *       {"op": "sharpen", "strength": 1.0}
 *     ]
 *   }
 */
Image applyOperationsJson(const Image& src, const std::string& operationsJson,
                          std::string& outFormat, int& outQuality, std::string& err);

} // namespace pictools

#endif // PICTOOLS_IMAGE_OPS_H
