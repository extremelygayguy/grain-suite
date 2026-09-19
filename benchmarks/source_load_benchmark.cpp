#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>

#include "core/source_document.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: grain_source_benchmark IMAGE [IMAGE ...]\n";
        return 2;
    }

    bool failed = false;
    for (int i = 1; i < argc; ++i) {
        const std::filesystem::path path(argv[i]);
        const auto started = std::chrono::steady_clock::now();
        grain::SourceDocument document;
        std::string error;
        const bool ok = document.load(path.string(), &error);
        const double seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();

        if (!ok) {
            std::cerr << path.string() << ": " << error << '\n';
            failed = true;
            continue;
        }

        std::error_code ec;
        const std::uintmax_t bytes = std::filesystem::file_size(path, ec);
        const auto snapshot = document.snapshot();
        const grain::ImageInfo info = snapshot ? snapshot->info : grain::ImageInfo{};
        const double megapixels = static_cast<double>(info.width) * info.height / 1e6;
        const double inputMiB = ec ? 0.0 : static_cast<double>(bytes) / (1u << 20);
        std::cout << path.filename().string()
                  << "\t" << info.width << 'x' << info.height
                  << "\t" << std::fixed << std::setprecision(1) << megapixels << " MP"
                  << "\t" << std::setprecision(3) << seconds << " s"
                  << "\t" << std::setprecision(1) << inputMiB << " MiB input\n";
    }
    return failed ? 1 : 0;
}
