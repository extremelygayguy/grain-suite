// Poster viewport: the shared studio viewport plus the sheet overlay.
// Two independent guides:
//   * printable-area border — the maximum printable region (paper minus
//     the printer's absolute hardware margin); drawn in a configurable
//     accent color (default the UI orange).
//   * sheet overlay — seam grid, overlap shading, and page labels.
// The artwork sits inside the printable border, inset by the user
// margins, so the gap between the orange border and the dashed art rect
// is exactly the margin.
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

protected:
    void paintAboveImage(QPainter& p) override;

private:
    tile::PosterLayout lo_;
    bool hasLayout_ = false;
    bool showOverlay_ = true;
    bool showPrintable_ = true;
    QColor guide_{0xe8, 0xa3, 0x3d}; // design-kit amber
};

} // namespace grain
