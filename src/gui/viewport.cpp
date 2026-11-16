#include "gui/viewport.h"

#include "core/image_geometry.h"
#include "gui/style_kit.h"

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
    update();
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
    // Power-of-two decimation buckets: each covers a 2x zoom range, so a
    // wheel gesture rarely changes the bucket. paintEvent rescales the
    // existing render for display anywhere inside the bucket.
    if (ez >= 1.0) {
        v.step = 1;
    } else {
        int raw = std::max(1, static_cast<int>(std::floor(1.0 / ez)));
        int s = 1;
        while (s * 2 <= raw) s *= 2;
        v.step = s;
    }
    // Bucket-quantized extent (worst case the widget can need inside this
    // bucket) plus pan slack: the origin snaps to a coarse grid and the
    // extent is padded by two grid cells, so pans smaller than a grid cell
    // yield the *identical* View — no render at all.
    int64_t gridX = std::max<int64_t>(v.step,
                                      static_cast<int64_t>(width() / 6) * v.step);
    int64_t gridY = std::max<int64_t>(v.step,
                                      static_cast<int64_t>(height() / 6) * v.step);
    int64_t needW = ez >= 1.0 ? width()
                              : 2LL * width() * v.step;
    int64_t needH = ez >= 1.0 ? height()
                              : 2LL * height() * v.step;
    v.srcW = std::min<int64_t>(imgW_, needW + 2 * gridX);
    v.srcH = std::min<int64_t>(imgH_, needH + 2 * gridY);
    const int64_t maxX0 = std::max<int64_t>(0, imgW_ - v.srcW);
    const int64_t maxY0 = std::max<int64_t>(0, imgH_ - v.srcH);
    v.x0 = std::clamp<int64_t>(static_cast<int64_t>(centerX_ - v.srcW / 2.0), 0,
                               maxX0);
    v.y0 = std::clamp<int64_t>(static_cast<int64_t>(centerY_ - v.srcH / 2.0), 0,
                               maxY0);
    // Snap the origin: coarse grid in the interior (grid is a step
    // multiple, so decimation rasters stay display-exact); at the image
    // edges only step-align, or the snap would uncover the edge itself.
    v.x0 -= (v.x0 > 0 && v.x0 < maxX0) ? v.x0 % gridX : v.x0 % v.step;
    v.y0 -= (v.y0 > 0 && v.y0 < maxY0) ? v.y0 % gridY : v.y0 % v.step;
    const DecimatedGeometry crop(v.srcW, v.srcH, v.step);
    v.outW = static_cast<int>(crop.width);
    v.outH = static_cast<int>(crop.height);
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

void Viewport::setStatus(const QColor& dot, const QString& text,
                         int progress) {
    if (statusDot_ == dot && statusText_ == text && statusPct_ == progress)
        return;
    statusDot_ = dot;
    statusText_ = text;
    statusPct_ = progress;
    emit statusChanged(statusText_, statusPct_);
    update();
}

void Viewport::setStatusProgress(int progress) {
    if (statusPct_ == progress) return;
    statusPct_ = progress;
    emit statusChanged(statusText_, statusPct_);
    update();
}

QString Viewport::zoomLabel() const {
    const double ez = effectiveZoom() * 100.0;
    const QString pct = ez < 9.95
                            ? QString::number(ez, 'f', 1)
                            : QString::number(static_cast<int>(ez + 0.5));
    return zoom_ <= 0.0 ? QStringLiteral("Fit · %1%").arg(pct)
                        : QStringLiteral("%1%").arg(pct);
}

void Viewport::drawZoomPill(QPainter& p) {
    if (imgW_ <= 0) {
        zoomPill_ = QRectF();
        return;
    }
    QFont f = p.font();
    f.setPointSizeF(11.0);
    p.setFont(f);
    QFontMetrics fm(f);
    const QString label = zoomLabel();
    const double pw = fm.horizontalAdvance(label) + 30.0;
    const double ph = 22.0;
    zoomPill_ = QRectF(rect().right() - pw - 12.0, 10.0, pw, ph);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(18, 18, 18, 195));
    p.drawRoundedRect(zoomPill_, ph / 2.0, ph / 2.0);
    p.setPen(QColor(200, 200, 200));
    p.drawText(zoomPill_.adjusted(12, 0, -16, 0),
               Qt::AlignVCenter | Qt::AlignLeft, label);
    // the little disclosure chevron
    const QPointF c(zoomPill_.right() - 11.0, zoomPill_.center().y() - 1.0);
    p.setPen(QPen(QColor(140, 140, 140), 1.4));
    p.drawLine(c + QPointF(-3, 0), c + QPointF(0, 3));
    p.drawLine(c + QPointF(0, 3), c + QPointF(3, 0));
}

