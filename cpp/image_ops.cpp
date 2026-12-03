#include "image_ops.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#include "third_party/stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "third_party/stb_image_write.h"

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "third_party/stb_image_resize2.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

namespace pictools {

namespace {

inline uint8_t clampByte(double v) {
    if (v <= 0.0) return 0;
    if (v >= 255.0) return 255;
    return static_cast<uint8_t>(std::lround(v));
}

inline uint16_t readU16(const uint8_t* p, bool littleEndian) {
    if (littleEndian) {
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }
    return (static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]);
}

inline uint32_t readU32(const uint8_t* p, bool littleEndian) {
    if (littleEndian) {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    }
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

// Callback used by stb_image_write to append encoded bytes directly into a vector.
void writeCallback(void* context, void* data, int size) {
    if (!context || !data || size <= 0) return;
    auto* vec = static_cast<std::vector<uint8_t>*>(context);
    const auto* bytes = static_cast<const uint8_t*>(data);
    vec->insert(vec->end(), bytes, bytes + size);
}

// ============================================================================
// Lightweight Zero-Dependency JSON Parser for Image Editor Operations
// ============================================================================

struct JsonValue {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool boolVal = false;
    double numVal = 0.0;
    std::string strVal;
    std::vector<JsonValue> arrVal;
    std::map<std::string, JsonValue> objVal;

    const JsonValue* get(const std::string& key) const {
        if (type != Object) return nullptr;
        auto it = objVal.find(key);
        return (it != objVal.end()) ? &it->second : nullptr;
    }

    std::string getString(const std::string& key, const std::string& def = "") const {
        const JsonValue* v = get(key);
        return (v && v->type == String) ? v->strVal : def;
    }

    double getNumber(const std::string& key, double def = 0.0) const {
        const JsonValue* v = get(key);
        return (v && v->type == Number) ? v->numVal : def;
    }

    int getInt(const std::string& key, int def = 0) const {
        const JsonValue* v = get(key);
        return (v && v->type == Number) ? static_cast<int>(std::lround(v->numVal)) : def;
    }

    bool getBool(const std::string& key, bool def = false) const {
        const JsonValue* v = get(key);
        return (v && v->type == Bool) ? v->boolVal : def;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src), pos_(0) {}

    bool parse(JsonValue& out, std::string& err) {
        skipWs();
        if (!parseValue(out, err)) return false;
        skipWs();
        if (pos_ != s_.size()) {
            err = "Unexpected trailing characters in operations JSON.";
            return false;
        }
        return true;
    }

private:
    const std::string& s_;
    size_t pos_;

    void skipWs() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) {
            ++pos_;
        }
    }

    bool parseValue(JsonValue& out, std::string& err) {
        skipWs();
        if (pos_ >= s_.size()) {
            err = "Unexpected end of JSON.";
            return false;
        }
        char c = s_[pos_];
        if (c == '{') return parseObject(out, err);
        if (c == '[') return parseArray(out, err);
        if (c == '"') {
            out.type = JsonValue::String;
            return parseString(out.strVal, err);
        }
        if (c == 't' && s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out.type = JsonValue::Bool;
            out.boolVal = true;
            return true;
        }
        if (c == 'f' && s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out.type = JsonValue::Bool;
            out.boolVal = false;
            return true;
        }
        if (c == 'n' && s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out.type = JsonValue::Null;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parseNumber(out, err);
        }
        err = std::string("Unexpected JSON token at position ") + std::to_string(pos_);
        return false;
    }

    bool parseString(std::string& out, std::string& err) {
        if (s_[pos_] != '"') {
            err = "Expected '\"' in JSON string.";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    err = "Unterminated escape in JSON string.";
                    return false;
                }
                char esc = s_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated JSON string.";
        return false;
    }

    bool parseNumber(JsonValue& out, std::string& err) {
        const char* start = s_.c_str() + pos_;
        char* endPtr = nullptr;
        double val = std::strtod(start, &endPtr);
        if (endPtr == start || !std::isfinite(val)) {
            err = "Invalid number in JSON.";
            return false;
        }
        pos_ = static_cast<size_t>(endPtr - s_.c_str());
        out.type = JsonValue::Number;
        out.numVal = val;
        return true;
    }

