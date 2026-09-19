// Histogram-backed tone curve editor: RGB/Luma/Red/Green/Blue tabs,
// draggable control points over the image histogram, smooth monotone
// (PCHIP) interpolation matching the engine exactly. Click the curve to add
// a point, drag to move, double-click a point to remove it.
#pragma once
#include <QPointF>
#include <QWidget>
#include <array>
#include <vector>

#include "core/gesture_commit.h"

class QTabBar;

namespace grain {

class CurveWidget : public QWidget {
    Q_OBJECT
public:
    explicit CurveWidget(QWidget* parent = nullptr);

    // hist[0]=luma, 1..3 = R,G,B; values 0..1.
    void setHistograms(const std::array<std::vector<float>, 4>& hist);
    // channel: 0 RGB, 1 Luma, 2 R, 3 G, 4 B
    void setPoints(int channel, const std::vector<QPointF>& pts);
    std::vector<QPointF> points(int channel) const { return pts_[channel]; }
    static bool isIdentity(const std::vector<QPointF>& pts);
    void resetAll();
    // Single-channel mode (Tile Studio's gray pipeline): collapses the
    // channel tabs to one "Gray" tab; only channel 0 is meaningful.
    void setMonochrome();

signals:
    // Live: every pointer move during a drag (and each insert/delete).
    void pointsChanged();
    // Once when an edit is complete and changed the curve: drag release
    // (including the click that inserted the knot), or a knot delete. Nothing
    // if the gesture ended where it began.
    void pointsCommitted();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;

private:
    QRect curveRect() const;
    int hitPoint(const QPointF& widgetPos) const;
    QPointF toCurve(const QPointF& widgetPos) const;
    QPointF toWidget(const QPointF& curvePos) const;

    QTabBar* tabs_;
    std::array<std::vector<float>, 4> hist_;
    std::vector<QPointF> pts_[5];
    int channel_ = 0;
    int dragIdx_ = -1;
    GestureCommit<std::vector<QPointF>> gesture_;
};

} // namespace grain
