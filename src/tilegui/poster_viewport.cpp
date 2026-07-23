#include "tilegui/poster_viewport.h"

#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>
#include <cmath>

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
    if (!hasLayout_) return;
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

    // Edge rulers last, so their bezels sit on top of everything. The margin
    // markers ride in the ruler gutters (see drawMargins, called from there).
    drawRulers(p);
    p.restore();
}

void PosterViewport::setMargins(double lpx, double rpx, double tpx,
                                double bpx) {
    mLpx_ = lpx;
    mRpx_ = rpx;
    mTpx_ = tpx;
    mBpx_ = bpx;
    update();
}

void PosterViewport::setUnit(int u) {
    if (unit_ == u) return;
    unit_ = u;
    update();
}

// Engraved edge rulers along the top and left — a view-camera / darkroom
// easel scale. Ticks are placed at physical intervals mapped through the
// current zoom, labelled in the display unit; white lettering on a
// machined dark bezel.
void PosterViewport::drawRulers(QPainter& p) {
    if (!hasLayout_) return;
    const int G = kGutter;
    const double ez = effectiveZoom();
    const double pxPerMm = ez * lo_.dpi / 25.4; // screen px per physical mm
    if (pxPerMm <= 0) return;

    // Pick a minor tick interval (mm) so minors are ~>=7px apart on screen;
    // every 5th minor is a labelled major.
    static const double kSteps[] = {1, 2, 5, 10, 20, 50, 100, 200, 500};
    double minorMM = kSteps[0];
    for (double s : kSteps) {
        minorMM = s;
        if (s * pxPerMm >= 7.0) break;
    }

    auto label = [this](double mm) -> QString {
        switch (unit_) {
        case 1: return QString::number(mm / 10.0, 'g', 4);      // cm
        case 2:
        case 4: return QString::number(mm / 25.4, 'g', 4);      // in
        case 3: return QString::number(mm / 304.8, 'g', 4);     // ft
        default: return QString::number(mm, 'g', 5);            // mm
        }
    };
    const char* suffix = unit_ == 1 ? "cm"
                         : (unit_ == 2 || unit_ == 4) ? "in"
                         : unit_ == 3 ? "ft"
                                      : "mm";

    p.setRenderHint(QPainter::Antialiasing, false);
    const QColor bezel(24, 25, 27), ink(226, 224, 217), faint(226, 224, 217, 90);
    // Bezels + inner hairlines.
    p.fillRect(0, 0, width(), G, bezel);
    p.fillRect(0, 0, G, height(), bezel);
    p.setPen(QColor(255, 255, 255, 28));
    p.drawLine(0, G, width(), G);
    p.drawLine(G, 0, G, height());
    QFont f = p.font();
    f.setPointSizeF(9.0);
    p.setFont(f);

    const double lastMM = tile::pxToMm(static_cast<double>(std::max(lo_.planeW,
                                                              lo_.planeH)),
                                 lo_.dpi);
    // Iterate only ticks that can land in the visible gutters. Off-screen
    // ticks were being computed (mmToPx + imageToWidget) and discarded on
    // every paint — thousands of them when zoomed into a large poster, on
    // every pan/hover/drag. idx stays anchored to mm=0 so majors (idx%5) sit
    // exactly where they did before.
    const double visLo = std::max(
        0.0, std::min(tile::pxToMm(widgetToImage(G, 0).x(), lo_.dpi),
                      tile::pxToMm(widgetToImage(0, G).y(), lo_.dpi)));
    const double visHi = std::min(
        lastMM, std::max(tile::pxToMm(widgetToImage(width(), 0).x(), lo_.dpi),
                         tile::pxToMm(widgetToImage(0, height()).y(), lo_.dpi)));
    const QFontMetrics fm(p.font());
    for (int idx = std::max(0, static_cast<int>(std::floor(visLo / minorMM)));;
         ++idx) {
        const double mm = idx * minorMM;
        if (mm > visHi + minorMM) break;
        const bool major = (idx % 5 == 0);
        const double plane = tile::mmToPx(mm, lo_.dpi);
        // Top ruler (x axis).
        if (plane <= lo_.planeW + 0.5) {
            const int x = static_cast<int>(imageToWidget(plane, 0).x() + 0.5);
            if (x >= G && x <= width()) {
                const int len = major ? 11 : 6;
                p.setPen(major ? ink : faint);
                p.drawLine(x, G - len, x, G - 1);
                if (major)
                    p.drawText(QRect(x + 2, 1, 46, G - len - 1),
                               Qt::AlignLeft | Qt::AlignTop, label(mm));
            }
        }
        // Left ruler (y axis). Labels read bottom-to-top, centred on the
        // tick and sitting just left of the tick marks so they stay wholly
        // inside the gutter.
        if (plane <= lo_.planeH + 0.5) {
            const int y = static_cast<int>(imageToWidget(0, plane).y() + 0.5);
            if (y >= G && y <= height()) {
                const int len = major ? 11 : 6;
                p.setPen(major ? ink : faint);
                p.drawLine(G - len, y, G - 1, y);
                if (major) {
                    const QString s = label(mm);
                    const int tw = fm.horizontalAdvance(s);
                    p.save();
                    p.translate(G - len - 3, y);
                    p.rotate(-90);
                    p.setPen(ink);
                    p.drawText(-tw / 2, 0, s); // centre the string on the tick
                    p.restore();
                }
            }
        }
    }
    // Corner: unit badge.
    p.fillRect(0, 0, G, G, bezel);
    p.setPen(guide_);
    p.drawText(QRect(0, 0, G, G), Qt::AlignCenter, QString::fromLatin1(suffix));

    // Easel margin markers ride on top of the ruler tracks.
    drawMargins(p);
}

