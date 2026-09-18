#include "io/image_io.h"

#include <cctype>
#include <stdexcept>

#include "core/resource_limits.h"

namespace grain {

namespace {
std::string extensionLower(const std::string& path) {
    auto dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot + 1);
    for (char& c : ext) c = static_cast<char>(std::tolower(c));
    return ext;
}
} // namespace

std::unique_ptr<ImageReader> openReader(const std::string& path) {
    std::string ext = extensionLower(path);
    if (ext == "tif" || ext == "tiff") return openTiffReader(path);
    if (ext == "png") return openPngReader(path);
    if (ext == "jpg" || ext == "jpeg") return openJpegReader(path);
    if (isRawExtension(ext)) return openRawReader(path);
    throw std::runtime_error("unsupported input format: ." + ext);
}

std::unique_ptr<ImageWriter> openWriter(const std::string& path, int64_t width,
                                        int64_t height, int channels,
                                        const WriterOptions& opt) {
    // Reject invalid shapes/options before any destination file is created
    // or a size derived from them is used to size a buffer.
    validateImageShape(width, height, channels);
    validateWriterOptions(opt);

    std::string ext = extensionLower(path);
    if (ext == "tif" || ext == "tiff")
        return openTiffWriter(path, width, height, channels, opt);
    if (ext == "png") return openPngWriter(path, width, height, channels, opt);
    if (ext == "jpg" || ext == "jpeg")
        throw std::runtime_error(
            "JPEG output not supported yet: fine grain compresses poorly "
            "under JPEG — export PNG (web) or TIFF (print) instead");
    throw std::runtime_error("unsupported output format: ." + ext);
}

} // namespace grain
