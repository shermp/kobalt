#include "opening_job.h"
#include "publication/source_position.h"
#include "source_interop.h"
#include "publication/zip_resource.h"
#include "dictionaries/stardict.h"
#include "appearance_settings.h"
#include "engine/engine_activity.h"
#include "storage/reader_storage.h"
#include "support/diagnostics.h"
#include "support/qt_compat.h"
#include "support/strings.h"
#include "support/main_thread.h"
#include "sync/kosync.h"
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#ifdef KOBALT_WITH_WEBKIT
#  include "engine/webkit/font_config.h"
#endif

namespace kobalt {
namespace {
QByteArray readUserStyleSheet(const QString &path)
{
    mainthread::blocking("read user stylesheet");
    if (path.isEmpty() || !QFileInfo(path).isFile()) {
        return {};
    }
    // Bound memory on small devices. A missing or unusable stylesheet never
    // prevents reading, and an empty file intentionally disables custom CSS.
    constexpr qint64 maximumBytes = 256 * 1024;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maximumBytes) {
        return {};
    }
    const auto bytes = file.read(maximumBytes + 1);
    if (file.error() != QFile::NoError || bytes.size() > maximumBytes || bytes.contains('\0')) {
        return {};
    }
    return bytes;
}

// Nickel's reader opens every saved position, falling back to the chapter or
// the book start without a message. Log the fallback, with the chapter file
// inside the book, so a device report can tell which position failed.
bool openAtPlatform(Engine &engine, const PositionCodec &codec, const QString &location,
                    QString *failure)
{
    QString error;
    const auto target = engine.goToPlatformNearest(codec, location, &error);
    if (target == Engine::PositionTarget::Unavailable) {
        if (failure)
            *failure = error;
        return false;
    }
    if (target != Engine::PositionTarget::Exact) {
        diagnostic("native-position-fallback",
                   { { "target", target == Engine::PositionTarget::Chapter ? "chapter" : "book" },
                     { "error_code", diagnosticErrorCode(error) },
                     { "chapter",
                       location.left(location.indexOf('#') < 0 ? location.size()
                                                               : location.indexOf('#')) } });
    }
    return true;
}

void publishCover(const OpeningJob &job, OpeningState &state)
{
    if (state.coverPublished || !job.coverReady || job.cancelled())
        return;
    auto image = job.engine->coverImage({ 2048, 2048 }, job.coverPath);
    state.coverPublished = !image.isNull();
    job.coverReady(std::move(image));
}

void restartBook(const OpeningJob &job, OpeningState &state)
{
    if (!job.engine->goToFraction(0))
        state.outcome = OpeningResult::failed(OpeningFailureKind::InvalidContent,
                                              strings::key("error.could_not_find_that_passage"));
}

void locate(const OpeningJob &job, OpeningState &state, const QString &location)
{
    QString detail;
    if (!openAtPlatform(*job.engine, job.positions, location, &detail))
        state.outcome = OpeningResult::failed(job.positions ? OpeningFailureKind::InvalidContent
                                                            : OpeningFailureKind::HostUnavailable,
                                              "opening.platform-position", detail);
}

// Recheck readable content through the fresh authorized server
// when the text itself is not read again. Never treat a matching
// archive hash as an access decision.
bool readable(OpeningState &state)
{
    if (state.resources->readBounded(state.probe, ResourceCache::budgetBytes).isEmpty()
        || !state.resources->error().isEmpty()) {
        state.outcome = OpeningResult::failed(
                OpeningFailureKind::Io,
                strings::key("error.nickel_did_not_supply_readable_publication_text"));
        return false;
    }
    return true;
}

// Asks the host for the book's resources and decides whether the layout that
// the engine kept from the previous opening still fits them.
void bindResources(OpeningJob &job, OpeningState &state)
{
    const auto &engine = job.engine;
    state.resources = job.factory(state.publication.sizes(), job.systemFont, state.contentRejected);
    if (!state.resources)
        state.outcome = OpeningResult::failed(OpeningFailureKind::HostUnavailable,
                                              strings::key("error.cannot_read_the_publication"));
    const auto userStyleSheet = readUserStyleSheet(job.userStyleSheetPath);
    // A deferred image failure or changed user CSS requires a fresh
    // layout, even when the publication and appearance are unchanged.
    state.retainedHit = state.resources && !job.retainedHash.isEmpty()
            && job.retainedHash == state.digest && engine->resourceError().isEmpty()
            && engine->userStyleSheet() == userStyleSheet;
    engine->setUserStyleSheet(userStyleSheet);
    // Cold opening normalizes missing, old or invalid appearance fields.
    // Reuse only the settings that produced this retained layout.
    if (!appearance::same(job.saved, job.retainedSettings))
        state.retainedHit = false;
    for (const auto &name : state.publication.names()) {
        if (name.endsWith(".xhtml", Qt::CaseInsensitive)
            || name.endsWith(".html", Qt::CaseInsensitive)) {
            state.probe = name;
            break;
        }
    }
    if (state.retainedHit) {
        if (state.probe.isEmpty())
            state.retainedHit = false;
        else
            readable(state);
    }
    if (state.retainedHit && state.outcome.ready()
        && !engine->rebindResources(state.resources, state.publication.sizes()))
        state.retainedHit = false;
}
} // namespace

