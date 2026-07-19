// Photoshop-style Blend If slider: a tonal gradient strip with two handle
// pairs — black side (blackLo/blackHi) and white side (whiteLo/whiteHi).
// The gap inside a pair is the linear feather zone. Drag handles; values
// are 0..1 with blackLo <= blackHi <= whiteLo <= whiteHi enforced.
#pragma once
#include <QWidget>
#include <array>

namespace grain {

class BlendIfBar : public QWidget {
    Q_OBJECT
public:
    explicit BlendIfBar(QWidget* parent = nullptr);
    void setValues(const std::array<float, 4>& v);
    std::array<float, 4> values() const { return v_; }

signals:
    void valuesChanged();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;

private:
    QRectF stripRect() const;
    int handleAt(const QPointF& p) const;

    std::array<float, 4> v_ = {0.0f, 0.0f, 1.0f, 1.0f};
    int drag_ = -1;
};

} // namespace grain