void Viewport::drawStatusPill(QPainter& p) {
    if (!statusPillVisible_ || statusText_.isEmpty()) return;
    QFont f = p.font();
    f.setPointSizeF(11.0);
    p.setFont(f);
    QFontMetrics fm(f);
    const bool prog = statusPct_ >= 0;
    const QString pctText =
        prog ? QStringLiteral("%1%").arg(statusPct_) : QString();
    const double barW = 44.0;
    const double tw = fm.horizontalAdvance(statusText_);
    const double extra =
        prog ? barW + 10.0 + fm.horizontalAdvance(pctText) + 6.0 : 0.0;
    const double ph = 22.0;
    const double pw = tw + 34.0 + extra;
    QRectF pill(rect().center().x() - pw / 2.0, rect().bottom() - ph - 10.0,
                pw, ph);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(18, 18, 18, 195));
    p.drawRoundedRect(pill, ph / 2.0, ph / 2.0);
    p.setBrush(statusDot_);
    p.drawEllipse(QPointF(pill.left() + 13.0, pill.center().y()), 4.0, 4.0);
    p.setPen(QColor(200, 200, 200));
    p.drawText(pill.adjusted(22, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft,
               statusText_);
    if (prog) {
        const double bx = pill.left() + 22.0 + tw + 10.0;
        QRectF bar(bx, pill.center().y() - 2.0, barW, 4.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(70, 70, 70));
        p.drawRoundedRect(bar, 2.0, 2.0);
        p.setBrush(statusDot_);
        p.drawRoundedRect(
            QRectF(bar.left(), bar.top(),
                   bar.width() * std::clamp(statusPct_, 0, 100) / 100.0,
                   bar.height()),
            2.0, 2.0);
        p.setPen(QColor(200, 200, 200));
        p.drawText(QRectF(bar.right() + 6.0, pill.top(),
                          pill.right() - bar.right() - 6.0, pill.height()),
                   Qt::AlignVCenter | Qt::AlignLeft, pctText);
    }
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
        drawZoomPill(p);
        drawStatusPill(p);
        return;
    }
    // Map the (possibly stale) preview into the current view so pan/zoom
    // feels immediate; the debounced re-render replaces it moments later.
    double ez = effectiveZoom();
    const View& v = previewView_;
    double sx = (v.x0 - (centerX_ - width() / (2.0 * ez))) * ez;
    double sy = (v.y0 - (centerY_ - height() / (2.0 * ez))) * ez;
    // A final coarse pixel may represent a partial source cell. Preserve the
    // regular sample pitch, then clip its painted extent at the real edge.
    QRectF target(sx, sy, static_cast<double>(v.srcW) * ez,
                  static_cast<double>(v.srcH) * ez);
    QRectF sampledTarget(sx, sy,
                         static_cast<double>(v.outW) * v.step * ez,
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
    p.save();
    p.setClipRect(target, Qt::IntersectClip);
    p.drawImage(sampledTarget, preview_);
    p.restore();

    paintAboveImage(p);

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
        p.setPen(accent()); // signal-flow accent
        p.drawText(box, Qt::AlignCenter, overlay_);
    }
    drawZoomPill(p);
    drawStatusPill(p);
}

QPointF Viewport::imageToWidget(double ix, double iy) const {
    const double ez = effectiveZoom();
    return {(ix - (centerX_ - width() / (2.0 * ez))) * ez,
            (iy - (centerY_ - height() / (2.0 * ez))) * ez};
}

QPointF Viewport::widgetToImage(double wx, double wy) const {
    const double ez = effectiveZoom();
    return {centerX_ - width() / (2.0 * ez) + wx / ez,
            centerY_ - height() / (2.0 * ez) + wy / ez};
}

void Viewport::resizeEvent(QResizeEvent*) { emit viewChanged(); }

void Viewport::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    if (zoomPill_.contains(e->position())) {
        emit zoomPillClicked();
        return;
    }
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
