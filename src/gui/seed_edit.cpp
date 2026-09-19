#include "gui/seed_edit.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <memory>

#include "core/seed_util.h"

namespace grain {

namespace {

// Up/Down (Shift = x10) step the seed from the line edit.
class SeedKeys : public QObject {
public:
    SeedKeys(QObject* parent, std::function<void(int64_t)> step)
        : QObject(parent), step_(std::move(step)) {}

protected:
    bool eventFilter(QObject*, QEvent* ev) override {
        if (ev->type() != QEvent::KeyPress) return false;
        auto* k = static_cast<QKeyEvent*>(ev);
        if (k->key() != Qt::Key_Up && k->key() != Qt::Key_Down) return false;
        const int64_t mag = (k->modifiers() & Qt::ShiftModifier) ? 10 : 1;
        step_(k->key() == Qt::Key_Up ? mag : -mag);
        return true;
    }

private:
    std::function<void(int64_t)> step_;
};

} // namespace

QWidget* seedEditRow(uint64_t value,
                     const std::function<void(uint64_t)>& onCommit) {
    auto* host = new QWidget;
    auto* lay = new QHBoxLayout(host);
    lay->setContentsMargins(0, 0, 0, 0);
    auto* edit = new QLineEdit(QString::fromStdString(seedToText(value)));
    // Digits only, up to uint64's 20 digits; overflow is caught by the
    // strict parse below, not by this filter.
    edit->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[0-9]{0,20}")), edit));
    edit->setToolTip(QStringLiteral(
        "Seed: 0 to 18446744073709551615. Up/Down = ±1, Shift = ±10."));

    auto current = std::make_shared<uint64_t>(value);
    auto commit = [edit, current, onCommit](uint64_t v) {
        if (v != *current) {
            *current = v;
            onCommit(v);
        }
        edit->setText(QString::fromStdString(seedToText(*current)));
    };

    QObject::connect(edit, &QLineEdit::editingFinished, edit,
                     [edit, current, commit] {
        auto parsed = parseSeedText(edit->text().toStdString());
        if (parsed)
            commit(*parsed);
        else // keep the old seed rather than coerce bad text
            edit->setText(QString::fromStdString(seedToText(*current)));
    });
    edit->installEventFilter(new SeedKeys(edit, [current, commit](int64_t d) {
        commit(stepSeed(*current, d));
    }));

    auto* dice = new QPushButton(QStringLiteral("Randomize"));
    // Non-security RNG: this only picks an arbitrary new look.
    QObject::connect(dice, &QPushButton::clicked, edit,
                     [commit] { commit(QRandomGenerator::global()->generate64()); });

    lay->addWidget(edit, 1);
    lay->addWidget(dice);
    return host;
}

} // namespace grain