    bool parseArray(JsonValue& out, std::string& err) {
        ++pos_; // skip '['
        out.type = JsonValue::Array;
        out.arrVal.clear();
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            JsonValue elem;
            if (!parseValue(elem, err)) return false;
            out.arrVal.push_back(std::move(elem));
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            err = "Expected ',' or ']' in JSON array.";
            return false;
        }
        err = "Unterminated JSON array.";
        return false;
    }

    bool parseObject(JsonValue& out, std::string& err) {
        ++pos_; // skip '{'
        out.type = JsonValue::Object;
        out.objVal.clear();
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            skipWs();
            std::string key;
            if (pos_ >= s_.size() || s_[pos_] != '"') {
                err = "Expected string key in JSON object.";
                return false;
            }
            if (!parseString(key, err)) return false;
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                err = "Expected ':' after JSON object key.";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parseValue(val, err)) return false;
            out.objVal[key] = std::move(val);
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            err = "Expected ',' or '}' in JSON object.";
            return false;
        }
        err = "Unterminated JSON object.";
        return false;
    }
};

} // namespace

// ============================================================================
// EXIF Orientation Parser & Transformer
// ============================================================================

int parseExifOrientation(const uint8_t* bytes, size_t len) {
    // Check JPEG SOI marker (0xFF 0xD8)
    if (!bytes || len < 12 || bytes[0] != 0xFF || bytes[1] != 0xD8) {
        return 1;
    }

    size_t pos = 2;
    while (pos + 4 <= len) {
        if (bytes[pos] != 0xFF) break;
        // Skip padding 0xFF bytes
        while (pos < len && bytes[pos] == 0xFF) ++pos;
        if (pos >= len) break;

        uint8_t marker = bytes[pos++];
        // SOS (0xDA) or EOI (0xD9) means metadata headers ended
        if (marker == 0xDA || marker == 0xD9) break;
        // Standalone markers without length
        if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) continue;

        if (pos + 2 > len) break;
        uint16_t segLen = (static_cast<uint16_t>(bytes[pos]) << 8) | bytes[pos + 1];
        if (segLen < 2 || pos + segLen > len) break;

        // APP1 (0xE1) with "Exif\0\0"
        if (marker == 0xE1 && segLen >= 16 &&
            std::memcmp(bytes + pos + 2, "Exif\0\0", 6) == 0) {
            const uint8_t* tiff = bytes + pos + 8;
            size_t tiffLen = segLen - 8;
            if (tiffLen < 8) return 1;

            bool littleEndian = false;
            if (tiff[0] == 'I' && tiff[1] == 'I') {
                littleEndian = true;
            } else if (tiff[0] == 'M' && tiff[1] == 'M') {
                littleEndian = false;
            } else {
                return 1;
            }

            if (readU16(tiff + 2, littleEndian) != 0x002A) return 1;
            uint32_t ifdOffset = readU32(tiff + 4, littleEndian);
            if (ifdOffset + 2 > tiffLen) return 1;

            uint16_t entryCount = readU16(tiff + ifdOffset, littleEndian);
            size_t entriesStart = ifdOffset + 2;
            for (uint16_t i = 0; i < entryCount; ++i) {
                size_t e = entriesStart + static_cast<size_t>(i) * 12;
                if (e + 12 > tiffLen) break;
                uint16_t tag = readU16(tiff + e, littleEndian);
                if (tag == 0x0112) { // Orientation tag
                    uint16_t orientation = readU16(tiff + e + 8, littleEndian);
                    if (orientation >= 1 && orientation <= 8) {
                        return static_cast<int>(orientation);
                    }
                    return 1;
                }
            }
            return 1;
        }
        pos += segLen;
    }
    return 1;
}

