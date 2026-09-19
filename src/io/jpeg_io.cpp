// JPEG input (libjpeg-turbo). Read-only: JPEG is a lossy source format;
// grain output should go to TIFF/PNG (or future WebP), so no writer here.
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <stdexcept>

#include <jpeglib.h>

#include "io/image_io.h"

namespace grain {

namespace {

struct JpegError {
    jpeg_error_mgr mgr;
    jmp_buf jump;
    char message[JMSG_LENGTH_MAX] = {0};
};

void onJpegError(j_common_ptr cinfo) {
    auto* err = reinterpret_cast<JpegError*>(cinfo->err);
    (*cinfo->err->format_message)(cinfo, err->message);
    longjmp(err->jump, 1);
}

uint16_t readU16(const uint8_t* data, size_t size, size_t offset,
                 bool littleEndian) {
    if (offset > size || size - offset < 2)
        throw std::runtime_error("malformed EXIF orientation metadata");
    if (littleEndian)
        return static_cast<uint16_t>(data[offset] | (data[offset + 1] << 8));
    return static_cast<uint16_t>((data[offset] << 8) | data[offset + 1]);
}

uint32_t readU32(const uint8_t* data, size_t size, size_t offset,
                 bool littleEndian) {
    if (offset > size || size - offset < 4)
        throw std::runtime_error("malformed EXIF orientation metadata");
    if (littleEndian)
        return static_cast<uint32_t>(data[offset]) |
               (static_cast<uint32_t>(data[offset + 1]) << 8) |
               (static_cast<uint32_t>(data[offset + 2]) << 16) |
               (static_cast<uint32_t>(data[offset + 3]) << 24);
    return (static_cast<uint32_t>(data[offset]) << 24) |
           (static_cast<uint32_t>(data[offset + 1]) << 16) |
           (static_cast<uint32_t>(data[offset + 2]) << 8) |
           static_cast<uint32_t>(data[offset + 3]);
}

int exifOrientation(const JOCTET* payload, size_t payloadSize) {
    static constexpr uint8_t signature[] = {'E', 'x', 'i', 'f', 0, 0};
    if (payloadSize < sizeof(signature) ||
        std::memcmp(payload, signature, sizeof(signature)) != 0)
        return 1;
    const uint8_t* data = payload + sizeof(signature);
    const size_t size = payloadSize - sizeof(signature);
    if (size < 8) throw std::runtime_error("malformed EXIF orientation metadata");
    const bool littleEndian = data[0] == 'I' && data[1] == 'I';
    const bool bigEndian = data[0] == 'M' && data[1] == 'M';
    if (!littleEndian && !bigEndian)
        throw std::runtime_error("malformed EXIF byte order");
    if (readU16(data, size, 2, littleEndian) != 42)
        throw std::runtime_error("malformed EXIF TIFF header");
    const uint32_t ifdOffset = readU32(data, size, 4, littleEndian);
    if (ifdOffset > size || size - ifdOffset < 2)
        throw std::runtime_error("malformed EXIF IFD offset");
    const uint16_t count = readU16(data, size, ifdOffset, littleEndian);
    const size_t entries = static_cast<size_t>(count) * 12;
    const size_t firstEntry = static_cast<size_t>(ifdOffset) + 2;
    if (firstEntry > size || entries > size - firstEntry)
        throw std::runtime_error("malformed EXIF IFD entries");
    for (uint16_t i = 0; i < count; ++i) {
        const size_t entry = firstEntry + static_cast<size_t>(i) * 12;
        if (readU16(data, size, entry, littleEndian) != 0x0112) continue;
        if (readU16(data, size, entry + 2, littleEndian) != 3 ||
            readU32(data, size, entry + 4, littleEndian) != 1)
            throw std::runtime_error("malformed EXIF orientation entry");
        const uint16_t orientation =
            readU16(data, size, entry + 8, littleEndian);
        if (orientation < 1 || orientation > 8)
            throw std::runtime_error("invalid EXIF orientation value");
        return orientation;
    }
    return 1;
}

class JpegReader final : public ImageReader {
public:
    explicit JpegReader(const std::string& path) : path_(path) {
        fp_ = std::fopen(path.c_str(), "rb");
        if (!fp_) throw std::runtime_error("JPEG " + path + ": cannot open");

        cinfo_.err = jpeg_std_error(&err_.mgr);
        err_.mgr.error_exit = onJpegError;
        if (setjmp(err_.jump)) {
            std::string msg = err_.message;
            cleanup();
            throw std::runtime_error("JPEG " + path + ": " + msg);
        }
        jpeg_create_decompress(&cinfo_);
        created_ = true;
        jpeg_stdio_src(&cinfo_, fp_);
        jpeg_save_markers(&cinfo_, JPEG_APP0 + 1, 0xFFFF); // EXIF
        jpeg_save_markers(&cinfo_, JPEG_APP0 + 2, 0xFFFF); // ICC markers
        jpeg_read_header(&cinfo_, TRUE);

        try {
            for (jpeg_saved_marker_ptr marker = cinfo_.marker_list; marker;
                 marker = marker->next) {
                if (marker->marker != JPEG_APP0 + 1) continue;
                const int orientation =
                    exifOrientation(marker->data, marker->data_length);
                if (orientation != 1)
                    throw std::runtime_error(
                        "JPEG " + path +
                        ": EXIF orientation requires rotation or mirroring; unsupported");
            }
        } catch (...) {
            cleanup();
            throw;
        }

        cinfo_.out_color_space =
            cinfo_.jpeg_color_space == JCS_GRAYSCALE ? JCS_GRAYSCALE : JCS_RGB;
        jpeg_start_decompress(&cinfo_);

        info_.width = cinfo_.output_width;
        info_.height = cinfo_.output_height;
        info_.channels = cinfo_.output_components;
        info_.bitDepth = 8;

        JOCTET* iccData = nullptr;
        unsigned int iccLen = 0;
        if (jpeg_read_icc_profile(&cinfo_, &iccData, &iccLen) && iccLen > 0) {
            info_.icc.assign(iccData, iccData + iccLen);
            std::free(iccData);
        }
        rowBuf_.resize(static_cast<size_t>(info_.width) * info_.channels);
    }

    ~JpegReader() override { cleanup(); }

    const ImageInfo& info() const override { return info_; }

    void readRows(int count, float* dst) override {
        if (setjmp(err_.jump))
            throw std::runtime_error("JPEG " + path_ + ": " + err_.message);
        const int64_t rowVals = info_.width * info_.channels;
        for (int i = 0; i < count; ++i) {
            JSAMPROW row = rowBuf_.data();
            jpeg_read_scanlines(&cinfo_, &row, 1);
            float* out = dst + static_cast<int64_t>(i) * rowVals;
            for (int64_t k = 0; k < rowVals; ++k)
                out[k] = rowBuf_[k] * (1.0f / 255.0f);
        }
    }

private:
    void cleanup() {
        if (created_) {
            jpeg_destroy_decompress(&cinfo_);
            created_ = false;
        }
        if (fp_) {
            std::fclose(fp_);
            fp_ = nullptr;
        }
    }

    std::string path_;
    FILE* fp_ = nullptr;
    jpeg_decompress_struct cinfo_{};
    JpegError err_{};
    bool created_ = false;
    ImageInfo info_;
    std::vector<JSAMPLE> rowBuf_;
};

} // namespace

std::unique_ptr<ImageReader> openJpegReader(const std::string& path) {
    return std::make_unique<JpegReader>(path);
}

} // namespace grain
