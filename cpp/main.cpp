#include <emscripten/bind.h>
#include <emscripten/val.h>

#include "bg_remover.h"
#include "compressor.h"
#include "image_ops.h"
#include "passport.h"
#include "pdf_writer.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace emscripten;

namespace {

/**
 * Allocates raw bytes on the WASM heap and returns a pointer as an integer.
 * JavaScript must free this pointer with freeBuffer(ptr).
 */
uintptr_t allocBuffer(size_t size) {
    if (size == 0) return 0;
    void* ptr = std::malloc(size);
    return reinterpret_cast<uintptr_t>(ptr);
}

/**
 * Frees a buffer previously allocated on the WASM heap (input or output).
 */
void freeBuffer(uintptr_t ptr) {
    if (ptr != 0) {
        std::free(reinterpret_cast<void*>(ptr));
    }
}

/**
 * Standardized result object returned to JavaScript from all C++ entry points.
 * `ptr` points to heap-allocated output bytes (valid when `error` is empty).
 * JavaScript copies `HEAPU8.subarray(res.ptr, res.ptr + res.length)` into a Blob
 * and immediately calls `freeBuffer(res.ptr)` to prevent memory leaks.
 */
struct WasmResult {
    uintptr_t ptr = 0;
    size_t length = 0;
    int width = 0;
    int height = 0;
    size_t originalSize = 0;
    size_t newSize = 0;
    int quality = 0;
    int extra = 0; // photoCount for passport sheet, pageCount for PDF
    std::string error;
};

uintptr_t copyVecToHeap(const std::vector<uint8_t>& vec) {
    if (vec.empty()) return 0;
    void* p = std::malloc(vec.size());
    if (!p) return 0;
    std::memcpy(p, vec.data(), vec.size());
    return reinterpret_cast<uintptr_t>(p);
}

/**
 * Inspects an uploaded image in WASM and returns its EXIF-corrected width & height.
 */
WasmResult inspectImage(uintptr_t imagePtr, size_t imageLen) {
    WasmResult res;
    const auto* bytes = reinterpret_cast<const uint8_t*>(imagePtr);
    std::string err;
    pictools::Image img = pictools::decodeImage(bytes, imageLen, err);
    if (!err.empty() || !img.valid()) {
        res.error = err.empty() ? "Invalid image file." : err;
        return res;
    }
    res.width = img.width;
    res.height = img.height;
    res.originalSize = imageLen;
    return res;
}

/**
 * Exported Function 1: Passport Size Photo Maker (preset sizes: 0=India 35x45mm, 1=US 2x2in).
 * makeSheet: 0 = single photo, 1 = 4x6 inch sheet, 2 = A4 sheet.
 */
WasmResult makePassport(
    uintptr_t imagePtr, size_t imageLen,
    int presetId,
    int cropX, int cropY, int cropW, int cropH,
    std::string bgColor, int makeSheet) {

    WasmResult res;
    const auto* bytes = reinterpret_cast<const uint8_t*>(imagePtr);
    pictools::PassportOutput out = pictools::generatePassportPhoto(
        bytes, imageLen, presetId, 0.0, 0.0,
        cropX, cropY, cropW, cropH, bgColor, makeSheet);

    if (!out.error.empty()) {
        res.error = out.error;
        return res;
    }
    res.ptr = copyVecToHeap(out.jpegBytes);
    if (res.ptr == 0) {
        res.error = "Out of WASM memory while allocating passport output.";
        return res;
    }
    res.length = out.jpegBytes.size();
    res.width = out.width;
    res.height = out.height;
    res.originalSize = imageLen;
    res.newSize = out.jpegBytes.size();
    res.extra = out.photoCount;
    return res;
}

/**
 * Exported Function 1b: Passport Size Photo Maker with custom width & height in mm.
 */
WasmResult makePassportCustom(
    uintptr_t imagePtr, size_t imageLen,
    double customWmm, double customHmm,
    int cropX, int cropY, int cropW, int cropH,
    std::string bgColor, int makeSheet) {

    WasmResult res;
    const auto* bytes = reinterpret_cast<const uint8_t*>(imagePtr);
    pictools::PassportOutput out = pictools::generatePassportPhoto(
        bytes, imageLen, 2, customWmm, customHmm,
        cropX, cropY, cropW, cropH, bgColor, makeSheet);

    if (!out.error.empty()) {
        res.error = out.error;
        return res;
    }
    res.ptr = copyVecToHeap(out.jpegBytes);
    if (res.ptr == 0) {
        res.error = "Out of WASM memory while allocating passport output.";
        return res;
    }
    res.length = out.jpegBytes.size();
    res.width = out.width;
    res.height = out.height;
    res.originalSize = imageLen;
    res.newSize = out.jpegBytes.size();
    res.extra = out.photoCount;
    return res;
}

/**
 * Exported Function 2: Image Editor.
 * Applies a sequential list of operations specified in operationsJson.
 */
WasmResult editImage(
    uintptr_t imagePtr, size_t imageLen,
    std::string operationsJson) {

    WasmResult res;
    const auto* bytes = reinterpret_cast<const uint8_t*>(imagePtr);
    std::string err;

    pictools::Image src = pictools::decodeImage(bytes, imageLen, err);
    if (!err.empty() || !src.valid()) {
        res.error = err.empty() ? "Invalid image file." : err;
        return res;
    }

    std::string outFormat = "jpg";
    int outQuality = 92;
    pictools::Image edited = pictools::applyOperationsJson(
        src, operationsJson, outFormat, outQuality, err);
    if (!err.empty() || !edited.valid()) {
        res.error = err.empty() ? "Image edit failed." : err;
        return res;
    }

    std::vector<uint8_t> encoded;
    if (outFormat == "png") {
        encoded = pictools::encodePng(edited, err);
    } else {
        encoded = pictools::encodeJpeg(edited, outQuality, err);
    }
    if (!err.empty() || encoded.empty()) {
        res.error = err.empty() ? "Failed to encode edited image." : err;
        return res;
    }

    res.ptr = copyVecToHeap(encoded);
    if (res.ptr == 0) {
        res.error = "Out of WASM memory while allocating edited output.";
        return res;
    }
    res.length = encoded.size();
    res.width = edited.width;
    res.height = edited.height;
    res.originalSize = imageLen;
    res.newSize = encoded.size();
    res.quality = outQuality;
    return res;
}

/**
 * Exported Function 3: Image Size Reducer (compress to target KB).
 * Uses binary search on JPEG quality (1..100) and step-by-step dimension scaling.
 */
WasmResult compressToKb(
    uintptr_t imagePtr, size_t imageLen,
    int targetKb) {

    WasmResult res;
    const auto* bytes = reinterpret_cast<const uint8_t*>(imagePtr);
    pictools::CompressOutput out = pictools::compressImageToTargetKb(
        bytes, imageLen, targetKb);

    if (!out.error.empty()) {
        res.error = out.error;
        return res;
    }
    res.ptr = copyVecToHeap(out.jpegBytes);
    if (res.ptr == 0) {
        res.error = "Out of WASM memory while allocating compressed output.";
        return res;
    }
    res.length = out.jpegBytes.size();
    res.width = out.width;
    res.height = out.height;
    res.originalSize = out.originalSize;
    res.newSize = out.newSize;
    res.quality = out.qualityUsed;
    return res;
}

/**
 * Exported Function 4: Image to PDF Converter & Merger.
 * Accepts JS arrays of WASM heap pointers and byte lengths for each image page.
 */
WasmResult imagesToPdf(
    val ptrArray, val lenArray,
    std::string pageSize, std::string orientation, double marginMm) {

    WasmResult res;
    unsigned int count = ptrArray["length"].as<unsigned int>();
    unsigned int lenCount = lenArray["length"].as<unsigned int>();
    if (count == 0 || count != lenCount) {
        res.error = "Invalid image list passed to PDF generator.";
        return res;
    }

    std::vector<pictools::PdfInputImage> inputs;
    inputs.reserve(count);
    for (unsigned int i = 0; i < count; ++i) {
        uintptr_t p = ptrArray[i].as<uintptr_t>();
        size_t l = lenArray[i].as<size_t>();
        pictools::PdfInputImage item;
        item.bytes = reinterpret_cast<const uint8_t*>(p);
        item.len = l;
        inputs.push_back(item);
    }

    pictools::PdfOutput out = pictools::buildPdfFromImages(
        inputs, pageSize, orientation, marginMm);
    if (!out.error.empty()) {
        res.error = out.error;
        return res;
    }

    res.ptr = copyVecToHeap(out.pdfBytes);
    if (res.ptr == 0) {
        res.error = "Out of WASM memory while allocating PDF output.";
        return res;
    }
    res.length = out.pdfBytes.size();
    res.newSize = out.pdfBytes.size();
    res.extra = out.pageCount;
    return res;
}

/**
 * Exported Function 5: Automatic Background Remover (standalone fallback without ML mask).
 */
WasmResult removeBackground(
    uintptr_t imagePtr, size_t imageLen,
    int sensitivity, std::string bgColor) {

    WasmResult res;
    const auto* bytes = reinterpret_cast<const uint8_t*>(imagePtr);
    pictools::BgRemoveOutput out = pictools::removeImageBackground(
        bytes, imageLen, sensitivity, bgColor);

    if (!out.error.empty()) {
        res.error = out.error;
        return res;
    }
    res.ptr = copyVecToHeap(out.pngBytes);
    if (res.ptr == 0) {
        res.error = "Out of WASM memory while allocating background-removed PNG.";
        return res;
    }
    res.length = out.pngBytes.size();
    res.width = out.width;
    res.height = out.height;
    res.originalSize = imageLen;
    res.newSize = out.pngBytes.size();
    return res;
}

/**
 * Exported Function 5b: ML-Primary Background Remover with C++ Refinement.
 * Takes the browser ML person-segmentation probability mask (0..255) and refines it
 * in C++ using CIE Lab border clustering, texture checks, seed-based connected
 * component filtering, hole filling, edge erosion/feathering, and color decontamination.
 */
WasmResult removeBackgroundWithMask(
    uintptr_t imagePtr, size_t imageLen,
    uintptr_t mlMaskPtr, size_t mlMaskLen, int mlMaskW, int mlMaskH,
    int sensitivity, int refineTolerance, std::string bgColor) {

    WasmResult res;
    const auto* bytes = reinterpret_cast<const uint8_t*>(imagePtr);
    const auto* maskBytes = reinterpret_cast<const uint8_t*>(mlMaskPtr);
    pictools::BgRemoveOutput out = pictools::removeImageBackgroundWithMask(
        bytes, imageLen, maskBytes, mlMaskLen, mlMaskW, mlMaskH,
        sensitivity, refineTolerance, bgColor);

    if (!out.error.empty()) {
        res.error = out.error;
        return res;
    }
    res.ptr = copyVecToHeap(out.pngBytes);
    if (res.ptr == 0) {
        res.error = "Out of WASM memory while allocating background-removed PNG.";
        return res;
    }
    res.length = out.pngBytes.size();
    res.width = out.width;
    res.height = out.height;
    res.originalSize = imageLen;
    res.newSize = out.pngBytes.size();
    return res;
}

} // namespace

EMSCRIPTEN_BINDINGS(pictools_module) {
    value_object<WasmResult>("WasmResult")
        .field("ptr", &WasmResult::ptr)
        .field("length", &WasmResult::length)
        .field("width", &WasmResult::width)
        .field("height", &WasmResult::height)
        .field("originalSize", &WasmResult::originalSize)
        .field("newSize", &WasmResult::newSize)
        .field("quality", &WasmResult::quality)
        .field("extra", &WasmResult::extra)
        .field("error", &WasmResult::error);

    function("allocBuffer", &allocBuffer);
    function("freeBuffer", &freeBuffer);
    function("inspectImage", &inspectImage);
    function("makePassport", &makePassport);
    function("makePassportCustom", &makePassportCustom);
    function("editImage", &editImage);
    function("compressToKb", &compressToKb);
    function("imagesToPdf", &imagesToPdf);
    function("removeBackground", &removeBackground);
    function("removeBackgroundWithMask", &removeBackgroundWithMask);
}