Image applyExifOrientation(const Image& img, int orientation) {
    if (!img.valid() || orientation <= 1 || orientation > 8) return img;
    switch (orientation) {
        case 2: return flipHorizontal(img);
        case 3: return rotate180(img);
        case 4: return flipVertical(img);
        case 5: {
            // Transpose: flip horizontal then rotate 90 CCW (equivalently flipV + rot90CW)
            return flipHorizontal(rotate90CW(img));
        }
        case 6: return rotate90CW(img);
        case 7: {
            // Transverse: flip horizontal then rotate 90 CW
            return flipHorizontal(rotate90CCW(img));
        }
        case 8: return rotate90CCW(img);
        default: return img;
    }
}

// ============================================================================
// Decode / Encode / Resize / Crop
// ============================================================================

Image decodeImage(const uint8_t* bytes, size_t len, std::string& err) {
    Image out;
    if (!bytes || len == 0) {
        err = "Empty image input.";
        return out;
    }
    // Reject absurd inputs (> 50 MB)
    if (len > 50u * 1024u * 1024u) {
        err = "Input file is too large (max 50 MB).";
        return out;
    }

    int orientation = parseExifOrientation(bytes, len);

    int w = 0, h = 0, comp = 0;
    unsigned char* raw = stbi_load_from_memory(bytes, static_cast<int>(len), &w, &h, &comp, 4);
    if (!raw || w <= 0 || h <= 0) {
        if (raw) stbi_image_free(raw);
        err = std::string("Invalid or unsupported image file: ") +
              (stbi_failure_reason() ? stbi_failure_reason() : "decode failed");
        return out;
    }

    // Prevent excessive memory usage (e.g., > 100 megapixels)
    if (static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > 100000000ULL) {
        stbi_image_free(raw);
        err = "Image dimensions exceed 100 megapixels.";
        return out;
    }

    out.width = w;
    out.height = h;
    size_t totalBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    out.data.assign(raw, raw + totalBytes);
    stbi_image_free(raw);

    if (orientation != 1) {
        out = applyExifOrientation(out, orientation);
    }
    return out;
}

std::vector<uint8_t> encodeJpeg(const Image& img, int quality, std::string& err) {
    std::vector<uint8_t> out;
    if (!img.valid()) {
        err = "Cannot encode invalid image to JPEG.";
        return out;
    }
    int q = std::max(1, std::min(100, quality));

    // Composite RGBA onto solid white background into 3-channel RGB buffer
    size_t pixelCount = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    std::vector<uint8_t> rgb(pixelCount * 3);
    for (size_t i = 0; i < pixelCount; ++i) {
        uint8_t r = img.data[i * 4 + 0];
        uint8_t g = img.data[i * 4 + 1];
        uint8_t b = img.data[i * 4 + 2];
        uint8_t a = img.data[i * 4 + 3];
        if (a == 255) {
            rgb[i * 3 + 0] = r;
            rgb[i * 3 + 1] = g;
            rgb[i * 3 + 2] = b;
        } else if (a == 0) {
            rgb[i * 3 + 0] = 255;
            rgb[i * 3 + 1] = 255;
            rgb[i * 3 + 2] = 255;
        } else {
            double alpha = a / 255.0;
            rgb[i * 3 + 0] = clampByte(r * alpha + 255.0 * (1.0 - alpha));
            rgb[i * 3 + 1] = clampByte(g * alpha + 255.0 * (1.0 - alpha));
            rgb[i * 3 + 2] = clampByte(b * alpha + 255.0 * (1.0 - alpha));
        }
    }

    out.reserve(pixelCount / 4 + 4096);
    int ok = stbi_write_jpg_to_func(writeCallback, &out, img.width, img.height, 3, rgb.data(), q);
    if (!ok || out.empty()) {
        err = "JPEG encoding failed.";
        out.clear();
    }
    return out;
}

