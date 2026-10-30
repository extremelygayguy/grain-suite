#include "tilegui/print_settings_form.h"

#include <QComboBox>
#include <QFile>
#include <QFormLayout>
#include <QIODevice>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>

#include <algorithm>
#include <map>

namespace grain {
namespace {

// ------------------------------------------------- quality -> resolution
//
// The PPD entry for a quality keyword is a PostScript fragment that sets the
// device state, e.g.
//   *cupsPrintQuality High: "<</cupsInteger1 5 /HWResolution[1200 1200]>>…"
// so the resolution is discoverable by reading the file CUPS already keeps
// per queue. We only accept a line that BOTH starts a real *cupsPrintQuality
// invocation at column 0 and sets HWResolution: *APPrinterPreset bodies also
// contain "*cupsPrintQuality Draft" lines, but tab-indented and without a
// value, and reporting a resolution from one of those would be a lie.
struct QualityRes {
    int x = 0, y = 0;
};
using QualityMap = std::map<QString, QualityRes>;

QualityMap parsePpdQualityRes(const QString& ppdPath) {
    QualityMap out;
    QFile f(ppdPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;
    const QString key = QStringLiteral("*cupsPrintQuality ");
    const QRegularExpression ws(QStringLiteral("\\s+"));
    while (!f.atEnd()) {
        // Latin-1, not UTF-8: PPD is an 8-bit format and a stray high byte
        // elsewhere in the file must not abort the scan. Only ASCII keywords
        // and integers are read out of it. Leading whitespace is deliberately
        // NOT stripped — it is what distinguishes a real invocation from a
        // printer-preset body line.
        const QString line = QString::fromLatin1(f.readLine());
        if (!line.startsWith(key)) continue;
        const int colon = line.indexOf(QLatin1Char(':'), key.size());
        if (colon < 0) continue;
        const QString kw = line.mid(key.size(), colon - key.size()).trimmed();
        if (kw.isEmpty()) continue;
        const int hw = line.indexOf(QStringLiteral("HWResolution"), colon);
        if (hw < 0) continue;
        const int lb = line.indexOf(QLatin1Char('['), hw);
        const int rb = lb < 0 ? -1 : line.indexOf(QLatin1Char(']'), lb);
        if (rb < 0) continue;
        const QStringList nums =
            line.mid(lb + 1, rb - lb - 1).split(ws, Qt::SkipEmptyParts);
        if (nums.isEmpty()) continue;
        bool ok = false;
        QualityRes r;
        r.x = nums.at(0).toInt(&ok);
        if (!ok || r.x <= 0) continue;
        r.y = r.x;
        if (nums.size() > 1) {
            bool ok2 = false;
            const int y = nums.at(1).toInt(&ok2);
            if (ok2 && y > 0) r.y = y;
        }
        out[kw] = r;
    }
    return out;
}

// Cached per queue: the OUTPUT panel is rebuilt on every unit change, preset
// load, undo and tab switch, and re-reading a PPD each time would be pure
// waste. std::map (not QHash) because we hand out references into it and its
// references stay valid across later inserts. Widget code, so GUI thread
// only — the cache needs no lock and must not grow one.
const QualityMap& qualityResFor(const QString& queue) {
    static std::map<QString, QualityMap> cache;
    const auto hit = cache.find(queue);
    if (hit != cache.end()) return hit->second;
    QualityMap m;
    if (!queue.isEmpty()) {
        // /etc is the documented location; macOS resolves it to /private/etc,
        // but try both spellings so this works if /etc is not linked.
        const QString dirs[] = {QStringLiteral("/etc/cups/ppd/"),
                                QStringLiteral("/private/etc/cups/ppd/")};
        for (const QString& d : dirs) {
            m = parsePpdQualityRes(d + queue + QStringLiteral(".ppd"));
            if (!m.empty()) break;
        }
    }
    return cache.emplace(queue, std::move(m)).first->second;
}

// "High" -> "High (1200 dpi)". The keyword stays the leading token so the
// list still reads as the printer's own vocabulary, and it stays in the
// item's data so what we submit is never the decorated string.
QString qualityLabel(const QString& kw, const QualityMap& m) {
    const auto it = m.find(kw);
    if (it == m.end() || it->second.x <= 0) return kw;
    const QualityRes& r = it->second;
    return r.x == r.y ? QStringLiteral("%1 (%2 dpi)").arg(kw).arg(r.x)
                      : QStringLiteral("%1 (%2x%3 dpi)")
                            .arg(kw)
                            .arg(r.x)
                            .arg(r.y);
}

// Every live form, so an edit in one is immediately true in the others.
// Two forms are peers when they view the same model (same store), which is
// exactly the OUTPUT panel + the wizard's two pages. A plain vector is
// right: there are never more than a handful, and the traversal happens
// only on a user edit.
std::vector<PrintSettingsForm*>& liveForms() {
    static std::vector<PrintSettingsForm*> v;
    return v;
}

} // namespace

// ---------------------------------------------------------------- lifetime

PrintSettingsForm::PrintSettingsForm(Model m, Mode mode,
                                     const std::vector<PrinterInfo>& printers,
                                     std::function<void()> reloadCaps,
                                     std::function<void()> persist,
                                     QWidget* parent)
    : QWidget(parent),
      m_(m),
      mode_(mode),
      reloadCaps_(std::move(reloadCaps)),
      persist_(std::move(persist)) {
    liveForms().push_back(this);

    auto* form = new QFormLayout(this);
    // Zero margins: this widget is always embedded (a row of the OUTPUT
    // panel's form, or a group box in the wizard) and must not add a second
    // ring of padding inside its host.
    form->setContentsMargins(0, 0, 0, 0);

    printerBox_ = new QComboBox;
    for (const PrinterInfo& p : printers)
        printerBox_->addItem(
            QString::fromStdString(
                p.name + (p.state.empty() ? "" : "  (" + p.state + ")")),
            QString::fromStdString(p.name));
    if (printers.empty()) {
        printerBox_->addItem(QStringLiteral("No CUPS queues found"));
        printerBox_->setEnabled(false);
    } else {
        int idx = printerBox_->findData(*m_.queue);
        if (idx < 0) {
            // The saved queue is gone (renamed, removed, other machine).
            // Adopt the first one so the panel and the submission agree;
            // deliberately NOT persisted here, matching the pre-extraction
            // behaviour — it becomes permanent only when the user edits
            // something.
            idx = 0;
            *m_.queue = printerBox_->itemData(0).toString();
        }
        printerBox_->setCurrentIndex(idx);
    }
    form->addRow(QStringLiteral("Printer"), printerBox_);

    qualityBox_ = new QComboBox;
    mediaBox_ = new QComboBox;
    sourceBox_ = new QComboBox;
    form->addRow(QStringLiteral("Quality"), qualityBox_);
    form->addRow(QStringLiteral("Media type"), mediaBox_);
    form->addRow(QStringLiteral("Source"), sourceBox_);

    // Query the queue's option set once (first build / after it was cleared);
    // a printer change below re-queries. Repopulate the three combos.
    if (m_.caps->options.empty() && !m_.queue->isEmpty() && reloadCaps_)
        reloadCaps_();

    connect(printerBox_, &QComboBox::activated, this, [this](int) {
        *m_.queue = printerBox_->currentData().toString();
        if (reloadCaps_) reloadCaps_();
        refreshChoices();
        if (persist_) persist_();
        notifyPeers();
        emit changed();
    });
    connect(qualityBox_, &QComboBox::activated, this, [this] {
        // The item text may carry the resolution annotation; the keyword we
        // submit lives in the item data and never does.
        const QVariant kw = qualityBox_->currentData();
        *m_.quality = kw.isValid() ? kw.toString() : qualityBox_->currentText();
        updateQualityNote();
        if (persist_) persist_();
        notifyPeers();
        emit changed();
    });
    connect(mediaBox_, &QComboBox::activated, this, [this] {
        *m_.media = mediaBox_->currentText();
        if (persist_) persist_();
        notifyPeers();
        emit changed();
    });
    connect(sourceBox_, &QComboBox::activated, this, [this] {
        *m_.source = sourceBox_->currentText();
        if (persist_) persist_();
        notifyPeers();
        emit changed();
    });

    // Copies and Sheets exist only for the poster path: a calibration sheet
    // is exactly one page, and the wizard must not be able to queue two.
    if (mode_ == Mode::Poster) {
        copiesSpin_ = new QSpinBox;
        copiesSpin_->setRange(1, 999);
        copiesSpin_->setValue(*m_.copies);
        connect(copiesSpin_, &QSpinBox::valueChanged, this, [this](int v) {
            *m_.copies = v;
            if (persist_) persist_();
            notifyPeers();
            emit changed();
        });
        form->addRow(QStringLiteral("Copies"), copiesSpin_);

        sheetsEdit_ = new QLineEdit;
        sheetsEdit_->setPlaceholderText(
            QStringLiteral("all sheets (e.g. 1-3,5)"));
        sheetsEdit_->setText(*m_.sheets);
        // Session-only, exactly as before: a page range belongs to the image
        // in front of you, not to the printer. No changed() either — it fires
        // per keystroke and cannot affect a calibration binding.
        connect(sheetsEdit_, &QLineEdit::textChanged, this,
                [this](const QString& t) { *m_.sheets = t; });
        form->addRow(QStringLiteral("Sheets"), sheetsEdit_);
    }

    refreshChoices();
}

PrintSettingsForm::~PrintSettingsForm() {
    // Deregister FIRST: a peer must never be handed a form that is already
    // half destroyed.
    std::vector<PrintSettingsForm*>& v = liveForms();
    v.erase(std::remove(v.begin(), v.end(), this), v.end());
}

// ----------------------------------------------------------------- refresh

void PrintSettingsForm::refreshChoices() {
    struct Row {
        QComboBox* box;
        const char* key;
        QString* val;
        bool annotate;
    } rows[] = {
        {qualityBox_, "cupsPrintQuality", m_.quality, true},
        {mediaBox_, "MediaType", m_.media, false},
        {sourceBox_, "InputSlot", m_.source, false},
    };
    const QualityMap& qres = qualityResFor(*m_.queue);
    for (const Row& r : rows) {
        if (!r.box) continue;
        QSignalBlocker block(r.box);
        r.box->clear();
        const PrintOption* o = m_.caps->find(r.key);
        if (o && !o->choices.empty()) {
            for (const std::string& c : o->choices) {
                const QString kw = QString::fromStdString(c);
                r.box->addItem(r.annotate ? qualityLabel(kw, qres) : kw, kw);
            }
            if (r.val->isEmpty()) *r.val = QString::fromStdString(o->dflt);
            // findData, not setCurrentText: the visible text may be
            // annotated. A value this queue does not advertise leaves the
            // box on its first item and the member untouched — same as
            // before; reloadCaps() is what clamps that case.
            const int idx = r.box->findData(*r.val);
            if (idx >= 0) r.box->setCurrentIndex(idx);
            r.box->setEnabled(!busy_ && o->choices.size() > 1);
        } else {
            r.box->addItem(QStringLiteral("—"));
            r.box->setEnabled(false);
        }
    }
    syncFromModel();
    updateQualityNote();
}

void PrintSettingsForm::syncFromModel() {
    // The printer list itself is fixed at construction (one lpstat per
    // session); only the selection can have moved under us — e.g. a peer
    // form changed the queue.
    if (printerBox_ && printerBox_->isEnabled()) {
        const int idx = printerBox_->findData(*m_.queue);
        if (idx >= 0 && idx != printerBox_->currentIndex()) {
            QSignalBlocker block(printerBox_);
            printerBox_->setCurrentIndex(idx);
        }
    }
    if (copiesSpin_ && copiesSpin_->value() != *m_.copies) {
        QSignalBlocker block(copiesSpin_);
        copiesSpin_->setValue(*m_.copies);
    }
    if (sheetsEdit_ && sheetsEdit_->text() != *m_.sheets) {
        QSignalBlocker block(sheetsEdit_);
        sheetsEdit_->setText(*m_.sheets);
    }
}

// The item text already says "High (1200 dpi)" — the mapping itself is on
// screen and unmissable. What a label cannot carry in a 150 px control
// column is WHY it matters, so the consequence goes in the combo's tooltip:
// the whole list of mappings this queue really has, plus the failure it
// prevents. (A word-wrapped note row was tried and rejected: a wrapped
// QLabel reports its height for the width the layout predicts, a
// stylesheet-padded group box hands it slightly less, and the last line is
// silently clipped — verified on the app's own note pattern.)
void PrintSettingsForm::updateQualityNote() {
    if (!qualityBox_) return;
    const QualityMap& qres = qualityResFor(*m_.queue);
    if (qres.empty()) {
        // No mapping in the PPD: say nothing rather than imply one.
        qualityBox_->setToolTip(QString());
        return;
    }
    // List in the queue's own advertised order, so the tooltip reads like
    // the combo above it.
    QStringList pairs;
    for (int i = 0; i < qualityBox_->count(); ++i) {
        const QString kw = qualityBox_->itemData(i).toString();
        const auto it = qres.find(kw);
        if (it != qres.end())
            pairs << QStringLiteral("%1 %2").arg(kw).arg(it->second.x);
    }
    if (pairs.isEmpty()) {
        qualityBox_->setToolTip(QString());
        return;
    }
    qualityBox_->setToolTip(
        QStringLiteral(
            "Quality sets the printer resolution: %1 dpi. Use the same resolution for the layout and printer.")
            .arg(pairs.join(QStringLiteral(" · "))));
}

int PrintSettingsForm::selectedDpi() const {
    const QualityMap& qres = qualityResFor(*m_.queue);
    const auto it = qres.find(*m_.quality);
    return it == qres.end() ? 0 : it->second.x;
}

bool PrintSettingsForm::selectDpi(int dpi) {
    const QualityMap& qres = qualityResFor(*m_.queue);
    for (int i = 0; i < qualityBox_->count(); ++i) {
        const QString kw = qualityBox_->itemData(i).toString();
        const auto it = qres.find(kw);
        if (it == qres.end() || it->second.x != dpi || it->second.y != dpi)
            continue;
        if (*m_.quality == kw) return true;
        *m_.quality = kw;
        refreshChoices();
        if (persist_) persist_();
        notifyPeers();
        emit changed();
        return true;
    }
    return false;
}

void PrintSettingsForm::setBusy(bool busy) {
    busy_ = busy;
    if (printerBox_ && printerBox_->count() > 0 &&
        printerBox_->itemData(0).isValid())
        printerBox_->setEnabled(!busy);
    if (copiesSpin_) copiesSpin_->setEnabled(!busy);
    if (sheetsEdit_) sheetsEdit_->setEnabled(!busy);
    // The three capability combos own their own enabled state (a queue that
    // offers one choice keeps its combo disabled), so go through the same
    // code path rather than second-guessing it here.
    refreshChoices();
}

void PrintSettingsForm::notifyPeers() {
    // Same model pointer = same settings store = must show the same values.
    // refreshChoices() emits nothing, so this cannot recurse.
    for (PrintSettingsForm* f : liveForms())
        if (f != this && f->m_.queue == m_.queue) f->refreshChoices();
}

} // namespace grain
