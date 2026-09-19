// Histogram-backed levels editor: RGB/Red/Green/Blue channel tabs,
// draggable input black/mid/white handles below the histogram, output
// black/white handles above it (with mapping lines), plus numeric boxes.
#pragma once
#include <QWidget>
#include <array>
#include <vector>

#include "core/gesture_commit.h"
#include "core/levels_edit.h"

class QTabBar;
class QSpinBox;
class QDoubleSpinBox;

namespace grain {

class LevelsWidget : public QWidget {
    Q_OBJECT
public:
    using Values = LevelsValues;

    explicit LevelsWidget(QWidget* parent = nullptr);

    // hist[0]=luma, 1..3 = R,G,B; arbitrary bin count, values 0..1.
    void setHistograms(const std::array<std::vector<float>, 4>& hist);
    // channel: 0 = RGB master, 1..3 = R,G,B
    void setValues(int channel, const Values& v);
    Values values(int channel) const { return vals_[channel]; }
    void resetAll();
    // Single-channel mode (Tile Studio's gray pipeline): collapses the
    // channel tabs to one "Gray" tab; only channel 0 is meaningful.
    void setMonochrome();

signals:
    // Live: every pointer move during a drag (and each spin edit).
    void valuesChanged();
    // Once when an edit is complete and changed a value: drag release, or a
    // spin edit that changed something. Nothing on a no-op (e.g. at a bound).
    void valuesCommitted();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;

private:
    enum class Handle { None, InBlack, Mid, InWhite, OutBlack, OutWhite };
    QRect histRect() const;
    Handle hitTest(const QPointF& p) const;
    void syncSpins();
    // Keyed spin edit: updates only `field` of the authoritative values.
    void spinEdited(LevelsField field, double proposed);

    QTabBar* tabs_;
    QSpinBox* outB_;
    QSpinBox* outW_;
    QSpinBox* inB_;
    QDoubleSpinBox* mid_;
    QSpinBox* inW_;
    std::array<std::vector<float>, 4> hist_;
    Values vals_[4];
    int channel_ = 0;
    Handle drag_ = Handle::None;
    GestureCommit<Values> gesture_;
    bool syncing_ = false;
};

} // namespace grain
