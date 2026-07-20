#include "tilegui/poster_viewport.h"

#include <QPainter>

namespace grain {

void PosterViewport::setLayout(const tile::PosterLayout& lo) {
    lo_ = lo;
    hasLayout_ = true;
    update();
}

void PosterViewport::clearLayout() {
    hasLayout_ = false;
    update();
}

void PosterViewport::setOverlayVisible(bool on) {
    if (showOverlay_ == on) return;
    showOverlay_ = on;
    update();
}

void PosterViewport::paintAboveImage(QPainter& p) {
    if (!hasLayout_ || !showOverlay_) return;
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    auto rectFor = [this](const tile::Rect64& r) {
        const QPointF tl = imageToWidget(static_cast<double>(r.x),
                                         static_cast<double>(r.y));
        const QPointF br = imageToWidget(static_cast<double>(r.right()),
                                         static_cast<double>(r.bottom()));
        return QRectF(tl, br);
    };

    // Overlap shading: each sheet's right/bottom zones, so every interior
    // seam is shaded exactly once.
    const QColor shade(58, 95, 138, 60);
    for (const tile::SheetTile& t : lo_.sheets) {
        if (t.ovRight > 0)
            p.fillRect(rectFor({t.plane.right() - t.ovRight, t.plane.y,
                                t.ovRight, t.plane.h}),
                       shade);
        if (t.ovBottom > 0)
            p.fillRect(rectFor({t.plane.x, t.plane.bottom() - t.ovBottom,
                                t.plane.w, t.ovBottom}),
                       shade);
    }

    // Sheet boundaries.
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(0xe8, 0xa3, 0x3d, 200), 1.0));
    for (const tile::SheetTile& t : lo_.sheets) p.drawRect(rectFor(t.plane));

    // Artwork extent, whisper-quiet.
    p.setPen(QPen(QColor(160, 160, 160, 90), 1.0, Qt::DashLine));
    p.drawRect(rectFor(lo_.artRect));

    // Labels once sheets are small on screen.
    const QRectF firstSheet = rectFor(lo_.sheets.front().plane);
    if (firstSheet.width() < 420.0) {
        QFont f = p.font();
        f.setPointSizeF(11.0);
        f.setBold(true);
        p.setFont(f);
        for (const tile::SheetTile& t : lo_.sheets) {
            const QRectF r = rectFor(t.plane);
            p.setPen(QColor(0, 0, 0, 140));
            p.drawText(r.translated(1, 1), Qt::AlignCenter,
                       QStringLiteral("%1\np%2")
                           .arg(QString::fromStdString(t.label))
                           .arg(t.pageIndex + 1));
            p.setPen(QColor(0xe8, 0xa3, 0x3d, 220));
            p.drawText(r, Qt::AlignCenter,
                       QStringLiteral("%1\np%2")
                           .arg(QString::fromStdString(t.label))
                           .arg(t.pageIndex + 1));
        }
    }
    p.restore();
}

} // namespace grain
