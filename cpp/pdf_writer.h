#ifndef PICTOOLS_PDF_WRITER_H
#define PICTOOLS_PDF_WRITER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pictools {

struct PdfInputImage {
    const uint8_t* bytes = nullptr;
    size_t len = 0;
};

struct PdfOutput {
    std::vector<uint8_t> pdfBytes;
    int pageCount = 0;
    std::string error;
};

/**
 * Generates a standard PDF 1.4 document from one or more uploaded images
 * using a custom hand-written C++ PDF writer (DCTDecode + xref + trailer).
 *
 * @param images       Vector of raw JPG/PNG byte spans in desired page order.
 * @param pageSize     "a4", "letter", or "fit".
 * @param orientation  "portrait" or "landscape" (ignored when pageSize == "fit").
 * @param marginMm     Page margin in millimetres (0..50).
 */
PdfOutput buildPdfFromImages(
    const std::vector<PdfInputImage>& images,
    const std::string& pageSize,
    const std::string& orientation,
    double marginMm);

} // namespace pictools

#endif // PICTOOLS_PDF_WRITER_H
