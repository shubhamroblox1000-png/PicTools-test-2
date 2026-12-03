#include "pdf_writer.h"
#include "image_ops.h"

#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <sstream>

namespace pictools {

namespace {

constexpr double kPointsPerInch = 72.0;
constexpr double kMmPerInch = 25.4;

double mmToPt(double mm) {
    return (mm / kMmPerInch) * kPointsPerInch;
}

std::string fmtNum(double v) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << v;
    return oss.str();
}

void appendStr(std::vector<uint8_t>& buf, const std::string& s) {
    buf.insert(buf.end(), s.begin(), s.end());
}

struct PreparedPage {
    int imgWidth = 0;
    int imgHeight = 0;
    std::vector<uint8_t> jpegData;
};

} // namespace

PdfOutput buildPdfFromImages(
    const std::vector<PdfInputImage>& images,
    const std::string& pageSize,
    const std::string& orientation,
    double marginMm) {

    PdfOutput out;
    if (images.empty()) {
        out.error = "Please add at least one image to convert to PDF.";
        return out;
    }

    double clampedMarginMm = std::max(0.0, std::min(50.0, marginMm));
    double marginPt = mmToPt(clampedMarginMm);

    // 1. Decode every image (fixing EXIF orientation) and encode as baseline RGB JPEG
    std::vector<PreparedPage> pages;
    pages.reserve(images.size());

    std::string err;
    for (size_t i = 0; i < images.size(); ++i) {
        Image decoded = decodeImage(images[i].bytes, images[i].len, err);
        if (!err.empty() || !decoded.valid()) {
            out.error = "Image #" + std::to_string(i + 1) + ": " +
                        (err.empty() ? "failed to decode." : err);
            return out;
        }
        PreparedPage p;
        p.imgWidth = decoded.width;
        p.imgHeight = decoded.height;
        p.jpegData = encodeJpeg(decoded, 90, err);
        if (!err.empty() || p.jpegData.empty()) {
            out.error = "Image #" + std::to_string(i + 1) + ": " +
                        (err.empty() ? "JPEG encoding failed." : err);
            return out;
        }
        pages.push_back(std::move(p));
    }

    // 2. Write PDF 1.4 Header (with 4 high-bit binary bytes per PDF spec)
    std::vector<uint8_t> pdf;
    pdf.reserve(pages.size() * 65536);
    appendStr(pdf, "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");

    // Object numbering:
    //   1 = Catalog
    //   2 = Pages
    //   For page i (0..N-1):
    //     pageObj    = 3 + i * 3
    //     contentObj = 4 + i * 3
    //     imageObj   = 5 + i * 3
    const int numPages = static_cast<int>(pages.size());
    const int totalObjects = 2 + numPages * 3;
    std::vector<size_t> objOffsets(static_cast<size_t>(totalObjects) + 1, 0);

    // Object 1: Catalog
    objOffsets[1] = pdf.size();
    appendStr(pdf, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");

    // Object 2: Pages dictionary
    objOffsets[2] = pdf.size();
    std::ostringstream pagesDict;
    pagesDict << "2 0 obj\n<< /Type /Pages /Kids [ ";
    for (int i = 0; i < numPages; ++i) {
        pagesDict << (3 + i * 3) << " 0 R ";
    }
    pagesDict << "] /Count " << numPages << " >>\nendobj\n";
    appendStr(pdf, pagesDict.str());

    // 3. Emit objects for each page
    for (int i = 0; i < numPages; ++i) {
        const PreparedPage& pg = pages[static_cast<size_t>(i)];
        const int pageObj = 3 + i * 3;
        const int contentObj = 4 + i * 3;
        const int imageObj = 5 + i * 3;

        // Determine page MediaBox dimensions in PDF points
        double pageW = 595.28; // Default A4 portrait width
        double pageH = 841.89; // Default A4 portrait height

        if (pageSize == "letter") {
            pageW = 612.0;
            pageH = 792.0;
        } else if (pageSize == "fit") {
            // Convert pixel dimensions at 96 DPI into points, plus margins
            double imgPtW = static_cast<double>(pg.imgWidth) * (kPointsPerInch / 96.0);
            double imgPtH = static_cast<double>(pg.imgHeight) * (kPointsPerInch / 96.0);
            pageW = std::max(72.0, imgPtW + 2.0 * marginPt);
            pageH = std::max(72.0, imgPtH + 2.0 * marginPt);
        }

        if (pageSize != "fit" && orientation == "landscape") {
            std::swap(pageW, pageH);
        }

        // Compute available box inside margins and fit image preserving aspect ratio
        double safeMargin = std::min(marginPt, std::min(pageW, pageH) * 0.4);
        double availW = std::max(10.0, pageW - 2.0 * safeMargin);
        double availH = std::max(10.0, pageH - 2.0 * safeMargin);

        double scaleX = availW / static_cast<double>(pg.imgWidth);
        double scaleY = availH / static_cast<double>(pg.imgHeight);
        double scale = std::min(scaleX, scaleY);

        double drawW = pg.imgWidth * scale;
        double drawH = pg.imgHeight * scale;
        double offsetX = (pageW - drawW) * 0.5;
        double offsetY = (pageH - drawH) * 0.5;

        // Page object
        objOffsets[pageObj] = pdf.size();
        std::ostringstream pageStr;
        pageStr << pageObj << " 0 obj\n"
                << "<< /Type /Page /Parent 2 0 R "
                << "/MediaBox [0 0 " << fmtNum(pageW) << " " << fmtNum(pageH) << "] "
                << "/Resources << /XObject << /Im0 " << imageObj << " 0 R >> >> "
                << "/Contents " << contentObj << " 0 R >>\n"
                << "endobj\n";
        appendStr(pdf, pageStr.str());

        // Content stream object (places /Im0 with transformation matrix)
        std::ostringstream streamBody;
        streamBody << "q\n"
                   << fmtNum(drawW) << " 0 0 " << fmtNum(drawH) << " "
                   << fmtNum(offsetX) << " " << fmtNum(offsetY) << " cm\n"
                   << "/Im0 Do\nQ\n";
        std::string streamStr = streamBody.str();

        objOffsets[contentObj] = pdf.size();
        std::ostringstream contentStr;
        contentStr << contentObj << " 0 obj\n"
                   << "<< /Length " << streamStr.size() << " >>\n"
                   << "stream\n"
                   << streamStr
                   << "endstream\n"
                   << "endobj\n";
        appendStr(pdf, contentStr.str());

        // Image XObject with DCTDecode (raw JPEG bytes)
        objOffsets[imageObj] = pdf.size();
        std::ostringstream imgHeader;
        imgHeader << imageObj << " 0 obj\n"
                  << "<< /Type /XObject /Subtype /Image "
                  << "/Width " << pg.imgWidth << " "
                  << "/Height " << pg.imgHeight << " "
                  << "/ColorSpace /DeviceRGB "
                  << "/BitsPerComponent 8 "
                  << "/Filter /DCTDecode "
                  << "/Length " << pg.jpegData.size() << " >>\n"
                  << "stream\n";
        appendStr(pdf, imgHeader.str());
        pdf.insert(pdf.end(), pg.jpegData.begin(), pg.jpegData.end());
        appendStr(pdf, "\nendstream\nendobj\n");
    }

    // 4. Cross-reference (xref) table: each entry is strictly 20 bytes
    size_t xrefOffset = pdf.size();
    std::ostringstream xref;
    xref << "xref\n0 " << (totalObjects + 1) << "\n";
    xref << "0000000000 65535 f \n";
    for (int id = 1; id <= totalObjects; ++id) {
        char entry[32];
        std::snprintf(entry, sizeof(entry), "%010zu 00000 n \n", objOffsets[id]);
        xref << entry;
    }
    appendStr(pdf, xref.str());

    // 5. Trailer and EOF
    std::ostringstream trailer;
    trailer << "trailer\n"
            << "<< /Size " << (totalObjects + 1) << " /Root 1 0 R >>\n"
            << "startxref\n"
            << xrefOffset << "\n"
            << "%%EOF\n";
    appendStr(pdf, trailer.str());

    out.pdfBytes = std::move(pdf);
    out.pageCount = numPages;
    return out;
}

} // namespace pictools