std::vector<uint8_t> encodePng(const Image& img, std::string& err) {
    std::vector<uint8_t> out;
    if (!img.valid()) {
        err = "Cannot encode invalid image to PNG.";
        return out;
    }
    out.reserve(static_cast<size_t>(img.width) * static_cast<size_t>(img.height));
    int ok = stbi_write_png_to_func(
        writeCallback, &out, img.width, img.height, 4, img.data.data(), img.width * 4);
    if (!ok || out.empty()) {
        err = "PNG encoding failed.";
        out.clear();
    }
    return out;
}

Image resizeImage(const Image& img, int newW, int newH, std::string& err) {
    Image out;
    if (!img.valid()) {
        err = "Cannot resize invalid image.";
        return out;
    }
    if (newW <= 0 || newH <= 0 || newW > 16384 || newH > 16384) {
        err = "Invalid target resize dimensions.";
        return out;
    }
    if (newW == img.width && newH == img.height) {
        return img;
    }

    out.width = newW;
    out.height = newH;
    out.data.resize(static_cast<size_t>(newW) * static_cast<size_t>(newH) * 4);

    void* res = stbir_resize_uint8_srgb(
        img.data.data(), img.width, img.height, img.width * 4,
        out.data.data(), newW, newH, newW * 4,
        STBIR_RGBA);
    if (!res) {
        err = "Image resize failed.";
        out = Image{};
    }
    return out;
}

Image cropImage(const Image& img, int x, int y, int w, int h, std::string& err) {
    Image out;
    if (!img.valid()) {
        err = "Cannot crop invalid image.";
        return out;
    }

    // Clamp crop coordinates safely into image bounds
    int x0 = std::max(0, std::min(x, img.width - 1));
    int y0 = std::max(0, std::min(y, img.height - 1));
    int cw = std::min(w, img.width - x0);
    int ch = std::min(h, img.height - y0);

    if (cw <= 0 || ch <= 0) {
        err = "Crop dimensions must be greater than zero.";
        return out;
    }

    out.width = cw;
    out.height = ch;
    out.data.resize(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4);

    for (int row = 0; row < ch; ++row) {
        const uint8_t* srcRow = img.data.data() + (static_cast<size_t>(y0 + row) * img.width + x0) * 4;
        uint8_t* dstRow = out.data.data() + static_cast<size_t>(row) * cw * 4;
        std::memcpy(dstRow, srcRow, static_cast<size_t>(cw) * 4);
    }
    return out;
}

// ============================================================================
// Hand-Implemented Pixel Operations (No OpenCV)
// ============================================================================

Image flipHorizontal(const Image& img) {
    if (!img.valid()) return img;
    Image out;
    out.width = img.width;
    out.height = img.height;
    out.data.resize(img.data.size());

    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            size_t srcIdx = (static_cast<size_t>(y) * img.width + (img.width - 1 - x)) * 4;
            size_t dstIdx = (static_cast<size_t>(y) * img.width + x) * 4;
            std::memcpy(&out.data[dstIdx], &img.data[srcIdx], 4);
        }
    }
    return out;
}

Image flipVertical(const Image& img) {
    if (!img.valid()) return img;
    Image out;
    out.width = img.width;
    out.height = img.height;
    out.data.resize(img.data.size());

    size_t rowBytes = static_cast<size_t>(img.width) * 4;
    for (int y = 0; y < img.height; ++y) {
        const uint8_t* srcRow = img.data.data() + static_cast<size_t>(img.height - 1 - y) * rowBytes;
        uint8_t* dstRow = out.data.data() + static_cast<size_t>(y) * rowBytes;
        std::memcpy(dstRow, srcRow, rowBytes);
    }
    return out;
}

Image rotate90CW(const Image& img) {
    if (!img.valid()) return img;
    Image out;
    out.width = img.height;
    out.height = img.width;
    out.data.resize(img.data.size());

    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            int nx = img.height - 1 - y;
            int ny = x;
            size_t srcIdx = (static_cast<size_t>(y) * img.width + x) * 4;
            size_t dstIdx = (static_cast<size_t>(ny) * out.width + nx) * 4;
            std::memcpy(&out.data[dstIdx], &img.data[srcIdx], 4);
        }
    }
    return out;
}

