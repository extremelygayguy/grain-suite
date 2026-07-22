// Poster viewport: the shared studio viewport plus the sheet overlay and
// draggable margin handles.
//   * printable-area border — the maximum printable region (paper minus
//     the printer's absolute hardware margin); drawn in a configurable
//     accent color (default the UI orange).
//   * sheet overlay — seam grid, overlap shading, and page labels.
//   * margin handles — drag the four margin lines directly on the image;
//     each drag emits marginDragged(edge, mm) so the panel and fields
//     update live.
#pragma once
#include <QColor>

#include "gui/viewport.h"
#include "tile/layout.h"

namespace grain {

class PosterViewport : public Viewport {
    Q_OBJECT
public:
    using Viewport::Viewport;

    void setLayout(const tile::PosterLayout& lo);
    void clearLayout();
    void setOverlayVisible(bool on);
    bool overlayVisible() const { return showOverlay_; }
    void setPrintableBorderVisible(bool on);
    bool printableBorderVisible() const { return showPrintable_; }
    void setGuideColor(const QColor& c);
    QColor guideColor() const { return guide_; }
    // Margin extents in plane pixels (left, right, top, bottom) so the
    // handles sit exactly on the margin lines.
    void setMargins(double lpx, double rpx, double tpx, double bpx);
    // Display unit for the edge rulers (matches the Unit enum in the
    // window: 0 mm, 1 cm, 2 in, 3 ft, 4 fractional in).
    void setUnit(int u);

signals:
    // A margin edge was dragged. edge: 0=left,1=right,2=top,3=bottom;
    // value is the new margin in millimetres.
    void marginDragged(int edge, double mm);
    // Drag finished (host can commit an undo step / exact re-render).
    void marginDragFinished();

protected:
    void paintAboveImage(QPainter& p) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;

private:
    enum Edge { None = -1, Left = 0, Right = 1, Top = 2, Bottom = 3 };
    int edgeAt(const QPointF& widgetPos) const; // nearest handle or None
    double marginLinePlane(int edge) const;     // plane coord of the line
    void drawRulers(QPainter& p);               // top + left edge scales
    void drawMargins(QPainter& p);              // easel margin markers in the rulers
    QPointF marginMarker(int edge) const;        // marker anchor in widget px
    int unit_ = 0;
    static constexpr int kGutter = 28;          // ruler gutter, widget px

    tile::PosterLayout lo_;
    bool hasLayout_ = false;
    bool showOverlay_ = true;
    bool showPrintable_ = true;
    QColor guide_{0xf5, 0x81, 0x1f}; // design-kit amber
    double mLpx_ = 0, mRpx_ = 0, mTpx_ = 0, mBpx_ = 0;
    int dragEdge_ = None;
    int hoverEdge_ = None;
};

} // namespace grain
