#include "gui/file_safety.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <stdexcept>

namespace grain {
namespace {
void fail(const QString& path, const QString& error) {
    throw std::runtime_error(QStringLiteral("%1: %2").arg(path, error).toStdString());
}
}

void saveFileAtomically(const QString& path, const QByteArray& data) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() ||
        !file.commit())
        fail(path, file.errorString());
}

QString grainPlatePath(const QString& imagePath) {
    const QFileInfo info(imagePath);
    const QString suffix = info.suffix();
    return info.dir().filePath(info.completeBaseName() + QStringLiteral("_plate.") + suffix);
}

StagedImageExport::StagedImageExport(const QString& destination)
    : destination_(destination),
      temporary_(QFileInfo(destination).dir().filePath(
          QStringLiteral(".grain-export-XXXXXX.") + QFileInfo(destination).suffix())) {
    if (!temporary_.open()) fail(destination_, temporary_.errorString());
    temporary_.close();
}

void StagedImageExport::commit() {
    QFile source(path());
    QSaveFile output(destination_);
    if (!source.open(QIODevice::ReadOnly)) fail(destination_, source.errorString());
    if (!output.open(QIODevice::WriteOnly)) fail(destination_, output.errorString());
    while (!source.atEnd()) {
        const QByteArray bytes = source.read(1024 * 1024);
        if (source.error() != QFileDevice::NoError) fail(destination_, source.errorString());
        if (output.write(bytes) != bytes.size()) fail(destination_, output.errorString());
    }
    if (!output.commit()) fail(destination_, output.errorString());
}
} // namespace grain
