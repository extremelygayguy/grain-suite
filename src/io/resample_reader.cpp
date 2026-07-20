#include "io/resample_reader.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace grain {

namespace {

constexpr double kPi = 3.14159265358979323846;

double sinc(double t) {
    if (std::abs(t) < 1e-9) return 1.0;
    const double x = kPi * t;
    return std::sin(x) / x;
}

// Lanczos-3 kernel, stretched by `scale` for downsampling.
double lanczos3(double t, double scale) {
    t /= scale;
    if (std::abs(t) >= 3.0) return 0.0;
    return sinc(t) * sinc(t / 3.0);
}

} // namespace

ResampleReader::ResampleReader(std::unique_ptr<ImageReader> src, int64_t outW,
                               int64_t outH)
    : src_(std::move(src)) {
    if (outW <= 0 || outH <= 0)
        throw std::runtime_error("resample target has no pixels");
    info_ = src_->info();
    srcW_ = info_.width;
    srcH_ = info_.height;
    ch_ = info_.channels;
    info_.width = outW;
    info_.height = outH;
    ratioX_ = static_cast<double>(srcW_) / static_cast<double>(outW);
    ratioY_ = static_cast<double>(srcH_) / static_cast<double>(outH);
    scaleX_ = std::max(1.0, ratioX_);
    scaleY_ = std::max(1.0, ratioY_);
    supportX_ = 3.0 * scaleX_;
    supportY_ = 3.0 * scaleY_;
    srcRowBuf_.resize(static_cast<size_t>(srcW_) * ch_);
    buildXContribs();
}

void ResampleReader::buildXContribs() {
    const int64_t outW = info_.width;
    xContribs_.resize(static_cast<size_t>(outW));
    for (int64_t x = 0; x < outW; ++x) {
        // Global-frame center of output pixel x in source coordinates.
        const double c = (static_cast<double>(x) + 0.5) * ratioX_ - 0.5;
        const int64_t i0 = static_cast<int64_t>(std::floor(c - supportX_)) + 1;
        const int64_t i1 = static_cast<int64_t>(std::floor(c + supportX_));
        Contrib& ct = xContribs_[static_cast<size_t>(x)];
        ct.start = i0;
        ct.weights.resize(static_cast<size_t>(i1 - i0 + 1));
        double sum = 0.0;
        for (int64_t i = i0; i <= i1; ++i) {
            const double w = lanczos3(static_cast<double>(i) - c, scaleX_);
            ct.weights[static_cast<size_t>(i - i0)] = static_cast<float>(w);
            sum += w;
        }
        if (sum != 0.0)
            for (float& w : ct.weights)
                w = static_cast<float>(w / sum);
    }
}

ResampleReader::Contrib ResampleReader::yContrib(int64_t y) const {
    const double c = (static_cast<double>(y) + 0.5) * ratioY_ - 0.5;
    const int64_t i0 = static_cast<int64_t>(std::floor(c - supportY_)) + 1;
    const int64_t i1 = static_cast<int64_t>(std::floor(c + supportY_));
    Contrib ct;
    ct.start = i0;
    ct.weights.resize(static_cast<size_t>(i1 - i0 + 1));
    double sum = 0.0;
    for (int64_t i = i0; i <= i1; ++i) {
        const double w = lanczos3(static_cast<double>(i) - c, scaleY_);
        ct.weights[static_cast<size_t>(i - i0)] = static_cast<float>(w);
        sum += w;
    }
    if (sum != 0.0)
        for (float& w : ct.weights)
            w = static_cast<float>(w / sum);
    return ct;
}

void ResampleReader::ensureSourceRows(int64_t upTo) {
    upTo = std::min(upTo, srcH_ - 1);
    while (srcNext_ <= upTo) {
        src_->readRows(1, srcRowBuf_.data());
        // Horizontal pass immediately; only the resampled row is kept.
        std::vector<float> out(static_cast<size_t>(info_.width) * ch_, 0.0f);
        for (int64_t x = 0; x < info_.width; ++x) {
            const Contrib& ct = xContribs_[static_cast<size_t>(x)];
            float acc[4] = {0, 0, 0, 0};
            for (size_t k = 0; k < ct.weights.size(); ++k) {
                const int64_t sx = std::clamp<int64_t>(
                    ct.start + static_cast<int64_t>(k), 0, srcW_ - 1);
                const float* px = srcRowBuf_.data() + sx * ch_;
                const float w = ct.weights[k];
                for (int c = 0; c < ch_; ++c) acc[c] += w * px[c];
            }
            float* dst = out.data() + x * ch_;
            for (int c = 0; c < ch_; ++c) dst[c] = acc[c];
        }
        rows_.push_back(std::move(out));
        ++srcNext_;
    }
}

void ResampleReader::produceRow(int64_t y, float* dst) {
    const Contrib ct = yContrib(y);
    const int64_t last =
        ct.start + static_cast<int64_t>(ct.weights.size()) - 1;
    ensureSourceRows(last);

    // Evict rows no future output row will need. Output rows are produced
    // in order, so the low edge of the needed window is monotone.
    const int64_t needFrom = std::clamp<int64_t>(ct.start, 0, srcH_ - 1);
    while (rowsBase_ < needFrom && !rows_.empty()) {
        rows_.pop_front();
        ++rowsBase_;
    }

    const int64_t outW = info_.width;
    std::fill(dst, dst + outW * ch_, 0.0f);
    for (size_t k = 0; k < ct.weights.size(); ++k) {
        const int64_t sy = std::clamp<int64_t>(
            ct.start + static_cast<int64_t>(k), 0, srcH_ - 1);
        const float w = ct.weights[k];
        if (w == 0.0f) continue;
        const std::vector<float>& row =
            rows_[static_cast<size_t>(sy - rowsBase_)];
        const float* srcp = row.data();
        for (int64_t i = 0; i < outW * ch_; ++i) dst[i] += w * srcp[i];
    }
}

void ResampleReader::readRows(int count, float* dst) {
    for (int i = 0; i < count; ++i) {
        if (outNext_ >= info_.height)
            throw std::runtime_error("ResampleReader: read past end");
        produceRow(outNext_, dst + static_cast<size_t>(i) * info_.width * ch_);
        ++outNext_;
    }
}

} // namespace grain