OpeningResult OpeningJob::interrupted() const
{
    return OpeningResult::failed(lease && lease->end() == SourceLease::End::Revoked
                                         ? OpeningFailureKind::Revoked
                                         : OpeningFailureKind::Cancelled,
                                 strings::key("error.opening_interrupted"));
}

// A WebKit opening pins the same file it uses to read the directory and fingerprints.
static void inspectSource(OpeningJob &job, OpeningState &state, QFile &file,
                          ZipResourceIndex *pin = nullptr)
{
    file.setFileName(job.path);
    if (job.cancelled())
        state.outcome = job.interrupted();
    else if (!job.factory)
        state.outcome = OpeningResult::failed(OpeningFailureKind::HostUnavailable,
                                              strings::key("error.opening_interrupted"));
    else if (!file.open(QIODevice::ReadOnly))
        state.outcome = OpeningResult::failed(OpeningFailureKind::Io,
                                              strings::key("error.cannot_read_the_publication"));
    else if (const bool pinned = !pin || pin->pin(file);
             !state.publication.inspect(file, nullptr, &state.outcome)) {
        // The inspector supplies the typed failure.
    } else if (!pinned || (pin && !pin->stillPinned(file)) || !file.seek(0))
        state.outcome = OpeningResult::failed(OpeningFailureKind::Io,
                                              strings::key("error.cannot_read_the_publication"));
    else {
        state.directoryMs = state.timer.elapsed();
        state.sourceSize = file.size();
        state.digest = state.publication.fingerprint();
        state.syncDigest = kosync::documentDigest(file);
        state.savedMatches = job.saved.value("fingerprint").toString().toLatin1() == state.digest;
        // States saved before the fingerprint hold the SHA-256 of the whole
        // file. Hash it once so that they keep their position and typography.
        const auto legacy = job.saved.contains("fingerprint")
                ? QByteArray()
                : job.saved.value("sha256").toString().toLatin1();
        if (!legacy.isEmpty()) {
            QCryptographicHash hash(QCryptographicHash::Sha256);
            const auto length = file.size();
            int previousPercent = -1;
            while (!file.atEnd() && !job.cancelled()) {
                const auto chunk = file.read(ResourceCache::blockBytes);
                if (chunk.isEmpty()) {
                    state.outcome = OpeningResult::failed(
                            OpeningFailureKind::Io,
                            strings::key("error.cannot_read_the_publication"));
                    break;
                }
                hash.addData(chunk);
                const int percent = int(file.pos() * 100 / length);
                if (percent != previousPercent) {
                    job.report(OpeningStage::Content, percent);
                    previousPercent = percent;
                }
            }
            if (job.cancelled())
                state.outcome = job.interrupted();
            else if (state.outcome.ready())
                state.savedMatches = hash.result().toHex() == legacy;
        }
        job.report(OpeningStage::Content, 100);
        state.hashMs = state.timer.elapsed() - state.directoryMs;
    }
}

