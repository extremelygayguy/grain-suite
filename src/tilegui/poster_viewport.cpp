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

void PosterViewport::setPrintableBorderVisible(bool on) {
    if (showPrintable_ == on) return;
    showPrintable_ = on;
    update();
}

void PosterViewport::setGuideColor(const QColor& c) {
    if (guide_ == c) return;
    guide_ = c;
    update();
}

void PosterViewport::paintAboveImage(QPainter& p) {
    if (!hasLayout_ || (!showOverlay_ && !showPrintable_)) return;
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    auto rectFor = [this](const tile::Rect64& r) {
        const QPointF tl = imageToWidget(static_cast<double>(r.x),
                                         static_cast<double>(r.y));
        const QPointF br = imageToWidget(static_cast<double>(r.right()),
                                         static_cast<double>(r.bottom()));
        return QRectF(tl, br);
    };

    if (showOverlay_) {
        // Overlap shading: each sheet's right/bottom zones, so every
        // interior seam is shaded exactly once.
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
        // Sheet seam grid, in the guide color at reduced strength.
        p.setBrush(Qt::NoBrush);
        QColor seam = guide_;
        seam.setAlpha(130);
        p.setPen(QPen(seam, 1.0));
        for (const tile::SheetTile& t : lo_.sheets)
            p.drawRect(rectFor(t.plane));

        // Artwork extent, whisper-quiet.
        p.setPen(QPen(QColor(160, 160, 160, 90), 1.0, Qt::DashLine));
        p.drawRect(rectFor(lo_.artRect));
    }

    // Maximum printable area = the whole assembled plane, set by the
    // printer's absolute hardware margin. Drawn last, thick and solid, so
    // it reads as the hard boundary ink cannot cross.
    if (showPrintable_) {
        p.setBrush(Qt::NoBrush);
        QColor border = guide_;
        border.setAlpha(235);
        p.setPen(QPen(border, 2.0));
        p.drawRect(rectFor({0, 0, lo_.planeW, lo_.planeH}));
    }

    // Labels once sheets are small on screen.
    const QRectF firstSheet = rectFor(lo_.sheets.front().plane);
    if (showOverlay_ && firstSheet.width() < 420.0) {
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
            QColor label = guide_;
            label.setAlpha(230);
            p.setPen(label);
            p.drawText(r, Qt::AlignCenter,
                       QStringLiteral("%1\np%2")
                           .arg(QString::fromStdString(t.label))
                           .arg(t.pageIndex + 1));
        }
    }
    p.restore();
}

} // namespace grain