Image rotate90CCW(const Image& img) {
    if (!img.valid()) return img;
    Image out;
    out.width = img.height;
    out.height = img.width;
    out.data.resize(img.data.size());

    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            int nx = y;
            int ny = img.width - 1 - x;
            size_t srcIdx = (static_cast<size_t>(y) * img.width + x) * 4;
            size_t dstIdx = (static_cast<size_t>(ny) * out.width + nx) * 4;
            std::memcpy(&out.data[dstIdx], &img.data[srcIdx], 4);
        }
    }
    return out;
}

Image rotate180(const Image& img) {
    if (!img.valid()) return img;
    Image out;
    out.width = img.width;
    out.height = img.height;
    out.data.resize(img.data.size());

    size_t n = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    for (size_t i = 0; i < n; ++i) {
        size_t srcIdx = (n - 1 - i) * 4;
        size_t dstIdx = i * 4;
        std::memcpy(&out.data[dstIdx], &img.data[srcIdx], 4);
    }
    return out;
}

Image rotateArbitrary(const Image& img, double angleDeg,
                      uint8_t bgR, uint8_t bgG, uint8_t bgB, uint8_t bgA) {
    if (!img.valid()) return img;

    // Normalize angle to [0, 360)
    double norm = std::fmod(angleDeg, 360.0);
    if (norm < 0.0) norm += 360.0;

    if (std::abs(norm) < 1e-6 || std::abs(norm - 360.0) < 1e-6) return img;
    if (std::abs(norm - 90.0) < 1e-6) return rotate90CW(img);
    if (std::abs(norm - 180.0) < 1e-6) return rotate180(img);
    if (std::abs(norm - 270.0) < 1e-6) return rotate90CCW(img);

    constexpr double kPi = 3.14159265358979323846;
    double rad = norm * kPi / 180.0;
    double cosA = std::cos(rad);
    double sinA = std::sin(rad);

    // Compute new bounding box so rotated corners are not cropped
    int newW = std::max(1, static_cast<int>(std::ceil(
        std::abs(img.width * cosA) + std::abs(img.height * sinA))));
    int newH = std::max(1, static_cast<int>(std::ceil(
        std::abs(img.width * sinA) + std::abs(img.height * cosA))));

    Image out;
    out.width = newW;
    out.height = newH;
    out.data.resize(static_cast<size_t>(newW) * static_cast<size_t>(newH) * 4);

    double srcCx = (img.width - 1) * 0.5;
    double srcCy = (img.height - 1) * 0.5;
    double dstCx = (newW - 1) * 0.5;
    double dstCy = (newH - 1) * 0.5;

    for (int dy = 0; dy < newH; ++dy) {
        double ry = dy - dstCy;
        for (int dx = 0; dx < newW; ++dx) {
            double rx = dx - dstCx;

            // Inverse rotation (clockwise screen coords)
            double sx = cosA * rx + sinA * ry + srcCx;
            double sy = -sinA * rx + cosA * ry + srcCy;

            size_t dstIdx = (static_cast<size_t>(dy) * newW + dx) * 4;

            if (sx < 0.0 || sx > img.width - 1 || sy < 0.0 || sy > img.height - 1) {
                out.data[dstIdx + 0] = bgR;
                out.data[dstIdx + 1] = bgG;
                out.data[dstIdx + 2] = bgB;
                out.data[dstIdx + 3] = bgA;
                continue;
            }

            // Bilinear interpolation across 4 neighboring pixels
            int x0 = static_cast<int>(std::floor(sx));
            int y0 = static_cast<int>(std::floor(sy));
            int x1 = std::min(x0 + 1, img.width - 1);
            int y1 = std::min(y0 + 1, img.height - 1);
            double fx = sx - x0;
            double fy = sy - y0;

            size_t i00 = (static_cast<size_t>(y0) * img.width + x0) * 4;
            size_t i10 = (static_cast<size_t>(y0) * img.width + x1) * 4;
            size_t i01 = (static_cast<size_t>(y1) * img.width + x0) * 4;
            size_t i11 = (static_cast<size_t>(y1) * img.width + x1) * 4;

            for (int c = 0; c < 4; ++c) {
                double top = img.data[i00 + c] * (1.0 - fx) + img.data[i10 + c] * fx;
                double bot = img.data[i01 + c] * (1.0 - fx) + img.data[i11 + c] * fx;
                out.data[dstIdx + c] = clampByte(top * (1.0 - fy) + bot * fy);
            }
        }
    }
    return out;
}

