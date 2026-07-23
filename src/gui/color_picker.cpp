#include "gui/color_picker.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <functional>

namespace grain {

namespace {

// Saturation (x) x Value (y) field for the current hue. Cursor is a ring;
// the SV gradient image is cached per-hue so drags only repaint the ring.
class SVField : public QWidget {
public:
    std::function<void(float, float)> onPick; // (saturation, value)
    SVField() {
        setFixedSize(220, 170);
        setCursor(Qt::CrossCursor);
    }
    void setHue(float h) {
        if (h == hue_ && !cache_.isNull()) return;
        hue_ = h;
        cache_ = QImage();
        update();
    }
    void setSV(float s, float v) {
        s_ = std::clamp(s, 0.0f, 1.0f);
        v_ = std::clamp(v, 0.0f, 1.0f);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const int w = width(), h = height();
        if (cache_.isNull()) {
            cache_ = QImage(w, h, QImage::Format_RGB32);
            for (int y = 0; y < h; ++y) {
                const float v = 1.0f - static_cast<float>(y) / (h - 1);
                auto* line = reinterpret_cast<QRgb*>(cache_.scanLine(y));
                for (int x = 0; x < w; ++x) {
                    const float s = static_cast<float>(x) / (w - 1);
                    line[x] = QColor::fromHsvF(hue_, s, v).rgb();
                }
            }
        }
        QPainter p(this);
        p.drawImage(0, 0, cache_);
        p.setRenderHint(QPainter::Antialiasing);
        const QPointF c(s_ * (w - 1), (1.0f - v_) * (h - 1));
        p.setPen(QPen(v_ > 0.5f ? Qt::black : Qt::white, 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(c, 5, 5);
    }
    void mousePressEvent(QMouseEvent* e) override { pick(e->position()); }
    void mouseMoveEvent(QMouseEvent* e) override { pick(e->position()); }

private:
    void pick(const QPointF& pos) {
        const float s = std::clamp<float>(pos.x() / (width() - 1), 0, 1);
        const float v = std::clamp<float>(1.0f - pos.y() / (height() - 1), 0, 1);
        s_ = s;
        v_ = v;
        update();
        if (onPick) onPick(s, v);
    }
    float hue_ = 0.0f, s_ = 1.0f, v_ = 1.0f;
    QImage cache_;
};

// Vertical hue bar 0..1 with a marker.
class HueBar : public QWidget {
public:
    std::function<void(float)> onPick;
    HueBar() {
        setFixedSize(20, 170);
        setCursor(Qt::PointingHandCursor);
    }
    void setHue(float h) {
        hue_ = std::clamp(h, 0.0f, 1.0f);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        QLinearGradient g(0, 0, 0, height());
        for (int i = 0; i <= 6; ++i)
            g.setColorAt(i / 6.0, QColor::fromHsvF(i / 6.0, 1.0, 1.0));
        p.fillRect(rect(), g);
        const double y = hue_ * (height() - 1);
        p.setPen(QPen(Qt::white, 2));
        p.drawLine(0, y, width(), y);
        p.setPen(QPen(Qt::black, 1));
        p.drawLine(0, y - 1, width(), y - 1);
    }
    void mousePressEvent(QMouseEvent* e) override { pick(e->position().y()); }
    void mouseMoveEvent(QMouseEvent* e) override { pick(e->position().y()); }

private:
    void pick(double y) {
        hue_ = std::clamp<double>(y / (height() - 1), 0, 1);
        update();
        if (onPick) onPick(hue_);
    }
    float hue_ = 0.0f;
};

} // namespace

QColor pickColor(const QColor& initial, QWidget* parent) {
    QDialog dlg(parent);
    dlg.setWindowTitle(QStringLiteral("Pick colour"));

    auto* sv = new SVField;
    auto* hue = new HueBar;
    auto* preview = new QLabel;
    preview->setFixedSize(52, 24);
    auto* rSpin = new QSpinBox;
    auto* gSpin = new QSpinBox;
    auto* bSpin = new QSpinBox;
    for (QSpinBox* s : {rSpin, gSpin, bSpin}) s->setRange(0, 255);
    auto* hexEdit = new QLineEdit;
    hexEdit->setMaxLength(7);
    hexEdit->setFixedWidth(76);

    // Authoritative HSV (hue survives across s==0 / v==0 where RGB loses it).
    float ch, cs, cv;
    QColor start = initial.isValid() ? initial : QColor(0, 0, 0);
    start.getHsvF(&ch, &cs, &cv);
    if (ch < 0.0f) ch = 0.0f; // achromatic: keep a defined hue

    bool guard = false;
    auto swatch = [preview](const QColor& c) {
        preview->setStyleSheet(
            QStringLiteral("background:%1; border:1px solid #4a4a4a; "
                           "border-radius:4px;")
                .arg(c.name()));
    };
    auto setHSV = [&](float h, float s, float v) {
        ch = std::clamp(h, 0.0f, 1.0f);
        cs = std::clamp(s, 0.0f, 1.0f);
        cv = std::clamp(v, 0.0f, 1.0f);
        const QColor c = QColor::fromHsvF(ch, cs, cv);
        guard = true;
        sv->setHue(ch);
        sv->setSV(cs, cv);
        hue->setHue(ch);
        rSpin->setValue(c.red());
        gSpin->setValue(c.green());
        bSpin->setValue(c.blue());
        hexEdit->setText(c.name());
        swatch(c);
        guard = false;
    };

    sv->onPick = [&](float s, float v) {
        if (!guard) setHSV(ch, s, v);
    };
    hue->onPick = [&](float h) {
        if (!guard) setHSV(h, cs, cv);
    };
    auto fromRgb = [&] {
        if (guard) return;
        QColor c(rSpin->value(), gSpin->value(), bSpin->value());
        float h, s, v;
        c.getHsvF(&h, &s, &v);
        if (h < 0.0f) h = ch; // preserve hue for greys
        setHSV(h, s, v);
    };
    QObject::connect(rSpin, &QSpinBox::valueChanged, &dlg, [&](int) { fromRgb(); });
    QObject::connect(gSpin, &QSpinBox::valueChanged, &dlg, [&](int) { fromRgb(); });
    QObject::connect(bSpin, &QSpinBox::valueChanged, &dlg, [&](int) { fromRgb(); });
    QObject::connect(hexEdit, &QLineEdit::editingFinished, &dlg, [&] {
        if (guard) return;
        QString t = hexEdit->text().trimmed();
        if (!t.startsWith('#')) t.prepend('#');
        QColor c(t);
        if (!c.isValid()) return;
        float h, s, v;
        c.getHsvF(&h, &s, &v);
        if (h < 0.0f) h = ch;
        setHSV(h, s, v);
    });

    // Layout.
    auto* top = new QHBoxLayout;
    top->addWidget(sv);
    top->addWidget(hue);
    auto* fields = new QGridLayout;
    fields->addWidget(new QLabel(QStringLiteral("R")), 0, 0);
    fields->addWidget(rSpin, 0, 1);
    fields->addWidget(new QLabel(QStringLiteral("G")), 1, 0);
    fields->addWidget(gSpin, 1, 1);
    fields->addWidget(new QLabel(QStringLiteral("B")), 2, 0);
    fields->addWidget(bSpin, 2, 1);
    fields->addWidget(new QLabel(QStringLiteral("Hex")), 3, 0);
    fields->addWidget(hexEdit, 3, 1);
    fields->addWidget(preview, 4, 0, 1, 2);
    top->addLayout(fields);

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok |
                                    QDialogButtonBox::Cancel);
    QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    auto* root = new QVBoxLayout(&dlg);
    root->addLayout(top);
    root->addWidget(bb);

    setHSV(ch, cs, cv);
    if (dlg.exec() != QDialog::Accepted) return QColor();
    return QColor::fromHsvF(ch, cs, cv);
}

} // namespace grain