void mergeSavedState(OpeningJob &job, OpeningState &state)
{
    job.markup.sourceFingerprint = state.digest;
    auto &saved = job.saved;
    const auto bionic = saved.value("bold_reading");
    const auto dark = saved.value("dark_mode");
    const auto inpageFootnotes = saved.value("inpage_footnotes");
    const auto hideNonlinear = saved.value("hide_nonlinear_fragments");
    const auto normalization = appearance::normalizationSettings(saved);
    const auto landscapeColumns = saved.value("two_columns_landscape");
    const auto chapterStartsSpread = saved.value("chapter_starts_spread");
    const auto columnSpacing = saved.value("column_spacing_percent");
    const auto wordSpacing = saved.value("word_spacing");
    const auto paragraphSpacing = saved.value("paragraph_spacing");
    const auto paragraphIndent = saved.value("paragraph_indent");
    const auto tracking = saved.value("justification_tracking");
    const auto hanging = saved.value("hanging_punctuation");
    const auto widowsOrphans = saved.value("widows_orphans");
    if (!state.savedMatches)
        saved = {};
    saved["bold_reading"] = bionic;
    saved["dark_mode"] = dark;
    saved["hide_nonlinear_fragments"] = hideNonlinear;
    saved["inpage_footnotes"] = inpageFootnotes;
    for (const auto *key : appearance::normalizationKeys)
        saved[key] = normalization.value(key);
    saved["two_columns_landscape"] = landscapeColumns;
    saved["chapter_starts_spread"] = chapterStartsSpread;
    saved["column_spacing_percent"] = columnSpacing;
    saved["word_spacing"] = wordSpacing;
    saved["paragraph_spacing"] = paragraphSpacing;
    saved["paragraph_indent"] = paragraphIndent;
    saved["justification_tracking"] = tracking;
    saved["hanging_punctuation"] = hanging;
    saved["widows_orphans"] = widowsOrphans;
    appearance::migrateLineSpacing(saved);
    if (!job.appearanceDefaults.isEmpty()) {
        appearance::applyBookDefaults(saved, job.appearanceDefaults);
    }
    if (!job.pinnedAppearance.isEmpty())
        appearance::copy(saved, job.pinnedAppearance);
    state.restart = job.restartAtStart || !saved.value("finished_position").toString().isEmpty();
    if (!state.restart)
        state.sourceLocation = savedSourcePosition(saved, state.digest, true);
    // Keep the saved position until the document loads: it selects
    // the DOM version used by existing bookmarks and annotations.
    if (state.restart)
        saved.remove("imported_native_location");
    state.initial = !state.restart && saved.value("position").toString().isEmpty()
            ? job.nativeLocation
            : QString();
}

static void restoreSharedPosition(OpeningJob &job, OpeningState &state)
{
    if (!state.outcome.ready() || job.cancelled() || !state.sourceLocation.valid())
        return;
    Restoration restoration = Restoration::Unresolved;
    if (job.engine->goToLocation(state.sourceLocation, &restoration)
        && restoration == Restoration::Exact)
        state.sourceLocation = {};
    // A legacy fallback must not overwrite a valid companion position,
    // even if this layout could not resolve it.
    state.outcome.recoveredPosition = false;
}