void adjustBCS(Image& img, double brightness, double contrast, double saturation) {
    if (!img.valid()) return;

    double b = std::max(-100.0, std::min(100.0, brightness));
    double c = std::max(-100.0, std::min(100.0, contrast));
    double s = std::max(-100.0, std::min(100.0, saturation));

    double bShift = (b / 100.0) * 255.0;
    double cMapped = (c / 100.0) * 255.0;
    double cFactor = (259.0 * (cMapped + 255.0)) / (255.0 * (259.0 - cMapped));
    double satFactor = 1.0 + (s / 100.0);

    size_t n = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    for (size_t i = 0; i < n; ++i) {
        double r = img.data[i * 4 + 0];
        double g = img.data[i * 4 + 1];
        double bl = img.data[i * 4 + 2];

        // 1. Brightness
        r += bShift;
        g += bShift;
        bl += bShift;

        // 2. Contrast (around midpoint 128)
        r = cFactor * (r - 128.0) + 128.0;
        g = cFactor * (g - 128.0) + 128.0;
        bl = cFactor * (bl - 128.0) + 128.0;

        // 3. Saturation (interpolate between Rec.601 luminance and RGB)
        if (std::abs(satFactor - 1.0) > 1e-6) {
            double lum = 0.299 * r + 0.587 * g + 0.114 * bl;
            r = lum + (r - lum) * satFactor;
            g = lum + (g - lum) * satFactor;
            bl = lum + (bl - lum) * satFactor;
        }

        img.data[i * 4 + 0] = clampByte(r);
        img.data[i * 4 + 1] = clampByte(g);
        img.data[i * 4 + 2] = clampByte(bl);
    }
}

void applyGrayscale(Image& img) {
    if (!img.valid()) return;
    size_t n = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    for (size_t i = 0; i < n; ++i) {
        double r = img.data[i * 4 + 0];
        double g = img.data[i * 4 + 1];
        double b = img.data[i * 4 + 2];
        uint8_t y = clampByte(0.299 * r + 0.587 * g + 0.114 * b);
        img.data[i * 4 + 0] = y;
        img.data[i * 4 + 1] = y;
        img.data[i * 4 + 2] = y;
    }
}

void applySepia(Image& img) {
    if (!img.valid()) return;
    size_t n = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    for (size_t i = 0; i < n; ++i) {
        double r = img.data[i * 4 + 0];
        double g = img.data[i * 4 + 1];
        double b = img.data[i * 4 + 2];

        double nr = 0.393 * r + 0.769 * g + 0.189 * b;
        double ng = 0.349 * r + 0.686 * g + 0.168 * b;
        double nb = 0.272 * r + 0.534 * g + 0.131 * b;

        img.data[i * 4 + 0] = clampByte(nr);
        img.data[i * 4 + 1] = clampByte(ng);
        img.data[i * 4 + 2] = clampByte(nb);
    }
}

