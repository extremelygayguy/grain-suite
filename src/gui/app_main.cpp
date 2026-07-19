#include <QApplication>
#include <QPalette>
#include <QStyleFactory>

#include "gui/main_window.h"

namespace {

// Achromatic chrome, per the design kit: every surface is a pure grey
// (R=G=B) so the UI never biases color judgment next to the image. Hue is
// reserved for the signal-flow accents, section headers, and status lights.
const char* kAppQss = R"(
QGroupBox {
    border: none;
    border-bottom: 1px solid #333333;
    margin-top: 15px;
    padding: 4px 0 10px 0;
}
QGroupBox::title {
    subcontrol-origin: margin;
    subcontrol-position: top left;
    left: 0;
    top: 0;
    color: #e8a33d;
}
QSlider::groove:horizontal { height: 3px; background: #303030; border-radius: 1px; }
QSlider::sub-page:horizontal { background: #7d7d7d; border-radius: 1px; }
QSlider::add-page:horizontal { background: #303030; border-radius: 1px; }
QSlider::handle:horizontal {
    width: 11px; margin: -4px 0; border-radius: 5px; background: #e7e7e7;
}
QSlider::handle:horizontal:hover { background: #ffffff; }
QDoubleSpinBox, QSpinBox, QLineEdit {
    background: #1f1f1f; border: 1px solid #383838; border-radius: 4px;
    padding: 1px 4px;
}
QComboBox {
    background: #2b2b2b; border: 1px solid #383838; border-radius: 4px;
    padding: 2px 8px;
}
QPushButton {
    background: #2b2b2b; border: 1px solid #3a3a3a; border-radius: 5px;
    padding: 4px 12px;
}
QPushButton:hover { background: #333333; }
QPushButton:pressed { background: #262626; }
QToolButton { border: none; border-radius: 4px; padding: 3px 6px; color: #b9b9c0; }
QToolButton:hover { background: #333333; color: #e4e4e9; }
QToolBar { background: #252525; border: none; spacing: 2px; }
QStatusBar { background: #232323; }
QMenu { background: #252525; border: 1px solid #3a3a3a; }
QMenu::item:selected { background: #3a5f8a; }
QScrollBar:vertical { background: transparent; width: 10px; margin: 0; }
QScrollBar::handle:vertical { background: #3d3d3d; border-radius: 4px; min-height: 24px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 0; }
QScrollBar::handle:horizontal { background: #3d3d3d; border-radius: 4px; min-width: 24px; }
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }
QSplitter::handle { background: #1e1e1e; }
QScrollArea { border: none; }
)";

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Grain Studio"));
    QApplication::setOrganizationName(QStringLiteral("GrainTextureGenerator"));
    QApplication::setOrganizationDomain(QStringLiteral("graintexturegenerator"));

    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QPalette pal;
    pal.setColor(QPalette::Window, QColor(37, 37, 37));
    pal.setColor(QPalette::WindowText, QColor(228, 228, 233));
    pal.setColor(QPalette::Base, QColor(31, 31, 31));
    pal.setColor(QPalette::AlternateBase, QColor(41, 41, 41));
    pal.setColor(QPalette::Text, QColor(228, 228, 233));
    pal.setColor(QPalette::Button, QColor(43, 43, 43));
    pal.setColor(QPalette::ButtonText, QColor(228, 228, 233));
    pal.setColor(QPalette::BrightText, Qt::white);
    pal.setColor(QPalette::Highlight, QColor(58, 95, 138));
    pal.setColor(QPalette::HighlightedText, Qt::white);
    pal.setColor(QPalette::ToolTipBase, QColor(28, 28, 28));
    pal.setColor(QPalette::ToolTipText, QColor(228, 228, 233));
    pal.setColor(QPalette::PlaceholderText, QColor(120, 120, 120));
    pal.setColor(QPalette::Disabled, QPalette::Text, QColor(110, 110, 110));
    pal.setColor(QPalette::Disabled, QPalette::WindowText, QColor(110, 110, 110));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(110, 110, 110));
    QApplication::setPalette(pal);
    app.setStyleSheet(QString::fromLatin1(kAppQss));

    grain::MainWindow win;
    win.show();
    if (argc > 1)
        win.openImagePath(QString::fromLocal8Bit(argv[1]));
    else
        win.maybeOpenDefaultImage();
    return QApplication::exec();
}