void openRetained(OpeningJob &job, OpeningState &state)
{
    const auto &engine = job.engine;
    job.notifyReuse();
    publishCover(job, state);
    const auto modelStart = state.timer.elapsed();
    if (!engine->applyAppearance(kobalt::appearance::Patch(job.saved), job.size))
        state.outcome =
                OpeningResult::failed(OpeningFailureKind::InvalidContent,
                                      strings::key("error.cannot_restore_the_retained_appearance"));
    else if (state.restart)
        restartBook(job, state);
    else if (!state.initial.isEmpty())
        locate(job, state, state.initial);
    else if (!job.saved.value("position").toString().isEmpty())
        state.outcome = engine->restoreSavedPosition(job.saved.value("position").toString());
    restoreSharedPosition(job, state);
    if (state.outcome.ready() && !job.cancelled()) {
        state.frame = capture(*engine, job.positions, false, job.markup, job.markupGeneration,
                              job.printed);
        state.frame.author = engine->author();
        state.frame.cover = engine->coverImage({ 120, 180 });
        job.report(OpeningStage::Ready, 100);
    }
    state.modelMs = state.timer.elapsed() - modelStart;
}

void openCold(OpeningJob &job, OpeningState &state)
{
    const auto &engine = job.engine;
    auto &outcome = state.outcome;
    // A cached book reads no text from Nickel either. A parsed book
    // reads the probed resource from memory afterwards.
    const bool cached = !job.documentCachePath.isEmpty() && !state.probe.isEmpty()
            && readable(state)
            && (!job.migrateKoboDocumentCache
                || storage::prepareDocumentCache(
                        { QFileInfo(job.documentCachePath).absolutePath() },
                        [&job] { return job.cancelled(); }));
    engine->setDocumentCache(cached ? job.documentCachePath : QString(),
                             cached ? state.digest : QByteArray(), KOBALT_LAYOUT_POLICY,
                             state.sourceSize);
    const auto modelStart = state.timer.elapsed();
    job.report(OpeningStage::Text, 0);
    if (outcome.ready()
        && engine->openResources(
                state.resources, state.publication.sizes(), job.size, job.saved, nullptr,
                job.progress, &outcome, [&job, &state] { publishCover(job, state); },
                job.notifyReuse)) {
        if (state.restart)
            restartBook(job, state);
        else if (!state.initial.isEmpty())
            locate(job, state, state.initial);
        restoreSharedPosition(job, state);
        if (outcome.ready()) {
            job.report(OpeningStage::Ready, 0);
            state.frame = capture(*engine, job.positions, false, job.markup, job.markupGeneration,
                                  job.printed);
            state.frame.author = engine->author();
            state.frame.cover = engine->coverImage({ 120, 180 });
            job.report(OpeningStage::Ready, 100);
        }
    }
    state.modelMs = state.timer.elapsed() - modelStart;
}

void logOpeningPhases(const OpeningJob &job, const OpeningState &state)
{
    const auto &outcome = state.outcome;
    diagnostic("opening-phases",
               { { "directory_ms", double(state.directoryMs) },
                 { "hash_ms", double(state.hashMs) },
                 { "model_load_ms", double(state.modelMs) },
                 { "retained_book_hit", state.retainedHit },
                 { "document_cache_hit",
                   !state.retainedHit && outcome.ready() && job.engine->openedFromCache() } });
    diagnostic("open-end",
               { { "elapsed_ms", state.timer.nsecsElapsed() / 1e6 },
                 { "failed", !outcome.ready() },
                 { "error_code",
                   outcome.failure() ? QString::fromLatin1(outcome.failure()->reason.constData())
                                     : QString() } });
}

bool openPositionMapping(OpeningJob &job, const QByteArray &fingerprint)
{
    OpeningState state;
    state.timer.start();
    QFile file;
    inspectSource(job, state, file);
    if (!state.outcome.ready() || state.digest != fingerprint || job.cancelled())
        return false;
    mergeSavedState(job, state);
    bindResources(job, state);
    if (!state.outcome.ready() || job.cancelled())
        return false;
    // Mapping never needs a whole-book layout or background pagination. Use
    // the existing bounded chapter window; source jumps load their own item.
    job.saved["koblaze_first_spine_item"] = 0;
    job.saved["koblaze_last_spine_item"] = 0;
    OpeningResult result;
    return job.engine->openResources(state.resources, state.publication.sizes(), job.size,
                                     job.saved, nullptr, {}, &result)
            && result.ready() && !job.cancelled();
}

