// Streaming image I/O: sequential row access so the pipeline never holds a
// full image in memory. Pixels cross this boundary as interleaved float
// [0,1] in the file's native encoding (linearization happens later).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace grain {

enum class AlphaAssociation {
    None,
    Unassociated,
};

struct ImageInfo {
    int64_t width = 0;
    int64_t height = 0;
    int channels = 0; // 1 gray, 3 RGB, 4 RGBA
    int bitDepth = 8; // source/target bits per sample (8 or 16)
    std::vector<uint8_t> icc; // embedded ICC profile bytes, may be empty
    // Pixels crossing the ImageReader boundary always carry straight alpha.
    // Readers must normalize associated source data before publishing it.
    AlphaAssociation alphaAssociation = AlphaAssociation::None;
};

class ImageReader {
public:
    virtual ~ImageReader() = default;
    virtual const ImageInfo& info() const = 0;
    // Reads `count` rows sequentially into dst (count*width*channels floats).
    virtual void readRows(int count, float* dst) = 0;
};

struct WriterOptions {
    int bitDepth = 16;
    float dpi = 0.0f; // 0 = omit resolution metadata
    std::vector<uint8_t> icc;
    std::string compression = "zip"; // tiff: none | lzw | zip
    // Greyscale output: convert the RGB result to a single 16-bit channel
    // with the chosen gray working gamma, embedding a matching Gray ICC.
    bool grayscale = false;
    double grayGamma = 2.2; // 2.2 (~sGray) | 1.8 | 1.0 (linear)
};

class ImageWriter {
public:
    virtual ~ImageWriter() = default;
    // Writes `count` rows sequentially from src (count*width*channels floats).
    virtual void writeRows(int count, const float* src) = 0;
    virtual void finish() = 0; // flush and close; must be called once
};

// RAW development is part of reader identity.  Explicit ReaderOptions are
// immutable for one open/decode; the process-global accessors below exist
// only as compatibility defaults for legacy one-argument callers.
struct RawDevelopOptions {
    int highlightMode = 2; // 0 clip, 2 blend, 3 rebuild
    bool operator==(const RawDevelopOptions&) const = default;
};

struct ReaderOptions {
    RawDevelopOptions raw;
    bool operator==(const ReaderOptions&) const = default;
};

// Dispatch on file extension (.tif/.tiff/.png). Throws std::runtime_error.
std::unique_ptr<ImageReader> openReader(const std::string& path);
std::unique_ptr<ImageReader> openReader(const std::string& path,
                                        const ReaderOptions& options);
std::unique_ptr<ImageWriter> openWriter(const std::string& path,
                                        int64_t width, int64_t height,
                                        int channels, const WriterOptions& opt);

// In io/tiff_io.cpp and io/png_io.cpp:
std::unique_ptr<ImageReader> openTiffReader(const std::string& path);
std::unique_ptr<ImageWriter> openTiffWriter(const std::string& path,
                                            int64_t w, int64_t h, int channels,
                                            const WriterOptions& opt);
std::unique_ptr<ImageReader> openPngReader(const std::string& path);
std::unique_ptr<ImageReader> openJpegReader(const std::string& path); // in jpeg_io.cpp
std::unique_ptr<ImageReader> openRawReader(const std::string& path,
                                           const RawDevelopOptions& options); // raw_io.cpp
bool isRawExtension(const std::string& extLower);

// Compatibility defaults used only by openReader(path).  New document and
// CLI code captures ReaderOptions once and uses the explicit overload.
void setRawDevelopOptions(const RawDevelopOptions& o);
RawDevelopOptions rawDevelopOptions();
std::unique_ptr<ImageWriter> openPngWriter(const std::string& path,
                                           int64_t w, int64_t h, int channels,
                                           const WriterOptions& opt);

} // namespace grain
