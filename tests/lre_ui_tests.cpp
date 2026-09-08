#include <QApplication>
#include <QAction>
#include <QFile>
#include <QDialog>
#include <QLabel>
#include <QStatusBar>
#include <QTimer>
#include <QTableWidget>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QScrollArea>
#include <QSettings>
#include <QSplitter>
#include <QTemporaryDir>
#include <iostream>
#include <map>

#include "gui/panel_stack.h"
#include "gui/style_kit.h"
#include "tilegui/tile_window.h"

// Exercise the actual forms, font metrics and splitter together. Engine
// tests cannot catch controls extending beyond a scroll area's viewport.
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir settings;
    if (!settings.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QApplication::setOrganizationName("GrainUiTests");
    QApplication::setApplicationName("LreSidebar");
    grain::applyStudioTheme(app);
    grain::TileWindow win;
    win.show();
    const auto settle = [] {
        for (int i = 0; i < 12; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QApplication::processEvents();
        }
    };
    settle();
    auto* split = qobject_cast<QSplitter*>(win.centralWidget());
    auto* scroll = split ? qobject_cast<QScrollArea*>(split->widget(0)) : nullptr;
    if (!scroll) return 1;
    int failures = 0;
    const auto check = [&](int unit, int width) {
        settle();
        if (scroll->widget()->width() > scroll->viewport()->width()) {
            std::cerr << "Clipped sidebar: unit " << unit << ", window " << width
                      << ", content " << scroll->widget()->width()
                      << ", viewport " << scroll->viewport()->width() << '\n';
            ++failures;
        }
        for (QWidget* field : scroll->widget()->findChildren<QWidget*>()) {
            if (!field->isVisibleTo(scroll->widget()) || field->isWindow()) continue;
            const int left = field->mapTo(scroll->widget(), QPoint()).x();
            if (left < 0 || left + field->width() > scroll->viewport()->width()) {
                std::cerr << "Clipped " << field->metaObject()->className()
                          << " in unit " << unit << '\n';
                ++failures;
            }
        }
    };
    for (int unit = 0; unit < 5; ++unit) {
        for (QComboBox* combo : scroll->widget()->findChildren<QComboBox*>()) {
            if (combo->findText("Millimetres") < 0) continue;
            combo->setCurrentIndex(unit);
            combo->activated(unit); // same deferred rebuild as a user selection
            break;
        }
        settle();
        for (auto* panel : scroll->widget()->findChildren<grain::CollapsiblePanel*>())
            panel->setCollapsed(false, false);
        for (int width : {900, 1280, 1800}) {
            win.resize(width, 800);
            split->setSizes({1, width}); // drag divider as far left as allowed
            check(unit, width);
            split->setSizes({520, width - 520});
            check(unit, width);
        }
        for (auto* panel : scroll->widget()->findChildren<grain::CollapsiblePanel*>())
            panel->setCollapsed(true, false);
        settle();
        split->setSizes({1, 1000});
        for (auto* panel : scroll->widget()->findChildren<grain::CollapsiblePanel*>()) {
            panel->setCollapsed(false, false);
            check(unit, win.width());
        }
    }
    // Menu and toolbar entries must share actions, especially shortcuts.
    std::map<QString, QAction*> shortcuts;
    QAction *optimize = nullptr, *compare = nullptr, *undo = nullptr, *redo = nullptr;
    for (QAction* action : win.findChildren<QAction*>()) {
        if (action->text() == "Auto-update preview") action->setChecked(false);
        if (action->text() == "Optimize layout") optimize = action;
        if (action->text() == "Compare layouts…") compare = action;
        if (action->text() == "Undo") undo = action;
        if (action->text() == "Redo") redo = action;
        if (action->shortcut().isEmpty()) continue;
        const auto key = action->shortcut().toString();
        if (!shortcuts.emplace(key, action).second) {
            std::cerr << "Duplicate shortcut: " << key.toStdString() << '\n';
            ++failures;
        }
    }
    if (!optimize || !compare || !undo || !redo || optimize->isEnabled()) return 1;
    QImage fixture(120, 80, QImage::Format_RGB32);
    fixture.fill(Qt::gray);
    const QString imagePath = settings.path() + "/image.png";
    if (!fixture.save(imagePath) || !win.openImagePath(imagePath)) return 1;
    QFile preset(settings.path() + "/layout.json");
    if (!preset.open(QIODevice::WriteOnly)) return 1;
    preset.write(R"({"tileStudioLayout":1,"sheet":{},"poster":{"gridCols":1,"gridRows":6},"color":{},"tone":{"levels":{},"curve":[[0,0],[1,1]]},"screen":{}})");
    preset.close();
    if (!win.loadLayoutPresetFile(preset.fileName())) return 1;
    settle();
    const auto summary = [&] {
        for (QLabel* label : win.statusBar()->findChildren<QLabel*>())
            if (label->text().contains(" dpi")) return label->text();
        return QString();
    };
    const QString original = summary();
    bool sawComparison = false;
    QTimer::singleShot(0, &win, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        auto* table = dialog ? dialog->findChild<QTableWidget*>() : nullptr;
        sawComparison = table && table->rowCount() > 1;
        if (dialog) dialog->reject();
    });
    compare->trigger();
    if (!sawComparison || summary() != original) {
        std::cerr << "Compare layouts must preview alternatives without changing the job on Cancel.\n";
        ++failures;
    }
    optimize->trigger();
    settle();
    const QString optimized = summary();
    if (!original.startsWith("6 sheets") || !optimized.startsWith("1 sheet")) {
        std::cerr << "Optimize did not reduce the inefficient six-sheet fixture: "
                  << optimized.toStdString() << '\n';
        ++failures;
    }
    undo->trigger();
    settle();
    if (summary() != original) { std::cerr << "Optimizer Undo failed.\n"; ++failures; }
    redo->trigger();
    settle();
    if (summary() != optimized) { std::cerr << "Optimizer Redo failed.\n"; ++failures; }
    if (failures) return 1;
    std::cout << "LRE sidebar fits at minimum and wide splitter sizes, across all units and panel expansion.\n";
    return 0;
}