// Anchor point (widget px) where an edge's marker tip touches the image: on
// the top ruler for left/right margins, on the left ruler for top/bottom.
QPointF PosterViewport::marginMarker(int edge) const {
    const double plane = marginLinePlane(edge);
    switch (edge) {
    case Left:
    case Right: return QPointF(imageToWidget(plane, 0).x(), kGutter);
    case Top:
    case Bottom: return QPointF(kGutter, imageToWidget(0, plane).y());
    }
    return QPointF();
}

// Margin controls in the darkroom-easel idiom: a draggable orange marker
// seated in the ruler gutter (top ruler = left/right, left ruler = top/
// bottom), with a thin orange guide line projecting into the image — the
// "indent" reference, faint at rest and bright while grabbed.
void PosterViewport::drawMargins(QPainter& p) {
    if (!showOverlay_) return;
    const int G = kGutter;
    const double hw = 5.0, len = 9.0; // marker half-breadth, point length
    for (int e = Left; e <= Bottom; ++e) {
        const bool vertical = (e == Left || e == Right);
        const bool active = (dragEdge_ == e || hoverEdge_ == e);
        const QPointF m = marginMarker(e);

        // Guide line across the image.
        QColor line = guide_;
        line.setAlpha(active ? 200 : 70);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(QPen(line, 1.0));
        if (vertical) {
            const int x = static_cast<int>(m.x() + 0.5);
            if (x >= G && x <= width()) p.drawLine(x, G, x, height());
        } else {
            const int y = static_cast<int>(m.y() + 0.5);
            if (y >= G && y <= height()) p.drawLine(G, y, width(), y);
        }

        // Marker pennant, tip on the margin line.
        QColor fill = guide_;
        if (!active) fill.setAlpha(230);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(active ? QPen(QColor(255, 255, 255, 230), 1.0) : Qt::NoPen);
        p.setBrush(fill);
        QPolygonF pin;
        if (vertical) {
            const double x = m.x();
            if (x < G - hw || x > width()) continue; // scrolled off the track
            const double top = G - len - 5;
            pin << QPointF(x - hw, top) << QPointF(x + hw, top)
                << QPointF(x + hw, G - len) << QPointF(x, G)
                << QPointF(x - hw, G - len);
        } else {
            const double y = m.y();
            if (y < G - hw || y > height()) continue;
            const double left = G - len - 5;
            pin << QPointF(left, y - hw) << QPointF(left, y + hw)
                << QPointF(G - len, y + hw) << QPointF(G, y)
                << QPointF(G - len, y - hw);
        }
        p.drawPolygon(pin);
    }
}

double PosterViewport::marginLinePlane(int edge) const {
    switch (edge) {
    case Left: return mLpx_;
    case Right: return static_cast<double>(lo_.planeW) - mRpx_;
    case Top: return mTpx_;
    case Bottom: return static_cast<double>(lo_.planeH) - mBpx_;
    }
    return 0;
}

int PosterViewport::edgeAt(const QPointF& w) const {
    // Only grabbable when the markers are actually drawn (drawMargins gates
    // on showOverlay_ too), so a hidden overlay can't leave invisible handles
    // hijacking the cursor and swallowing pans.
    if (!hasLayout_ || !showOverlay_) return None;
    const int G = kGutter;
    const double tol = 10.0;    // widget px, across the ruler track
    const double band = G + 6;  // grab from the gutter + a few px into the image
    // Grab is only from the ruler tracks now: the top ruler carries the
    // left/right markers, the left ruler the top/bottom markers.
    if (w.y() <= band) {
        if (std::abs(w.x() - marginMarker(Left).x()) <= tol) return Left;
        if (std::abs(w.x() - marginMarker(Right).x()) <= tol) return Right;
    }
    if (w.x() <= band) {
        if (std::abs(w.y() - marginMarker(Top).y()) <= tol) return Top;
        if (std::abs(w.y() - marginMarker(Bottom).y()) <= tol) return Bottom;
    }
    return None;
}

void PosterViewport::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton) {
        const int edge = edgeAt(e->position());
        if (edge != None) {
            dragEdge_ = edge;
            update();
            return; // consume — don't pan
        }
    }
    Viewport::mousePressEvent(e);
}

void PosterViewport::mouseMoveEvent(QMouseEvent* e) {
    if (dragEdge_ != None) {
        const QPointF img = widgetToImage(e->position().x(), e->position().y());
        double mm = 0;
        const int dpi = lo_.dpi;
        auto toMm = [dpi](double px) { return tile::pxToMm(px, dpi); };
        switch (dragEdge_) {
        case Left: mm = toMm(img.x()); break;
        case Right: mm = toMm(lo_.planeW - img.x()); break;
        case Top: mm = toMm(img.y()); break;
        case Bottom: mm = toMm(lo_.planeH - img.y()); break;
        }
        if (mm < 0) mm = 0;
        emit marginDragged(dragEdge_, mm);
        return;
    }
    // Hover feedback + resize cursor when near a handle.
    const int edge = edgeAt(e->position());
    if (edge != hoverEdge_) {
        hoverEdge_ = edge;
        update();
    }
    if (edge != None) {
        setCursor(edge == Left || edge == Right ? Qt::SizeHorCursor
                                                : Qt::SizeVerCursor);
        return; // don't pan while poised on a handle
    }
    setCursor(Qt::OpenHandCursor);
    Viewport::mouseMoveEvent(e);
}

void PosterViewport::mouseReleaseEvent(QMouseEvent* e) {
    if (dragEdge_ != None) {
        dragEdge_ = None;
        update();
        emit marginDragFinished();
        return;
    }
    Viewport::mouseReleaseEvent(e);
}

} // namespace grain
