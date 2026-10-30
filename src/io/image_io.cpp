#include "io/image_io.h"

#include "screen/gray_space.h"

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
    ReaderOptions options;
    options.raw = rawDevelopOptions(); // resolve the legacy default once
    return openReader(path, options);
}

std::unique_ptr<ImageReader> openReader(const std::string& path,
                                        const ReaderOptions& options) {
    std::string ext = extensionLower(path);
    if (ext == "tif" || ext == "tiff") return openTiffReader(path);
    if (ext == "png") return openPngReader(path);
    if (ext == "jpg" || ext == "jpeg") return openJpegReader(path);
    if (isRawExtension(ext)) return openRawReader(path, options.raw);
    throw std::runtime_error("unsupported input format: ." + ext);
}

std::unique_ptr<ImageWriter> openWriter(const std::string& path, int64_t width,
                                        int64_t height, int channels,
                                        const WriterOptions& opt) {
    // Reject invalid shapes/options before any destination file is created
    // or a size derived from them is used to size a buffer.
    validateImageShape(width, height, channels);
    validateWriterOptions(opt);

    if (opt.grayscale && channels == 4) {
        // No matte/alpha-channel policy exists yet for a grayscale export
        // of a source that carries transparency: fail before any
        // destination file is created rather than silently discard alpha
        // inside the RGB-to-gray adapter.
        throw std::runtime_error(
            "grayscale export has no transparency policy for an RGBA "
            "source: flatten against a matte, or export RGBA colour, "
            "before requesting a greyscale file");
    }
    if (opt.grayscale && (channels == 1 || channels == 3)) {
        // Open the real file as 1-channel tagged with the gray profile,
        // then wrap it so the pipeline output (already-mono or RGB alike)
        // is routed through the same requested-gamma conversion.
        WriterOptions inner = opt;
        inner.grayscale = false;
        inner.icc = screen::grayProfileIcc(opt.grayGamma);
        auto innerW = openWriter(path, width, height, 1, inner);
        screen::GraySpace gs;
        gs.gamma = opt.grayGamma;
        return screen::makeGrayWriter(std::move(innerW),
                                      static_cast<int>(width), opt.icc,
                                       channels, gs);
    }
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