OpeningOutput runOpening(OpeningJob &job)
{
    OpeningState state;
    auto &outcome = state.outcome;
    if (!job.coverPath.isEmpty())
        publishCover(job, state);
    state.timer.start();
    diagnostic("open-start");
    QFile file;
    inspectSource(job, state, file);
    if (outcome.ready()) {
        // Source positions belong to one publication fingerprint. A replacement
        // can supply a current native position, otherwise it opens at the start.
        const bool obsoletePosition = !state.savedMatches
                && !job.saved.value("position").toString().isEmpty()
                && (job.saved.contains("fingerprint") || job.saved.contains("sha256"));
        mergeSavedState(job, state);
        job.engine->mainTextMarks = job.saved.value("main_text_marks").toObject();
        bindResources(job, state);
        if (state.retainedHit && outcome.ready())
            openRetained(job, state);
        else if (outcome.ready())
            openCold(job, state);
        if (outcome.ready() && obsoletePosition && !state.sourceLocation.valid())
            outcome.recoveredPosition = true;
        // From here only the engine keeps the resources, if it opened them.
        state.resources.reset();
    }
    if (outcome.ready() && !job.cancelled()) {
        QElapsedTimer counting;
        counting.start();
        const auto counts = job.engine->wordCounts(job.current);
        captureChapters(state.frame, *job.engine);
        diagnostic("chapter-count",
                   { { "ready", counts.total >= 0 },
                     { "chapters", counts.chapters.size() },
                     { "cache_hit", counts.cached },
                     { "milliseconds", double(counting.nsecsElapsed()) / 1000000 } });
    }
    if (outcome.ready() && !state.frame.error.isEmpty())
        outcome = OpeningResult::failed(OpeningFailureKind::Io, "opening.resource-read",
                                        state.frame.error);
    if (!outcome.ready() && state.contentRejected->load())
        outcome.rememberContentRejection();
    if (job.cancelled())
        outcome = job.interrupted();
    logOpeningPhases(job, state);
    OpeningOutput output;
    if (outcome.ready() && !job.cancelled()) {
        output.customPins = storage::readCustomPins(job.customPinsPath);
        if (!job.dictionariesPath.isEmpty())
            FolderDictionaries::prepare(job.dictionariesPath, [&job] { return job.cancelled(); });
        if (job.cancelled())
            outcome = job.interrupted();
    }
    output.frame = std::move(state.frame);
    output.deferredSource = state.sourceLocation;
    output.outcome = outcome;
    output.digest = state.digest;
    output.syncDigest = state.syncDigest;
    output.savedMatches = state.savedMatches;
    return output;
}