Image applyBlur(const Image& img, int radius) {
    if (!img.valid() || radius <= 0) return img;
    int r = std::max(1, std::min(15, radius));

    // Build 1D Gaussian kernel
    int kSize = 2 * r + 1;
    std::vector<double> kernel(kSize);
    double sigma = std::max(0.5, r * 0.5);
    double sum = 0.0;
    for (int i = -r; i <= r; ++i) {
        double w = std::exp(-(i * i) / (2.0 * sigma * sigma));
        kernel[i + r] = w;
        sum += w;
    }
    for (double& w : kernel) w /= sum;

    Image temp;
    temp.width = img.width;
    temp.height = img.height;
    temp.data.resize(img.data.size());

    // Pass 1: Horizontal blur
    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            for (int k = -r; k <= r; ++k) {
                int sx = std::max(0, std::min(img.width - 1, x + k));
                double w = kernel[k + r];
                size_t idx = (static_cast<size_t>(y) * img.width + sx) * 4;
                acc[0] += img.data[idx + 0] * w;
                acc[1] += img.data[idx + 1] * w;
                acc[2] += img.data[idx + 2] * w;
                acc[3] += img.data[idx + 3] * w;
            }
            size_t dstIdx = (static_cast<size_t>(y) * img.width + x) * 4;
            temp.data[dstIdx + 0] = clampByte(acc[0]);
            temp.data[dstIdx + 1] = clampByte(acc[1]);
            temp.data[dstIdx + 2] = clampByte(acc[2]);
            temp.data[dstIdx + 3] = clampByte(acc[3]);
        }
    }

    Image out;
    out.width = img.width;
    out.height = img.height;
    out.data.resize(img.data.size());

    // Pass 2: Vertical blur
    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            for (int k = -r; k <= r; ++k) {
                int sy = std::max(0, std::min(img.height - 1, y + k));
                double w = kernel[k + r];
                size_t idx = (static_cast<size_t>(sy) * img.width + x) * 4;
                acc[0] += temp.data[idx + 0] * w;
                acc[1] += temp.data[idx + 1] * w;
                acc[2] += temp.data[idx + 2] * w;
                acc[3] += temp.data[idx + 3] * w;
            }
            size_t dstIdx = (static_cast<size_t>(y) * img.width + x) * 4;
            out.data[dstIdx + 0] = clampByte(acc[0]);
            out.data[dstIdx + 1] = clampByte(acc[1]);
            out.data[dstIdx + 2] = clampByte(acc[2]);
            out.data[dstIdx + 3] = clampByte(acc[3]);
        }
    }
    return out;
}

Image applySharpen(const Image& img, double strength) {
    if (!img.valid() || strength <= 0.0) return img;
    double a = std::max(0.0, std::min(3.0, strength));

    // 3x3 sharpening kernel: center = 1 + 4*a, cardinal neighbors = -a
    Image out;
    out.width = img.width;
    out.height = img.height;
    out.data.resize(img.data.size());

    for (int y = 0; y < img.height; ++y) {
        int yUp = std::max(0, y - 1);
        int yDn = std::min(img.height - 1, y + 1);
        for (int x = 0; x < img.width; ++x) {
            int xLt = std::max(0, x - 1);
            int xRt = std::min(img.width - 1, x + 1);

            size_t iC = (static_cast<size_t>(y) * img.width + x) * 4;
            size_t iU = (static_cast<size_t>(yUp) * img.width + x) * 4;
            size_t iD = (static_cast<size_t>(yDn) * img.width + x) * 4;
            size_t iL = (static_cast<size_t>(y) * img.width + xLt) * 4;
            size_t iR = (static_cast<size_t>(y) * img.width + xRt) * 4;

            for (int c = 0; c < 3; ++c) {
                double val = (1.0 + 4.0 * a) * img.data[iC + c] -
                             a * (img.data[iU + c] + img.data[iD + c] +
                                  img.data[iL + c] + img.data[iR + c]);
                out.data[iC + c] = clampByte(val);
            }
            out.data[iC + 3] = img.data[iC + 3];
        }
    }
    return out;
}

Image compositeOnBackground(const Image& img, uint8_t r, uint8_t g, uint8_t b) {
    if (!img.valid()) return img;
    Image out;
    out.width = img.width;
    out.height = img.height;
    out.data.resize(img.data.size());

    size_t n = static_cast<size_t>(img.width) * static_cast<size_t>(img.height);
    for (size_t i = 0; i < n; ++i) {
        double alpha = img.data[i * 4 + 3] / 255.0;
        out.data[i * 4 + 0] = clampByte(img.data[i * 4 + 0] * alpha + r * (1.0 - alpha));
        out.data[i * 4 + 1] = clampByte(img.data[i * 4 + 1] * alpha + g * (1.0 - alpha));
        out.data[i * 4 + 2] = clampByte(img.data[i * 4 + 2] * alpha + b * (1.0 - alpha));
        out.data[i * 4 + 3] = 255;
    }
    return out;
}

