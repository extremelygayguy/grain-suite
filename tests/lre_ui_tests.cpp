#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QScrollArea>
#include <QSettings>
#include <QSplitter>
#include <QTemporaryDir>
#include <iostream>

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
    if (failures) return 1;
    std::cout << "LRE sidebar fits at minimum and wide splitter sizes, across all units and panel expansion.\n";
    return 0;
}