#ifdef KOBALT_WITH_WEBKIT
OpeningOutput runWebKitOpening(OpeningJob &job)
{
    struct PinnedSource
    {
        QFile file;
        ZipResourceIndex index;
    };

    const auto pinned = std::make_shared<PinnedSource>();
    OpeningState state;
    state.timer.start();
    inspectSource(job, state, pinned->file, &pinned->index);
    OpeningOutput output;
    if (state.outcome.ready()) {
        auto sourceStart = savedSourcePosition(job.saved, state.digest);
        output.interop = std::make_shared<SourceInterop>(job, state.digest);
        const bool restart =
                job.restartAtStart || !job.saved.value("finished_position").toString().isEmpty();
        if (!restart && !sourceStart.valid() && state.savedMatches) {
            Restoration quality;
            const auto savedPosition = job.saved.value("position").toString();
            sourceStart = output.interop->source(savedPosition, false, &quality);
            if (sourceStart.valid())
                diagnostic("source-position-restored",
                           { { "exact", quality == Restoration::Exact } });
        }
        if (!restart && !sourceStart.valid() && !job.nativeLocation.isEmpty())
            sourceStart = output.interop->source(job.nativeLocation, true);
        mergeSavedState(job, state);
        // Resource-only admission also runs without an engine or host fonts.
        // A real session supplies its shared font inputs explicitly.
        std::shared_ptr<webkit::FontConfig> fonts;
        if (!(job.fonts.sources == FontSources{}) || !job.fonts.fallbackFiles.isEmpty()) {
            fonts = webkit::FontConfig::prepare(job.fonts);
            if (!fonts) {
                output.outcome = OpeningResult::failed(OpeningFailureKind::HostUnavailable,
                                                       "opening.wpe-fonts");
                output.digest = state.digest;
                return output;
            }
        }
        auto cache = job.factory(state.publication.sizes(), job.systemFont, state.contentRejected);
        if (cache) {
            cache->addCancellationCheck([pinned, path = QFile::encodeName(job.path)] {
                return !pinned->index.stillPinnedPath(path);
            });
        }
        QString error;
        auto scope = WebResources::open(state.publication, std::move(cache), job.lease, &error);
        if (scope) {
            scope->setPositionResolver([interop = output.interop](const QString &position) {
                Restoration quality;
                const auto location = interop->source(position, false, &quality);
                return quality == Restoration::Exact ? location : Location{};
            });
            auto &source = output.webSource;
            source.fonts = fonts;
            if (fonts) {
                output.frame.fontCatalog = fonts->catalog();
                for (const auto &font : output.frame.fontCatalog)
                    output.frame.fonts.append(font.family);
            }
            source.lease = job.lease;
            source.spine = scope->spine();
            source.linearSpine = scope->linearSpineItems();
            source.progress = scope->progressMap();
            source.language = scope->language();
            source.userStyleSheet = readUserStyleSheet(job.userStyleSheetPath);
            for (const auto &href : source.spine) {
                const auto uri = scope->url(href);
                if (uri.size() > int(spike::maxBookHref)
                    || href.toUtf8().size() > int(spike::maxBookHref)) {
                    state.outcome = OpeningResult::failed(OpeningFailureKind::Unsupported,
                                                          "opening.wpe-spine-path");
                    break;
                }
                source.uris.append(uri);
            }
            source.resources = std::move(scope);
            output.frame.state["wpe_embedded_fonts"] = source.resources->hasEmbeddedFonts();
            output.frame.state["main_text_marks"] = job.saved.value("main_text_marks").toObject();
            if (!state.restart)
                output.webStart = sourceStart;
            output.savedMatches = state.savedMatches;
            output.frame.state["font_pixels"] = qBound(
                    minimumFontPixels(), job.saved.value("font_pixels").toInt(defaultFontPixels()),
                    maximumFontPixels());
            output.frame.state["line_spacing"] =
                    qBound(100, job.saved.value("line_spacing").toInt(defaultLineSpacing),
                           maximumLineSpacing);
            output.frame.state["line_spacing_version"] = 1;
            output.frame.state["font_face"] =
                    job.saved.value("font_face").toString(defaultFontFace);
            output.frame.state["default_font_face"] =
                    job.saved.value("default_font_face").toString(defaultFontFace);
            output.frame.state["font_weight"] =
                    job.saved.value("font_weight").toInt(defaultVariableFontWeight);
            output.frame.state["font_optical_size"] =
                    job.saved.value("font_optical_size").toDouble();
            output.frame.state["text_alignment"] =
                    job.saved.value("text_alignment").toString("left");
            output.frame.state["paragraph_spacing"] =
                    appearance::paragraphSpacing(job.saved.value("paragraph_spacing"));
            output.frame.state["paragraph_indent"] =
                    appearance::paragraphIndent(job.saved.value("paragraph_indent"));
            const auto wordSpacing = job.saved.value("word_spacing").toInt(100);
            output.frame.state["word_spacing"] =
                    appearance::validWordSpacing(wordSpacing) ? wordSpacing : 100;
            const auto widows = job.saved.value("widows_orphans").toString();
            output.frame.state["widows_orphans"] =
                    widows == "avoid" || widows == "allow" ? widows : "publisher";
            for (const auto *key : appearance::fallbackFontKeys)
                output.frame.state[key] = job.saved.value(key).toString();
            const auto savedHyphenation = job.saved.value("hyphenation");
            const auto hyphenation = savedHyphenation.isBool()
                    ? (savedHyphenation.toBool() ? QStringLiteral("auto") : QStringLiteral("off"))
                    : savedHyphenation.toString("off");
            output.frame.state["hyphenation"] =
                    hyphenation == "auto" || hyphenation == "on" ? hyphenation : "off";
            output.frame.state["dark_mode"] = job.saved.value("dark_mode").toBool();
            output.frame.state["hide_nonlinear_fragments"] =
                    job.saved.value("hide_nonlinear_fragments").toBool();
            const auto normalization = appearance::normalizationSettings(job.saved);
            for (const auto *key : appearance::nativeNormalizationKeys)
                output.frame.state[key] = normalization.value(key);
            // applyBookDefaults already resolves global physical margins at this density.
            for (const auto *key : appearance::marginKeys)
                if (job.saved.contains(key))
                    output.frame.state[key] = job.saved.value(key);
            for (const auto *key : { "columns", "two_columns_landscape", "column_spacing_percent" })
                if (job.saved.contains(key))
                    output.frame.state[key] = job.saved.value(key);
            output.frame.title = source.resources->title();
            if (output.frame.title.isEmpty())
                output.frame.title = QFileInfo(job.path).completeBaseName();
            output.frame.author = source.resources->author();
            const auto navigation = source.resources->navigationData();
            output.frame.chapters = navigation.chapters;
            output.frame.printedPages = navigation.printedPages;
            output.frame.landmarks = navigation.landmarks;
            source.mainStarts = navigation.mainStarts;
            source.mainEnds = navigation.mainEnds;
            for (const auto &page : navigation.printedPages) {
                const QUrl target(page.position);
                auto href = target.path(QUrl::FullyDecoded);
                if (href.startsWith('/'))
                    href.remove(0, 1);
                source.printedPages[href].append(
                        { target.fragment(QUrl::FullyDecoded), page.title });
            }
            if (output.frame.chapters.isEmpty()) {
                for (int i = 0; i < source.uris.size(); ++i)
                    output.frame.chapters.append({ QFileInfo(source.spine[i]).completeBaseName(),
                                                   QString::fromUtf8(source.uris[i]) });
            }
            source.chapters = output.frame.chapters;
            source.indexSpine();
            output.frame.state["title"] = output.frame.title;
            output.customPins = storage::readCustomPins(job.customPinsPath);
            if (!job.dictionariesPath.isEmpty())
                FolderDictionaries::prepare(job.dictionariesPath,
                                            [&job] { return job.cancelled(); });
            if (!job.coverPath.isEmpty() && job.coverReady && !job.cancelled()) {
                QString usedPath;
                auto cover = job.engine->coverImage({ 2048, 2048 }, job.coverPath, &usedPath);
                job.coverReady(usedPath.isEmpty() ? QImage() : std::move(cover));
            }
        } else {
            const auto kind = state.publication.protectedBook() ? OpeningFailureKind::Protected
                                                                : OpeningFailureKind::Unsupported;
            state.outcome = OpeningResult::failed(kind, "opening.wpe-admission", error);
        }
    }
    if (job.cancelled())
        state.outcome = job.interrupted();
    if (!state.outcome.ready())
        output.webSource = {};
    output.outcome = state.outcome;
    output.digest = state.digest;
    output.syncDigest = state.syncDigest;
    return output;
}
#endif
} // namespace kobalt
