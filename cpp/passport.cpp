#include "passport.h"
#include "image_ops.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pictools {

namespace {

constexpr double kDpi = 300.0;
constexpr double kMmPerInch = 25.4;

int mmToPixels300Dpi(double mm) {
    return std::max(1, static_cast<int>(std::lround((mm / kMmPerInch) * kDpi)));
}

void parseBackgroundRgb(const std::string& bgColor, uint8_t& r, uint8_t& g, uint8_t& b) {
    if (bgColor == "blue") {
        r = 173; g = 216; b = 230; // Clean studio light-blue passport background
    } else if (bgColor == "red") {
        r = 204; g = 34; b = 34;   // Classic crimson passport background
    } else {
        r = 255; g = 255; b = 255; // Standard white background
    }
}

void fillSolid(Image& img, uint8_t r, uint8_t g, uint8_t b) {
    size_t n = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    for (size_t i = 0; i < n; ++i) {
        img.data[i * 4 + 0] = r;
        img.data[i * 4 + 1] = g;
        img.data[i * 4 + 2] = b;
        img.data[i * 4 + 3] = 255;
    }
}

void blitImage(Image& dst, const Image& src, int dstX, int dstY) {
    for (int y = 0; y < src.height; ++y) {
        int ty = dstY + y;
        if (ty < 0 || ty >= dst.height) continue;
        for (int x = 0; x < src.width; ++x) {
            int tx = dstX + x;
            if (tx < 0 || tx >= dst.width) continue;
            size_t sIdx = (static_cast<size_t>(y) * src.width + x) * 4;
            size_t dIdx = (static_cast<size_t>(ty) * dst.width + tx) * 4;
            std::memcpy(&dst.data[dIdx], &src.data[sIdx], 4);
        }
    }
}

void drawCutOutline(Image& canvas, int x, int y, int w, int h) {
    const uint8_t lineR = 200, lineG = 200, lineB = 200;
    auto setPx = [&](int px, int py) {
        if (px < 0 || px >= canvas.width || py < 0 || py >= canvas.height) return;
        size_t idx = (static_cast<size_t>(py) * canvas.width + px) * 4;
        canvas.data[idx + 0] = lineR;
        canvas.data[idx + 1] = lineG;
        canvas.data[idx + 2] = lineB;
        canvas.data[idx + 3] = 255;
    };
    for (int i = -1; i <= w; ++i) {
        setPx(x + i, y - 1);
        setPx(x + i, y + h);
    }
    for (int j = -1; j <= h; ++j) {
        setPx(x - 1, y + j);
        setPx(x + w, y + j);
    }
}

} // namespace

