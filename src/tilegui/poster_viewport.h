// Poster viewport: the shared studio viewport plus the sheet overlay —
// sheet boundaries in the design kit's amber, overlap zones shaded in
// selection blue, sheet labels with page order when zoomed out.
#pragma once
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

protected:
    void paintAboveImage(QPainter& p) override;

private:
    tile::PosterLayout lo_;
    bool hasLayout_ = false;
    bool showOverlay_ = true;
};

} // namespace grain
