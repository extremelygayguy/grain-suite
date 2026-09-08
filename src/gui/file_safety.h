#pragma once

#include <QByteArray>
#include <QString>
#include <QTemporaryFile>

namespace grain {

// Throws on failure; QSaveFile preserves the previous file until commit.
void saveFileAtomically(const QString& path, const QByteArray& data);
QString grainPlatePath(const QString& imagePath);

// Image codecs take paths, so render beside the destination before copying
// the completed file into an atomic QSaveFile transaction.
class StagedImageExport {
public:
    explicit StagedImageExport(const QString& destination);
    QString path() const { return temporary_.fileName(); }
    void commit();

private:
    QString destination_;
    QTemporaryFile temporary_;
};

} // namespace grain
