#include "gui/viewport.h"

#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace grain {

Viewport::Viewport(QWidget* parent) : QWidget(parent) {
    setMinimumSize(320, 240);
    setCursor(Qt::OpenHandCursor);
    setAutoFillBackground(false);
}

void Viewport::setImageSize(int64_t w, int64_t h) {
    imgW_ = w;
    imgH_ = h;
    zoom_ = 0.0; // fit
    centerX_ = w / 2.0;
    centerY_ = h / 2.0;
    preview_ = QImage();
    emit viewChanged();
}

void Viewport::setZoom(double z) {
    zoom_ = z;
    emit viewChanged();
}

void Viewport::fitAndCenter() {
    zoom_ = 0.0;
    centerX_ = imgW_ / 2.0;
    centerY_ = imgH_ / 2.0;
    update();
    emit viewChanged();
}

double Viewport::effectiveZoom() const {
    if (imgW_ <= 0 || imgH_ <= 0) return 1.0;
    if (zoom_ > 0.0) return zoom_;
    double fit = std::min(width() / static_cast<double>(imgW_),
                          height() / static_cast<double>(imgH_));
    return std::min(fit, 1.0);
}

Viewport::View Viewport::currentView() const {
    View v;
    if (imgW_ <= 0 || imgH_ <= 0 || width() <= 0) return v;
    double ez = effectiveZoom();
    v.zoom = ez;
    v.step = ez >= 1.0 ? 1 : std::max(1, static_cast<int>(std::floor(1.0 / ez)));
    // The rendered extent is quantized to the step bucket, not the
    // continuous zoom: cover the bucket's worst-case widget footprint so
    // zooming within one bucket yields the *same* View (paintEvent
    // rescales the existing render) instead of a fresh render+refine.
    int64_t needW = v.step == 1
                        ? width()
                        : static_cast<int64_t>(width()) * (v.step + 1);
    int64_t needH = v.step == 1
                        ? height()
                        : static_cast<int64_t>(height()) * (v.step + 1);
    v.srcW = std::min<int64_t>(imgW_, needW + v.step);
    v.srcH = std::min<int64_t>(imgH_, needH + v.step);
    v.x0 = std::clamp<int64_t>(static_cast<int64_t>(centerX_ - v.srcW / 2.0), 0,
                               std::max<int64_t>(0, imgW_ - v.srcW));
    v.y0 = std::clamp<int64_t>(static_cast<int64_t>(centerY_ - v.srcH / 2.0), 0,
                               std::max<int64_t>(0, imgH_ - v.srcH));
    // Align to the decimation grid: drafts land exactly where they are
    // displayed, and sub-step pans do not change the View at all.
    v.x0 -= v.x0 % v.step;
    v.y0 -= v.y0 % v.step;
    v.outW = static_cast<int>((v.srcW + v.step - 1) / v.step);
    v.outH = static_cast<int>((v.srcH + v.step - 1) / v.step);
    return v;
}

void Viewport::setPreview(const QImage& img, const View& v) {
    preview_ = img;
    previewView_ = v;
    update();
}

void Viewport::setOverlay(const QString& text) {
    if (overlay_ == text) return;
    overlay_ = text;
    update();
}

void Viewport::setSurround(const QColor& c) {
    if (surround_ == c) return;
    surround_ = c;
    update();
}

void Viewport::setImageShadow(bool on) {
    if (shadow_ == on) return;
    shadow_ = on;
    update();
}

void Viewport::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), surround_);
    if (preview_.isNull() || !previewView_.valid()) {
        p.setPen(surround_.value() > 128 ? QColor(70, 70, 70)
                                         : QColor(150, 150, 150));
        p.drawText(rect(), Qt::AlignCenter,
                   imgW_ > 0 ? QStringLiteral("Rendering preview…")
                             : QStringLiteral("Drop an image here to begin\n"
                                              "(TIFF, PNG, or JPEG — or use Open Image…)"));
        return;
    }
    // Map the (possibly stale) preview into the current view so pan/zoom
    // feels immediate; the debounced re-render replaces it moments later.
    double ez = effectiveZoom();
    const View& v = previewView_;
    double sx = (v.x0 - (centerX_ - width() / (2.0 * ez))) * ez;
    double sy = (v.y0 - (centerY_ - height() / (2.0 * ez))) * ez;
    QRectF target(sx, sy, static_cast<double>(v.outW) * v.step * ez,
                  static_cast<double>(v.outH) * v.step * ez);
    if (shadow_ && !target.contains(rect())) {
        // Soft drop shadow: stacked translucent rings, biased downward.
        p.setPen(Qt::NoPen);
        p.setRenderHint(QPainter::Antialiasing, true);
        for (int i = 16; i >= 1; --i) {
            p.setBrush(QColor(0, 0, 0, 7));
            p.drawRoundedRect(
                target.adjusted(-i, -i * 0.5, i, i * 1.5),
                static_cast<double>(i), static_cast<double>(i));
        }
        p.setRenderHint(QPainter::Antialiasing, false);
    }
    p.setRenderHint(QPainter::SmoothPixmapTransform, ez < 1.0);
    p.drawImage(target, preview_);

    if (!overlay_.isEmpty()) {
        QFont f = p.font();
        f.setPointSizeF(13.0);
        p.setFont(f);
        QFontMetrics fm(f);
        QRectF box = QRectF(fm.boundingRect(overlay_)).adjusted(-16, -9, 16, 9);
        box.moveCenter(QPointF(rect().center()));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(18, 18, 18, 190));
        p.drawRoundedRect(box, 9, 9);
        p.setPen(QColor(232, 163, 61)); // amber
        p.drawText(box, Qt::AlignCenter, overlay_);
    }
}

void Viewport::resizeEvent(QResizeEvent*) { emit viewChanged(); }

void Viewport::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    dragging_ = true;
    dragStart_ = e->position();
    dragCX_ = centerX_;
    dragCY_ = centerY_;
    setCursor(Qt::ClosedHandCursor);
}

void Viewport::mouseMoveEvent(QMouseEvent* e) {
    if (!dragging_) return;
    double ez = effectiveZoom();
    centerX_ = std::clamp(dragCX_ - (e->position().x() - dragStart_.x()) / ez,
                          0.0, static_cast<double>(imgW_));
    centerY_ = std::clamp(dragCY_ - (e->position().y() - dragStart_.y()) / ez,
                          0.0, static_cast<double>(imgH_));
    update();
    emit viewChanged();
}

void Viewport::mouseReleaseEvent(QMouseEvent*) {
    dragging_ = false;
    setCursor(Qt::OpenHandCursor);
}

void Viewport::wheelEvent(QWheelEvent* e) {
    if (imgW_ <= 0) return;
    double factor = std::pow(1.0015, e->angleDelta().y());
    zoom_ = std::clamp(effectiveZoom() * factor, 0.02, 8.0);
    update();
    emit viewChanged();
}

} // namespace grain
