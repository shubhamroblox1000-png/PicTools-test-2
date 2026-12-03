#ifndef PICTOOLS_PASSPORT_H
#define PICTOOLS_PASSPORT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pictools {

struct PassportOutput {
    std::vector<uint8_t> jpegBytes;
    int width = 0;
    int height = 0;
    int photoCount = 1;
    std::string error;
};

/**
 * Generates a 300 DPI passport photo (or printable 4x6" / A4 sheet of photos).
 *
 * Formula: pixels = round((millimetres / 25.4) * 300.0)
 *
 * @param imageBytes   Raw uploaded JPG or PNG file bytes.
 * @param imageLen     Length of imageBytes.
 * @param presetId     0 = India (35x45 mm), 1 = US (2x2 in / 50.8x50.8 mm), 2 = Custom mm.
 * @param customWmm    Custom width in millimetres (used when presetId == 2).
 * @param customHmm    Custom height in millimetres (used when presetId == 2).
 * @param cropX        Crop rectangle X in source image pixels (after EXIF orientation).
 * @param cropY        Crop rectangle Y in source image pixels.
 * @param cropW        Crop rectangle width (<= 0 means auto center-crop).
 * @param cropH        Crop rectangle height (<= 0 means auto center-crop).
 * @param bgColor      "white", "blue", or "red" for transparency fill & border padding.
 * @param sheetMode    0 = Single photo, 1 = 4x6 inch print sheet, 2 = A4 print sheet.
 */
PassportOutput generatePassportPhoto(
    const uint8_t* imageBytes, size_t imageLen,
    int presetId, double customWmm, double customHmm,
    int cropX, int cropY, int cropW, int cropH,
    const std::string& bgColor, int sheetMode);

} // namespace pictools

#endif // PICTOOLS_PASSPORT_H
