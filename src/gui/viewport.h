// Image viewport: zoom (fit/50/100/200% or wheel), click-drag pan, and
// display of the asynchronously rendered grain preview.
#pragma once
#include <QImage>
#include <QWidget>
#include <cstdint>

class QPainter;

namespace grain {

class Viewport : public QWidget {
    Q_OBJECT
public:
    explicit Viewport(QWidget* parent = nullptr);

    // Snapshot of what the preview renderer should produce: a srcW x srcH
    // full-resolution rect at (x0, y0), decimated by `step`, yielding an
    // outW x outH image shown at `zoom`.
    struct View {
        int64_t x0 = 0, y0 = 0;
        int64_t srcW = 0, srcH = 0;
        int step = 1;
        int outW = 0, outH = 0;
        double zoom = 1.0;
        bool valid() const { return outW > 0 && outH > 0; }
        // Same pixels would be rendered (zoom is derived; excluded).
        bool operator==(const View& o) const {
            return x0 == o.x0 && y0 == o.y0 && srcW == o.srcW &&
                   srcH == o.srcH && step == o.step && outW == o.outW &&
                   outH == o.outH;
        }
    };

    void setImageSize(int64_t w, int64_t h); // resets to fit
    void setZoom(double z); // <= 0 means fit-to-window
    void fitAndCenter();    // zoom to fit and re-center the image
    double effectiveZoom() const;
    View currentView() const;
    void setPreview(const QImage& img, const View& v);
    bool hasPreview() const { return !preview_.isNull(); }
    const View& previewView() const { return previewView_; }
    // Centered status overlay (e.g. "Refining preview…"); empty hides it.
    void setOverlay(const QString& text);
    // Achromatic surround behind the image (grey-card steps) + drop shadow.
    void setSurround(const QColor& c);
    void setImageShadow(bool on);
    // Render-status pill, centered at the viewport's bottom edge; a
    // progress percentage (0..100, -1 = none) joins it for long renders.
    void setStatus(const QColor& dot, const QString& text, int progress = -1);
    void setStatusProgress(int progress);
    void setStatusPillVisible(bool visible) { statusPillVisible_ = visible; update(); }

signals:
    void viewChanged();
    void statusChanged(const QString& text, int progress);
    // The zoom pill (top right) was clicked: host shows the zoom menu.
    void zoomPillClicked();

protected:
    // Subclass hook, called after the image is drawn and before the text
    // overlay and status pill. Painter is in widget coordinates; map image
    // (plane) coordinates with imageToWidget().
    virtual void paintAboveImage(QPainter&) {}
    QPointF imageToWidget(double ix, double iy) const;
    QPointF widgetToImage(double wx, double wy) const; // inverse of above

    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    void drawStatusPill(QPainter& p);
    bool statusPillVisible_ = true;
    int64_t imgW_ = 0, imgH_ = 0;
    double zoom_ = 0.0; // 0 = fit
    double centerX_ = 0.0, centerY_ = 0.0; // image coords at widget center
    QImage preview_;
    View previewView_;
    QString overlay_;
    QColor surround_{46, 46, 46}; // 18% grey card
    bool shadow_ = true;
    QColor statusDot_{224, 82, 82};
    QString statusText_;
    int statusPct_ = -1;
    QRectF zoomPill_; // last painted zoom-pill rect, for hit testing
    QString zoomLabel() const;
    void drawZoomPill(QPainter& p);
    bool dragging_ = false;
    QPointF dragStart_;
    double dragCX_ = 0.0, dragCY_ = 0.0;
};

} // namespace grain