Image applyOperationsJson(const Image& src, const std::string& operationsJson,
                          std::string& outFormat, int& outQuality, std::string& err) {
    outFormat = "jpg";
    outQuality = 92;

    if (!src.valid()) {
        err = "Invalid source image.";
        return Image{};
    }
    if (operationsJson.empty()) {
        return src;
    }

    JsonValue root;
    JsonParser parser(operationsJson);
    if (!parser.parse(root, err)) {
        return Image{};
    }

    const std::vector<JsonValue>* ops = nullptr;
    int maxPreviewDim = 0;

    if (root.type == JsonValue::Array) {
        ops = &root.arrVal;
    } else if (root.type == JsonValue::Object) {
        outFormat = root.getString("format", "jpg");
        outQuality = std::max(1, std::min(100, root.getInt("quality", 92)));
        maxPreviewDim = root.getInt("maxPreviewDim", 0);
        const JsonValue* opsVal = root.get("operations");
        if (opsVal && opsVal->type == JsonValue::Array) {
            ops = &opsVal->arrVal;
        } else if (!opsVal) {
            ops = nullptr;
        } else {
            err = "'operations' field must be an array.";
            return Image{};
        }
    } else {
        err = "operationsJson must be a JSON array or object.";
        return Image{};
    }

    Image current = src;
    if (ops) {
        for (const JsonValue& step : *ops) {
            if (step.type != JsonValue::Object) continue;
            std::string op = step.getString("op");
            if (op == "rotate") {
                double angle = step.getNumber("angle", 0.0);
                uint8_t bgA = (outFormat == "png") ? 0 : 255;
                current = rotateArbitrary(current, angle, 255, 255, 255, bgA);
            } else if (op == "flipH") {
                current = flipHorizontal(current);
            } else if (op == "flipV") {
                current = flipVertical(current);
            } else if (op == "crop") {
                int cx = step.getInt("x", 0);
                int cy = step.getInt("y", 0);
                int cw = step.getInt("w", current.width);
                int ch = step.getInt("h", current.height);
                current = cropImage(current, cx, cy, cw, ch, err);
                if (!err.empty()) return Image{};
            } else if (op == "resize") {
                int rw = step.getInt("w", current.width);
                int rh = step.getInt("h", current.height);
                current = resizeImage(current, rw, rh, err);
                if (!err.empty()) return Image{};
            } else if (op == "bcs") {
                double b = step.getNumber("brightness", 0.0);
                double c = step.getNumber("contrast", 0.0);
                double s = step.getNumber("saturation", 0.0);
                adjustBCS(current, b, c, s);
            } else if (op == "grayscale") {
                if (step.getBool("enabled", true)) applyGrayscale(current);
            } else if (op == "sepia") {
                if (step.getBool("enabled", true)) applySepia(current);
            } else if (op == "blur") {
                int radius = step.getInt("radius", 0);
                if (radius > 0) current = applyBlur(current, radius);
            } else if (op == "sharpen") {
                double strength = step.getNumber("strength", 0.0);
                if (strength > 0.0) current = applySharpen(current, strength);
            }
        }
    }

    // Optional fast preview downscale applied after edits
    if (maxPreviewDim > 0 && (current.width > maxPreviewDim || current.height > maxPreviewDim)) {
        double scale = static_cast<double>(maxPreviewDim) /
                       static_cast<double>(std::max(current.width, current.height));
        int pw = std::max(1, static_cast<int>(std::lround(current.width * scale)));
        int ph = std::max(1, static_cast<int>(std::lround(current.height * scale)));
        current = resizeImage(current, pw, ph, err);
        if (!err.empty()) return Image{};
    }

    return current;
}

} // namespace pictools