PassportOutput generatePassportPhoto(
    const uint8_t* imageBytes, size_t imageLen,
    int presetId, double customWmm, double customHmm,
    int cropX, int cropY, int cropW, int cropH,
    const std::string& bgColor, int sheetMode) {

    PassportOutput res;
    std::string err;

    // 1. Resolve physical output size in millimetres
    double wMm = 35.0;
    double hMm = 45.0;
    if (presetId == 0) {
        // India Passport: 35 x 45 mm -> 413 x 531 px at 300 DPI
        wMm = 35.0;
        hMm = 45.0;
    } else if (presetId == 1) {
        // US Passport: 2 x 2 inch (50.8 x 50.8 mm, approx 51 x 51 mm) -> 600 x 600 px at 300 DPI
        wMm = 50.8;
        hMm = 50.8;
    } else if (presetId == 2) {
        if (customWmm < 10.0 || customWmm > 300.0 || customHmm < 10.0 || customHmm > 300.0) {
            res.error = "Custom passport dimensions must be between 10 mm and 300 mm.";
            return res;
        }
        wMm = customWmm;
        hMm = customHmm;
    } else {
        res.error = "Unknown passport preset ID.";
        return res;
    }

    int targetW = mmToPixels300Dpi(wMm);
    int targetH = mmToPixels300Dpi(hMm);

    // 2. Decode input image (automatically handles EXIF orientation)
    Image src = decodeImage(imageBytes, imageLen, err);
    if (!err.empty() || !src.valid()) {
        res.error = err.empty() ? "Failed to decode input photo." : err;
        return res;
    }

    // 3. Crop according to user selection or auto-center to target aspect ratio
    Image cropped;
    if (cropW > 0 && cropH > 0) {
        cropped = cropImage(src, cropX, cropY, cropW, cropH, err);
    } else {
        double targetAspect = static_cast<double>(targetW) / static_cast<double>(targetH);
        double srcAspect = static_cast<double>(src.width) / static_cast<double>(src.height);
        int cw = src.width;
        int ch = src.height;
        int cx = 0;
        int cy = 0;
        if (srcAspect > targetAspect) {
            cw = std::max(1, static_cast<int>(std::lround(src.height * targetAspect)));
            cx = (src.width - cw) / 2;
        } else {
            ch = std::max(1, static_cast<int>(std::lround(src.width / targetAspect)));
            cy = (src.height - ch) / 2;
        }
        cropped = cropImage(src, cx, cy, cw, ch, err);
    }
    if (!err.empty() || !cropped.valid()) {
        res.error = err.empty() ? "Failed to crop photo." : err;
        return res;
    }

    // 4. Composite any transparency onto chosen background color
    uint8_t bgR = 255, bgG = 255, bgB = 255;
    parseBackgroundRgb(bgColor, bgR, bgG, bgB);
    Image composited = compositeOnBackground(cropped, bgR, bgG, bgB);

    // 5. Resize into exact 300 DPI passport frame (with optional padding/border if non-white)
    Image passportTile;
    int borderPx = (bgColor == "blue" || bgColor == "red") ? 6 : 0;
    if (borderPx > 0 && targetW > borderPx * 4 && targetH > borderPx * 4) {
        int innerW = targetW - 2 * borderPx;
        int innerH = targetH - 2 * borderPx;
        Image resizedInner = resizeImage(composited, innerW, innerH, err);
        if (!err.empty() || !resizedInner.valid()) {
            res.error = err.empty() ? "Resize failed." : err;
            return res;
        }
        passportTile.width = targetW;
        passportTile.height = targetH;
        passportTile.data.resize(static_cast<size_t>(targetW) * static_cast<size_t>(targetH) * 4);
        fillSolid(passportTile, bgR, bgG, bgB);
        blitImage(passportTile, resizedInner, borderPx, borderPx);
    } else {
        passportTile = resizeImage(composited, targetW, targetH, err);
        if (!err.empty() || !passportTile.valid()) {
            res.error = err.empty() ? "Resize failed." : err;
            return res;
        }
    }

    // 6. Single photo vs Print Sheet (4x6 inch or A4)
    Image finalImg;
    if (sheetMode == 0) {
        finalImg = std::move(passportTile);
        res.photoCount = 1;
    } else {
        int sheetW = 0;
        int sheetH = 0;
        if (sheetMode == 1) {
            // 4 x 6 inch at 300 DPI (1200 x 1800 px)
            sheetW = 1200;
            sheetH = 1800;
        } else if (sheetMode == 2) {
            // A4 (210 x 297 mm) at 300 DPI (2480 x 3508 px)
            sheetW = mmToPixels300Dpi(210.0);
            sheetH = mmToPixels300Dpi(297.0);
        } else {
            res.error = "Invalid print sheet mode.";
            return res;
        }

        const int marginPx = mmToPixels300Dpi(4.0); // 4 mm margin
        const int gapPx = mmToPixels300Dpi(3.0);    // 3 mm gap between photos

        auto calcGrid = [&](int sw, int sh, int tw, int th) {
            int cols = std::max(0, (sw - 2 * marginPx + gapPx) / (tw + gapPx));
            int rows = std::max(0, (sh - 2 * marginPx + gapPx) / (th + gapPx));
            return std::pair<int, int>(cols, rows);
        };

        auto portraitGrid = calcGrid(sheetW, sheetH, targetW, targetH);
        auto landscapeGrid = calcGrid(sheetH, sheetW, targetW, targetH);

        int cols = portraitGrid.first;
        int rows = portraitGrid.second;
        if (landscapeGrid.first * landscapeGrid.second > cols * rows) {
            std::swap(sheetW, sheetH);
            cols = landscapeGrid.first;
            rows = landscapeGrid.second;
        }

        if (cols <= 0 || rows <= 0) {
            res.error = "Passport photo is too large to fit on the selected print sheet.";
            return res;
        }

        finalImg.width = sheetW;
        finalImg.height = sheetH;
        finalImg.data.resize(static_cast<size_t>(sheetW) * static_cast<size_t>(sheetH) * 4);
        fillSolid(finalImg, 255, 255, 255);

        int totalGridW = cols * targetW + (cols - 1) * gapPx;
        int totalGridH = rows * targetH + (rows - 1) * gapPx;
        int startX = (sheetW - totalGridW) / 2;
        int startY = (sheetH - totalGridH) / 2;

        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                int px = startX + c * (targetW + gapPx);
                int py = startY + r * (targetH + gapPx);
                blitImage(finalImg, passportTile, px, py);
                drawCutOutline(finalImg, px, py, targetW, targetH);
            }
        }
        res.photoCount = cols * rows;
    }

    res.width = finalImg.width;
    res.height = finalImg.height;
    res.jpegBytes = encodeJpeg(finalImg, 95, err);
    if (!err.empty()) {
        res.error = err;
        res.jpegBytes.clear();
    }
    return res;
}

} // namespace pictools
