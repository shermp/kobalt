#include "source_interop.h"
#include "opening_job.h"
#include "publication/source_position.h"
#include "support/strings.h"
#include "support/diagnostics.h"
#include <utility>

namespace kobalt {
SourceInterop::SourceInterop(OpeningJob job, QByteArray fingerprint)
    : job_(new OpeningJob(std::move(job))), fingerprint_(std::move(fingerprint))
{
    job_->progress = {};
    job_->notifyReuse = {};
    job_->coverReady = {};
    job_->markup = {};
    job_->retainedHash.clear();
    job_->retainedSettings = {};
    job_->restartAtStart = false;
    job_->nativeLocation.clear();
    job_->current = [lease = job_->lease] { return lease && !lease->revoked(); };
}

SourceInterop::~SourceInterop() = default;

bool SourceInterop::ready()
{
    if (job_->cancelled())
        return false;
    if (!attempted_) {
        attempted_ = true;
        ready_ = openPositionMapping(*job_, fingerprint_);
        diagnostic("source-position-mapper", { { "ready", ready_ } });
    }
    return ready_ && !job_->cancelled();
}

Location SourceInterop::source(const QString &position, bool native, Restoration *quality)
{
    if (quality)
        *quality = Restoration::Unresolved;
    if (job_->cancelled() || (native && !job_->positions))
        return {};
    if (!native) {
        const auto location = sourcePositionFromToken(position, fingerprint_);
        if (location.valid()) {
            if (quality)
                *quality = Restoration::Exact;
            return location;
        }
    }
    if (job_->cancelled() || position.isEmpty() || position.size() > 8192
        || position.startsWith('{'))
        return {};
    const auto key = (native ? QStringLiteral("native:") : QStringLiteral("blaze:")) + position;
    const auto cached = resolved_.constFind(key);
    if (cached != resolved_.cend()) {
        if (quality)
            *quality = cached->second;
        return cached->first;
    }
    Restoration result = Restoration::Unresolved;
    const auto location = resolve(position, native, &result);
    if (!job_->cancelled()) {
        const int units = key.size() + location.href.size() + location.path.size() * 2;
        if (resolved_.size() >= 4096 || cachedUnits_ + units > 1024 * 1024) {
            resolved_.clear();
            cachedUnits_ = 0;
        }
        resolved_.insert(key, qMakePair(location, result));
        cachedUnits_ += units;
    }
    if (quality)
        *quality = result;
    return location;
}

Location SourceInterop::resolve(const QString &position, bool native, Restoration *quality)
{
    if (position.isEmpty() || position.size() > 8192 || position.startsWith('{') || !ready())
        return {};
    QString anchor = position, error;
    if (native) {
        if (!job_->engine->goToPlatform(job_->positions, position, &error) || !error.isEmpty())
            return {};
        anchor = job_->engine->position();
    } else if (!job_->engine->goTo(position))
        return {};
    Location location;
    bool exact = false;
    if (!job_->engine->locationOf(anchor, &location, &exact))
        return {};
    if (quality)
        *quality = exact ? Restoration::Exact : Restoration::Approximate;
    job_->engine->releaseRetired();
    return location;
}

QString SourceInterop::blaze(const Location &location, Restoration *quality)
{
    if (quality)
        *quality = Restoration::Unresolved;
    if (!location.valid() || !ready() || !job_->engine->goToLocation(location, quality))
        return {};
    // Return the actual endpoint, rather than the first position on its page.
    const auto position = job_->engine->positionOf(location, quality);
    job_->engine->releaseRetired();
    return position;
}

QString SourceInterop::native(const Location &location, QString *error)
{
    if (!job_->positions) {
        if (error)
            *error = strings::get("error.no_supported_native_reading_position");
        return {};
    }
    Restoration quality;
    const auto anchor = blaze(location, &quality);
    if (anchor.isEmpty() || quality != Restoration::Exact || !job_->positions) {
        if (error)
            *error = strings::get("error.no_supported_native_reading_position");
        return {};
    }
    // The shared codec encodes the current source anchor; goTo keeps it apart
    // from the first visible text on the page.
    return job_->engine->platformPosition(job_->positions, error);
}

QString SourceInterop::chapter(const Location &location)
{
    Restoration quality;
    const auto anchor = blaze(location, &quality);
    return quality == Restoration::Exact ? job_->engine->chapterTitle(anchor) : QString();
}

QString SourceInterop::token(const QString &position)
{
    Restoration quality;
    const auto location = source(position, false, &quality);
    return quality == Restoration::Exact ? sourcePositionToken(location, fingerprint_) : QString();
}
} // namespace kobalt
