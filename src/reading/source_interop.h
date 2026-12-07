#pragma once
#include "publication/location.h"
#include <QByteArray>
#include <QHash>
#include <QString>
#include <memory>

namespace kobalt {
struct OpeningJob;
class Engine;

// Owned by one opening and used only on the publication worker. The matching
// Blaze document is opened lazily, solely for existing source/position codecs.
// It never supplies a displayed frame or writes saved reading data.
class SourceInterop
{
public:
    SourceInterop(OpeningJob job, QByteArray fingerprint);
    ~SourceInterop();
    Location source(const QString &position, bool native = false, Restoration *quality = nullptr);
    QString blaze(const Location &, Restoration *quality = nullptr);
    QString native(const Location &, QString *error);
    QString chapter(const Location &);
    QString token(const QString &position);

    const QByteArray &fingerprint() const { return fingerprint_; }

private:
    bool ready();
    Location resolve(const QString &, bool native, Restoration *);
    QHash<QString, QPair<Location, Restoration>> resolved_;
    int cachedUnits_ = 0;
    std::unique_ptr<OpeningJob> job_;
    QByteArray fingerprint_;
    bool attempted_ = false, ready_ = false;
};
} // namespace kobalt
