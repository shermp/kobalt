#include "reading/header_footer.h"
#include <cmath>
#include "support/qt_compat.h"
#include "support/percentage_text.h"
#include "reader_session.h"
#include "render/page_refresh_regions.h"
#include "opening_job.h"
#include "source_interop.h"
#include "publication/source_position.h"
#include "publication/web_resources.h"
#include "sync/kosync.h"
#include "engine/engine_worker.h"
#include "engine/font_defaults.h"
#include "render/highlight_paint.h"
#include "render/page_content.h"
#include "appearance_settings.h"
#include "style_sample.h"
#include "engine/engine_activity.h"
#include "support/diagnostics.h"
#include <QElapsedTimer>
#include "publication/publication.h"
#include "storage/sleep_snapshot.h"
#include "storage/preview_store.h"
#include "support/main_thread.h"
#include <QDir>
#include <QFile>
#include "reading/rendering_mode.h"
#include <QFileInfo>
#include <QJsonDocument>
#include <QFontInfo>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QPointer>
#include <QRegion>
#include <QThread>
#include <QTimer>
#include <QGuiApplication>
#include <QScreen>
#include <QUrl>
#include <utility>

namespace kobalt {
namespace {
// Hybrid rendering starts its count after this many page turns without a
// change of the appearance.
constexpr int backgroundCountTurns = 3;

struct DocumentDeleter
{
    void operator()(Engine *value) const
    {
        EngineJob job;
        delete value;
    }
};

} // namespace

namespace {
// Ticks on the same scale as ReaderSession::mainProgress(), measured in a
// layout of the whole book so they match the page that the reader adopts.
// An estimate would put several chapters of one spine item on its first
// page and move them later.
QVector<double> wholeBookTicks(Engine &engine, const QString &first, const QString &after,
                               bool deferred, const std::function<bool()> &current)
{
    // The main text marks, not their resolved positions: those differ
    // between a chapter and the whole book.
    const auto range =
            QString::fromUtf8(QJsonDocument(engine.mainTextMarks).toJson(QJsonDocument::Compact));
    const int total = engine.wholeBookPageCount();
    // Each tick cuts a 4-pixel gap in the bar, so the bar's width sets how
    // many it can hold: one every 12 design pixels on average keeps two
    // thirds of the bar.
    const int maxTicks = engine.viewport().width() / qMax(1, readingPixels(12));
    // Ticks measured for this layout and these marks do not change, unless
    // an older, larger limit allowed them. While the marks wait for their
    // source, `first` and `after` are not theirs.
    QVector<double> saved;
    const bool known = engine.savedWholeBookTicks(range, &saved) && saved.size() <= maxTicks;
    if (known || total <= 0 || deferred)
        return known ? saved : QVector<double>{};
    int firstPage = 0, lastPage = total - 1;
    if (!first.isEmpty() || !after.isEmpty()) {
        const auto bounds = engine.wholeBookPages({ first, after }, current, true);
        if (!first.isEmpty() && bounds.value(0) > 0)
            firstPage = qBound(0, bounds.value(0) - 1, total - 1);
        if (!after.isEmpty() && bounds.value(1) > 0)
            lastPage = qBound(firstPage, qMax(bounds.value(0), bounds.value(1)) - 1, total - 1);
    }
    const int mainPages = lastPage - firstPage + 1;
    // The shallowest level of the contents with three chapter starts inside
    // the main text, between its first and last page, or else the level with
    // the most that the bar can hold. Some books put their chapters
    // under a part or a half-title, beside front and back matter.
    const auto chapters = engine.wholeBookChapters();
    int deepest = 0;
    for (const auto &chapter : chapters)
        deepest = qMax(deepest, chapter.depth);
    QVector<double> ticks;
    for (int depth = 0; depth <= deepest && ticks.size() < 3; ++depth) {
        QStringList positions;
        for (const auto &chapter : chapters)
            if (chapter.depth == depth && !chapter.position.isEmpty())
                positions.append(chapter.position);
        const auto pages = engine.wholeBookPages(positions, current);
        if (pages.size() != positions.size())
            return {};
        QVector<double> level;
        for (const int page : pages) {
            const int main = page - 1 - firstPage;
            // The bar's ends need no tick. Rounded as the saved record keeps
            // them, so a measured tick equals the saved one and nothing
            // repaints.
            if (page > 0 && main > 0 && main < mainPages - 1)
                level.append(std::round(pageProgressFraction(main, mainPages) * 1000000) / 1000000);
        }
        // Deeper levels than one with too many ticks would only show part of
        // the book, so the search ends there.
        if (level.size() > maxTicks)
            break;
        if (level.size() > ticks.size())
            ticks = level;
    }
    engine.rememberWholeBookTicks(ticks, range);
    return ticks;
}
} // namespace

void captureChapters(ReaderFrame &result, Engine &engine, const std::function<bool()> &current)
{
    const auto chapter = engine.chapterProgress();
    result.state["chapter_title"] = chapter.title;
    result.state["chapter_page"] = chapter.page;
    result.state["chapter_pages"] = chapter.pages;
    result.printedPages = engine.printedPages();
    result.landmarks = engine.landmarks();
    result.chapters = engine.chapters();
    result.chapterGraph = engine.chapterGraph();
    result.totalWords = engine.totalWords();
    result.contentsSelection = engine.chapterSelection(result.chapters);
    result.graphSelection = engine.chapterSelection(result.chapterGraph);
    if (engine.partOfBook()) {
        const auto bookPages = [&engine, &current](QVector<ChapterLink> &links) {
            QStringList positions;
            for (const auto &link : links)
                positions.append(link.position);
            const auto pages = engine.bookPages(positions, current);
            for (int i = 0; i < links.size(); ++i)
                links[i].page = pages.value(i, 0) > 0 ? pages[i] - 1 : -1;
        };
        bookPages(result.chapters);
        bookPages(result.chapterGraph);
    }
    auto hints = engine.mainTextHints(true);
    bool deferred = false;
    if (!engine.validMainTextRange(hints.first, hints.second, &deferred))
        hints.second.clear();
    QString first = hints.first, after = hints.second;
    auto marks = engine.mainTextMarks;
    for (bool start : { true, false }) {
        const auto key = start ? "start" : "end";
        auto mark = marks.value(key).toObject();
        if (mark.isEmpty())
            continue;
        if (!mark.contains("anchor")) {
            const int i = mark.value("index").toInt(-1);
            if (i < 0 || i >= result.chapters.size())
                continue;
            const auto &link = result.chapters[i];
            if (link.title != mark.value("title").toString() || link.position.isEmpty())
                continue;
            // An unloaded spine item can have one placeholder for several TOC entries.
            // Resolve the selected entry against the source before retaining its anchor.
            const auto anchor = start
                    ? engine.chapterBoundaryPosition(result.chapters, i, &deferred)
                    : engine.afterChapter(result.chapters, i, &deferred);
            if (anchor.isNull() || (start && anchor.isEmpty())) {
                marks.remove(key);
                continue;
            }
            mark["anchor"] = anchor;
            marks[key] = mark;
        }
        // An empty exclusive end explicitly includes the last spine item.
        (start ? first : after) = mark.value("anchor").toString();
    }
    // Older versions allowed crossed marks. Restore the offending side to its
    // publication default before computing words or pages, including on reopen.
    if (!engine.validMainTextRange(first, after, &deferred)) {
        if (marks.contains("end")) {
            marks.remove("end");
            after = hints.second;
        }
        if (!engine.validMainTextRange(first, after, &deferred) && marks.contains("start")) {
            marks.remove("start");
            first = hints.first;
        }
        if (!engine.validMainTextRange(first, after, &deferred))
            after.clear();
    }
    if (deferred) {
        // Keep the original marks until the necessary source fragments can be read.
        first = hints.first;
        after = hints.second;
    } else
        engine.mainTextMarks = marks;
    result.state["main_text_marks"] = engine.mainTextMarks;
    const double fraction = engine.bookFraction();
    const auto rough = fraction >= 0 ? engine.roughPages() : Engine::RoughPages{};
    const bool wholeBookReady = fraction >= 0 && engine.fullDocumentReady();
    result.mainTextPagesEstimated = false;
    QVector<int> bounds;
    if (!first.isEmpty() || !after.isEmpty()) {
        const QStringList positions{ first, after };
        // Once the chapter shows the exact whole-book page, measure its main-text
        // offset and total in the same layout.
        if (rough.pages > 0 && !rough.pagesEstimated) {
            bounds = wholeBookReady ? engine.wholeBookPages(positions, current, true)
                                    : engine.countedSpineBoundaryPages(first, after);
        }
        if (bounds.size() != positions.size() || (!first.isEmpty() && bounds[0] <= 0)
            || (!after.isEmpty() && bounds[1] <= 0)) {
            // A saved page map can know the whole total before the full layout
            // is ready to place the main-text anchors on their exact pages.
            result.mainTextPagesEstimated = fraction >= 0;
            auto chapterBounds = engine.bookPages(positions, current, true);
            for (int i = 0; i < qMin(bounds.size(), chapterBounds.size()); ++i) {
                if (bounds[i] > 0)
                    chapterBounds[i] = bounds[i];
            }
            if (!chapterBounds.isEmpty())
                bounds = std::move(chapterBounds);
        }
    }
    const int firstPage = first.isEmpty() ? -1 : bounds.value(0, -1);
    int lastPage = after.isEmpty() ? -1 : bounds.value(1, -1);
    // A short interval can round to a single estimated page. Keep its source anchors.
    if (lastPage > 0)
        lastPage = qMax(firstPage, lastPage);
    result.state["main_text_bounded"] =
            !first.isEmpty() || !after.isEmpty() || !engine.mainTextMarks.isEmpty();
    result.mainWords = engine.wordsInMainText(first, after, current);
    // The whole book is shown at a later turn. It does this work now, on the
    // background capture that follows its preparation. Only a capture that
    // can stop for the reader does it: a turn must not walk the whole book.
    if (engine.partOfBook() && current)
        engine.prepareWholeBookText(first, after, current);
    result.state["main_text_first"] = firstPage;
    result.state["main_text_last"] = lastPage;
    result.chapterTicks = wholeBookTicks(engine, first, after, deferred, current);
    if (fraction >= 0) {
        result.chapterPageCount = engine.chapterPageCount(current);
        result.state["book_fraction"] = fraction;
        result.state["whole_book_failed"] = engine.fullDocumentFailed();
        result.state["whole_book_ready"] = wholeBookReady;
        result.state["slice_start"] = engine.pageStart(0);
        result.state["rough_page"] = rough.page;
        result.state["rough_pages"] = rough.pages;
        result.state["rough_item_page"] = rough.itemPage;
        result.state["rough_item_pages"] = rough.itemPages;
        result.state["rough_pages_estimated"] = rough.pagesEstimated;
        result.state["rough_item_pages_estimated"] = rough.itemPagesEstimated;
    }
}

namespace {
// Counts one neighbour job from the moment it is queued until it ends.
class NeighbourJob
{
public:
    explicit NeighbourJob(std::shared_ptr<std::atomic_int> count) : count(std::move(count))
    {
        ++*this->count;
    }

    ~NeighbourJob() { --*count; }

    NeighbourJob(const NeighbourJob &) = delete;
    NeighbourJob &operator=(const NeighbourJob &) = delete;

private:
    std::shared_ptr<std::atomic_int> count;
};

// One span for cancellable idle work, including early returns. Only diagnostic
// counters are sampled here; no storage or GUI access occurs on the engine worker.
class BackgroundDiagnostic
{
public:
    BackgroundDiagnostic(const char *work, Engine &engine, const std::function<bool()> &current)
        : work(work), engine(engine), current(current)
    {
        if (!diagnosticsActive())
            return;
        static std::atomic<quint64> sequence{ 0 };
        id = ++sequence;
        timer.start();
        diagnostic("engine-work-start",
                   { { "work", QString::fromLatin1(work) }, { "work_id", double(id) } }, false);
    }

    ~BackgroundDiagnostic()
    {
        if (!id)
            return;
        diagnostic("engine-work-end",
                   { { "work", QString::fromLatin1(work) },
                     { "work_id", double(id) },
                     { "elapsed_ms", timer.nsecsElapsed() / 1e6 },
                     { "completed", !current || current() },
                     { "cached_pages", engine.cachedPages() },
                     { "book_fraction", engine.bookFraction() },
                     { "loaded_pages", engine.pages() },
                     { "resources", engine.resourceStats() } },
                   false);
    }

private:
    const char *work;
    Engine &engine;
    const std::function<bool()> current;
    quint64 id = 0;
    QElapsedTimer timer;
};

// Draws the pages beside the current one, so the next turn finds its image in
// the cache. `direction` is the turn that led here; the page further that way
// is the likelier next one and goes first. Stops when `current` reports a newer
// request, because that request's page matters more than a page nobody asked for.
void prepareNeighbours(Engine &engine, int direction, const std::function<bool()> &current)
{
    BackgroundDiagnostic diagnostic("Neighbour pages and chapters", engine, current);
    EngineSlowdownScope slowdown(true, [&current] { return current && !current(); });
    const auto pages = [&] {
        for (const int step : { direction < 0 ? -1 : 1, direction < 0 ? 1 : -1 }) {
            if (current && !current())
                return;
            engineActivity().checkpoint();
            const int target = engine.turnTarget(engine.page(), step);
            if (target == engine.page())
                continue;
            engine.image(target);
            engine.prepareDamage(engine.page(), target);
        }
    };
    // The next tap most likely turns one page: that page comes first. The
    // work ahead takes longer, and it can replace the layout, which drops
    // the prepared pages. They are then prepared again.
    pages();
    if (current && !current())
        return;
    engine.prepareAhead(current);
    pages();
}

void capturePageCoordinates(QJsonObject &state, Engine &engine)
{
    state["page"] = engine.page();
    state["pages"] = engine.pages();
    state["next_page"] = engine.turnTarget(engine.page(), 1);
    state["continues_before"] = engine.continuesBefore();
    state["continues_after"] = engine.continuesAfter();
    if (engine.partOfBook())
        state["slice_start"] = engine.pageStart(0);
}

QString blazeAnchor(Engine &engine, const QString &position, const QByteArray &fingerprint)
{
    if (!position.startsWith('{'))
        return position;
    const auto location = sourcePositionFromToken(position, fingerprint);
    Restoration quality = Restoration::Unresolved;
    auto anchor = location.valid() ? engine.positionOf(location, &quality) : QString();
    if (quality == Restoration::Exact)
        return anchor;
    if (!location.valid())
        return {};
    // A source endpoint may be in an unloaded chapter. Resolve it through
    // the existing window loader, then restore the displayed source anchor
    // before any geometry or checkpoint query can observe this worker.
    const auto original = engine.position();
    if (engine.goToLocation(location, &quality))
        anchor = engine.positionOf(location, &quality);
    const bool restored = engine.position() == original || engine.goTo(original);
    engine.releaseRetired();
    return restored && quality == Restoration::Exact ? anchor : QString();
}

ReaderMarkupFrame captureFrameMarkup(Engine &engine, const ReaderMarkupRequest &request,
                                     quint64 generation, qint64 imageKey)
{
    ReaderMarkupFrame result;
    result.request = request;
    result.generation = generation;
    result.imageKey = imageKey;
    if (request.saved.isEmpty() && request.draftStart.isEmpty()) {
        return result;
    }
    QVector<QPair<QString, QString>> ranges;
    ranges.reserve(request.saved.size());
    for (const auto &range : request.saved) {
        ranges.append(qMakePair(blazeAnchor(engine, range.start, request.sourceFingerprint),
                                blazeAnchor(engine, range.end, request.sourceFingerprint)));
    }
    const auto draftStart = blazeAnchor(engine, request.draftStart, request.sourceFingerprint);
    const auto draftEnd = blazeAnchor(engine, request.draftEnd, request.sourceFingerprint);
    // Only intersecting source ranges reach segment or caret geometry. A book
    // with marks elsewhere keeps the unmarked destination's geometry fast path.
    const auto visible = engine.visibleRanges(ranges);
    int remaining = 65536;
    // A moving draft does not change the saved-range index. Give its geometry
    // the budget first so overlapping saved marks cannot hide the selection.
    if (!draftStart.isEmpty() && !draftEnd.isEmpty() && engine.rangeVisible(draftStart, draftEnd)) {
        engineActivity().checkpoint();
        ++result.resolvedRanges;
        result.draft = engine.annotationGeometry(draftStart, draftEnd);
        if (result.draft.rectangles.size() > remaining) {
            result.draft.rectangles.resize(remaining);
        }
        remaining -= result.draft.rectangles.size();
    }
    for (const int index : visible) {
        engineActivity().checkpoint();
        if (remaining <= 0) {
            break;
        }
        ++result.resolvedRanges;
        const auto &range = request.saved[index];
        auto rectangles = engine.rangeRects(ranges[index].first, ranges[index].second);
        if (rectangles.size() > remaining) {
            rectangles.resize(remaining);
        }
        remaining -= rectangles.size();
        result.saved.append({ std::move(rectangles), range.color, range.style });
    }
    return result;
}

} // namespace

void ReaderSession::notifySettled(QPointer<ReaderSession> guard,
                                  const std::shared_ptr<SourceLease> &lease)
{
    kobalt::qt::invoke(
            qApp,
            [guard, lease] {
                if (guard && guard->lease_ == lease && lease && !lease->revoked() && guard->settled)
                    guard->settled();
            },
            Qt::QueuedConnection);
}

// Capture the chapter and book labels on the engine worker. The GUI can apply
// them without changing the displayed page.
bool ReaderSession::publishPageEstimate(Engine &engine, const std::function<bool()> &wanted,
                                        QPointer<ReaderSession> guard, quint64 job,
                                        const std::shared_ptr<SourceLease> &lease)
{
    {
        DiagnosticOperation words("page-estimate-words", [&wanted] { return !wanted(); });
        engine.wordCounts(wanted);
    }
    if (!wanted())
        return false;
    ReaderFrame estimate;
    {
        DiagnosticOperation chapters("page-estimate-chapters", [&wanted] { return !wanted(); });
        captureChapters(estimate, engine, wanted);
    }
    if (!wanted())
        return false;
    estimate.state["page_estimate"] = engine.state().value("page_estimate");
    if (engine.partOfBook())
        estimate.state["whole_book_failed"] = engine.fullDocumentFailed();
    kobalt::qt::invoke(
            qApp,
            [guard, job, lease, estimate] {
                if (!guard || guard->running || guard->revision != job || guard->lease_ != lease
                    || !lease || lease->revoked())
                    return;
                auto &frame = guard->frame;
                const bool wasCounting = guard->paginationPending();
                const bool newBookPages = frame.state.value("columns").toInt() == 2
                        && estimate.state.value("whole_book_ready").toBool()
                        && !frame.state.value("whole_book_ready").toBool();
                const int shownCounts = [&frame] {
                    if (frame.state.value("rough_pages").toInt() <= 0
                        || frame.state.value("rough_item_pages").toInt() <= 0)
                        return 0;
                    return frame.state.value("rough_pages_estimated").toBool()
                                    || frame.state.value("rough_item_pages_estimated").toBool()
                            ? 1
                            : 2;
                }();
                // Most rounds of a long measurement change nothing that the
                // reader shows. Those do not refresh it. The record of the
                // estimate goes with the next save.
                // Ticks come once, from the prepared whole book: show them then.
                const bool newTicks = frame.chapterTicks != estimate.chapterTicks;
                const bool newChapterPaging =
                        frame.chapterPageCount.paging != estimate.chapterPageCount.paging;
                const bool mainPagePrecisionChanged =
                        frame.mainTextPagesEstimated != estimate.mainTextPagesEstimated;
                bool changed = mainPagePrecisionChanged || frame.chapters != estimate.chapters
                        || newTicks || newChapterPaging
                        || frame.chapterGraph != estimate.chapterGraph
                        || frame.totalWords != estimate.totalWords
                        || frame.mainWords != estimate.mainWords
                        || frame.contentsSelection != estimate.contentsSelection
                        || frame.graphSelection != estimate.graphSelection;
                for (auto it = estimate.state.begin(); it != estimate.state.end(); ++it) {
                    changed = changed
                            || (it.key() != QLatin1String("page_estimate")
                                && frame.state.value(it.key()) != it.value());
                    frame.state[it.key()] = it.value();
                }
                frame.chapters = estimate.chapters;
                frame.chapterTicks = estimate.chapterTicks;
                frame.chapterPageCount = estimate.chapterPageCount;
                frame.chapterGraph = estimate.chapterGraph;
                frame.totalWords = estimate.totalWords;
                frame.mainWords = estimate.mainWords;
                frame.mainTextPagesEstimated = estimate.mainTextPagesEstimated;
                frame.contentsSelection = estimate.contentsSelection;
                frame.graphSelection = estimate.graphSelection;
                // Refresh for the first count, the exact count, or new spread labels.
                // Intermediate estimates wait for the next page turn.
                const auto counts = [](const QJsonObject &state) {
                    if (state.value("rough_pages").toInt() <= 0
                        || state.value("rough_item_pages").toInt() <= 0)
                        return 0;
                    return state.value("rough_pages_estimated").toBool()
                                    || state.value("rough_item_pages_estimated").toBool()
                            ? 1
                            : 2;
                };
                const int after = counts(frame.state);
                const bool step = after > shownCounts;
                if (estimate.state.value("whole_book_ready").toBool())
                    guard->showFullDocument(job);
                // Saved locations can move to another spread even if both totals are the same.
                if (changed
                    && (shownCounts == 0 || step || newBookPages || newTicks || newChapterPaging
                        || mainPagePrecisionChanged || wasCounting != guard->paginationPending())
                    && guard->updated)
                    guard->updated();
            },
            Qt::QueuedConnection);
    return true;
}

// Publish background estimates without drawing the page again.
void ReaderSession::refinePageEstimate(std::shared_ptr<Engine> engine,
                                       const std::function<bool()> &current,
                                       QPointer<ReaderSession> guard, quint64 job,
                                       const std::shared_ptr<SourceLease> &lease, quint64 requests,
                                       const std::shared_ptr<BackgroundWork> &background)
{
    const std::function<bool()> wanted = [current, requests] {
        return current() && engineWorkRequests() == requests;
    };
    // A new engine request can be a preview of this same book, so it does
    // not necessarily change the session revision. Resume behind that work.
    const auto resumeAfterWork = [background, engine, current, guard, job, lease] {
        kobalt::qt::invoke(
                qApp,
                [background, engine, current, guard, job, lease] {
                    if (!guard || !current() || !lease || lease->revoked())
                        return;
                    const quint64 queued = engineWorkRequests();
                    kobalt::qt::invoke(
                            engineWorkerForIdle(),
                            [background, engine, current, guard, job, lease, queued] {
                                if (!current() || !lease || lease->revoked())
                                    return;
                                EngineJob activity;
                                refinePageEstimate(engine, current, guard, job, lease, queued,
                                                   background);
                            },
                            Qt::QueuedConnection);
                },
                Qt::QueuedConnection);
    };
    enum class Publish { Done, Gone, Interrupted };
    const auto publish = [&]() -> Publish {
        if (publishPageEstimate(*engine, wanted, guard, job, lease))
            return Publish::Done;
        return current() ? Publish::Interrupted : Publish::Gone;
    };
    if (engine->bookFraction() < 0) {
        // The whole book is shown. Its parsed-book cache is written in short
        // steps while nothing else needs the engine, so that closing the book
        // has little left to write and a crash keeps the parse.
        static constexpr int cacheStepMilliseconds = 20;
        while (wanted()) {
            engineActivity().checkpoint();
            if (engine->saveDocumentCacheStep(cacheStepMilliseconds)) {
                notifySettled(guard, lease);
                return;
            }
        }
        if (current())
            resumeAfterWork();
        return;
    }
    BackgroundDiagnostic diagnostic("Page estimates", *engine, wanted);
    const auto measure = [&] {
        bool left = false;
        for (int step = 0; step < 32 && wanted(); ++step) {
            engineActivity().checkpoint();
            left = engine->refinePageEstimate(wanted);
            if (!left)
                break;
        }
        return left;
    };
    // Hybrid rendering: the whole book is built beside the chapter. A page
    // turn stops the try, and the next quiet moment starts again. Before
    // the user reads, only a book that is in the parsed-book cache is
    // worth the work: it needs no parsing. It comes before the measuring:
    // it has the real pages. Without a cache file the try ends at once.
    const bool reading = background->count.load();
    // The page estimate does not wait for the whole book: a build from the
    // cache goes first only once the estimate has every spine item.
    const bool cacheFirst =
            !reading && renderingMode::countsInBackground() && engine->progress->estimateComplete();
    bool more = cacheFirst ? false : measure();
    if (!current())
        return;
    if (!wanted()) {
        resumeAfterWork();
        return;
    }
    // The start of a build reads and parses the package of the book before
    // it reaches its first chapter. It waits for a quiet moment, so that it
    // does not meet a page turn. A build that has started goes on in every
    // idle moment: it pauses within milliseconds.
    const qint64 quiet = renderingMode::buildQuietMilliseconds() - engineWorkQuietMilliseconds();
    const bool wait = reading && quiet > 0 && !engine->fullDocumentStarted();
    // The round that finishes the count is shown before the build starts.
    // So are the counts that an earlier session saved, before a build from
    // the parsed-book cache. A started build returns before the publication
    // below, and can take minutes.
    bool published = false;
    if (!more && !engine->fullDocumentStarted()) {
        switch (publish()) {
        case Publish::Gone:
            return;
        case Publish::Interrupted:
            resumeAfterWork();
            return;
        case Publish::Done:
            published = true;
            break;
        }
    }
    if (!more && !wait && (reading || renderingMode::countsInBackground())) {
        BackgroundDiagnostic diagnostic("Full document", *engine, current);
        // The build can run for minutes. It parks as soon as anyone queues
        // work for the engine, not only for a page turn, and goes on after
        // that work.
        const auto full = engine->prepareFullDocument(wanted, !reading);
        if (!current())
            return;
        if (full == Engine::FullDocument::Stopped) {
            // Go on after the work that parked the build. That work is
            // announced a moment before it is queued, so queueing the next
            // step from here could put it in front. The main thread queues
            // it instead: it gets to this only after the code that
            // announced the work has queued it.
            resumeAfterWork();
            return;
        }
        if (full == Engine::FullDocument::Ready) {
            // The whole book has its pages: the page fields can show the
            // exact count before the next turn adopts the whole book.
            const auto publication = publish();
            if (publication == Publish::Interrupted)
                resumeAfterWork();
            if (publication != Publish::Done)
                return;
            // The turn that shows the whole book would draw its page and
            // find its place in the contents. Idle time does that now, in
            // steps that stop when other work waits. The turn does the rest.
            // Only restart if the engine actually saw the pause. Keep this attempt
            // stopped if the GUI has already resumed and queued its replacement.
            bool paused = false;
            const auto prepareWanted = [&] {
                if (!paused) {
                    auto state = background->hybridTurn.load(std::memory_order_relaxed);
                    if (state == HybridTurnPreparation::Paused)
                        paused = background->hybridTurn.compare_exchange_strong(
                                state, HybridTurnPreparation::Deferred, std::memory_order_relaxed);
                    paused = paused || state == HybridTurnPreparation::Deferred;
                }
                return !paused && wanted();
            };
            if (prepareWanted()) {
                BackgroundDiagnostic diagnostic("Whole-book turn", *engine, prepareWanted);
                EngineSlowdownScope slowdown(true, [&] { return !prepareWanted(); });
                engineActivity().checkpoint();
                engine->prepareFullDocumentTurn(prepareWanted);
            }
            if (!paused && current() && !wanted())
                resumeAfterWork();
            return;
        }
    }
    if (cacheFirst) {
        more = measure();
        // The counts may have changed since the publication before the build.
        published = false;
        if (!current())
            return;
        if (!wanted()) {
            resumeAfterWork();
            return;
        }
    }
    if (!published) {
        switch (publish()) {
        case Publish::Gone:
            return;
        case Publish::Interrupted:
            resumeAfterWork();
            return;
        case Publish::Done:
            break;
        }
    }
    if (!more && wait) {
        kobalt::qt::invoke(
                qApp,
                [background, engine, current, guard, job, lease, quiet] {
                    if (!guard || !current() || !lease || lease->revoked())
                        return;
                    kobalt::qt::later(
                            int(quiet) + 1, guard.data(),
                            [background, engine, current, guard, job, lease] {
                                if (!guard || !current() || !lease || lease->revoked())
                                    return;
                                const quint64 queued = engineWorkRequests();
                                kobalt::qt::invoke(
                                        engineWorkerForIdle(),
                                        [background, engine, current, guard, job, lease, queued] {
                                            if (!current() || !lease || lease->revoked())
                                                return;
                                            EngineJob activity;
                                            refinePageEstimate(engine, current, guard, job, lease,
                                                               queued, background);
                                        },
                                        Qt::QueuedConnection);
                            });
                },
                Qt::QueuedConnection);
    }
    if (!more && !wait)
        notifySettled(guard, lease);
    if (more) {
        const quint64 queued = engineWorkRequests();
        kobalt::qt::invoke(
                engineWorker(),
                [background, engine, current, guard, job, lease, queued] {
                    if (!current() || !lease || lease->revoked())
                        return;
                    EngineJob activity;
                    refinePageEstimate(engine, current, guard, job, lease, queued, background);
                },
                Qt::QueuedConnection);
    }
}

// `neighbours` is false when the caller hands the frame to the screen first
// and prepares the neighbour pages afterwards.
ReaderFrame capture(Engine &engine, const PositionCodec &positions, bool neighbours,
                    const ReaderMarkupRequest &markup, quint64 markupGeneration, bool printed,
                    QJsonObject *times)
{
    engineActivity().checkpoint();
    QElapsedTimer step;
    step.start();
    const auto took = [&](const char *name) {
        if (times)
            (*times)[QLatin1String(name)] = step.nsecsElapsed() / 1e6;
        step.start();
    };
    ReaderFrame result;
    result.image = engine.image(engine.page());
    result.formattingWarning = pageFormattingWarning(result.image);
    took("image_ms");
    result.markup = captureFrameMarkup(engine, markup, markupGeneration, result.image.cacheKey());
    took("markup_ms");
    result.links = engine.pageLinks();
    took("links_ms");
    result.state = engine.state();
    engine.locationOf(result.state.value("position").toString(), &result.sourceLocation);
    took("state_ms");
    result.nativePosition = engine.platformPosition(positions, &result.nativePositionError);
    took("position_ms");
    captureChapters(result, engine);
    took("chapters_ms");
    result.pageStart = engine.pageStart(engine.page());
    if (printed && !result.printedPages.isEmpty()) {
        result.printedPage = engine.printedPageLabel(result.pageStart);
        const auto position = result.state.value("position").toString();
        result.printedPosition = position == result.pageStart ? result.printedPage
                                                              : engine.printedPageLabel(position);
    }
    capturePageCoordinates(result.state, engine);
    if (result.formattingWarning)
        diagnostic("page-formatting-warning",
                   { { "page", engine.page() }, { "position", result.state.value("position") } });

    // The header can show it. The engine measured it while it loaded.
    if (const qint64 loadMs = engine.chapterLoadMilliseconds(); loadMs >= 0)
        result.state["chapter_load_ms"] = double(loadMs);
    result.state["text_font_face"] = engine.textFontFace();
    result.state["embedded_font_count"] = engine.embeddedFontCount();
    result.title = engine.title();
    result.fonts = engine.fontFaces();
    result.fontCatalog = engine.fontCatalog();
    engineActivity().checkpoint();
    if (neighbours) {
        prepareNeighbours(engine, 1, {});
        capturePageCoordinates(result.state, engine);
        engineActivity().checkpoint();
    }
    result.state["cached_pages"] = engine.cachedPages();
    result.resources = engine.resourceStats();
    result.error = engine.resourceError();
    return result;
}

namespace {
std::shared_ptr<Engine> sessionEngine(const EngineFontInputs &fonts)
{
    const auto worker = engineWorkerState();
    return std::shared_ptr<Engine>(createEngine(fonts).release(), [worker](Engine *value) {
        // Session owners live on the GUI thread; queued jobs own the other
        // references. After the GUI has joined the worker, it can destroy a
        // retained document directly without touching either deleted Qt object.
        // While the worker runs, release stays on that thread. Owning the
        // queued value also releases it if shutdown discards the pending call.
        if (worker->stopped.load() || QThread::currentThread() == worker->thread) {
            DocumentDeleter{}(value);
            return;
        }
        auto release = std::make_shared<std::unique_ptr<Engine, DocumentDeleter>>(value);
        kobalt::qt::invoke(worker->object, [release] { release->reset(); }, Qt::QueuedConnection);
    });
}
} // namespace

ReaderSession::ReaderSession(EngineFontInputs fonts, QString placeholderFamily)
    : fonts_(std::move(fonts)),
      placeholderFamily_(std::move(placeholderFamily)),
      engine_(sessionEngine(fonts_))
{
}

ReaderSession::ReaderSession(std::shared_ptr<Engine> retainedEngine, QString placeholderFamily)
    : fonts_(retainedEngine->fontInputs()),
      placeholderFamily_(std::move(placeholderFamily)),
      engine_(std::move(retainedEngine))
{
}

std::unique_ptr<ReaderSession> ReaderSession::retained()
{
    if (usesWebKit()) {
        cancelSource();
        return {};
    }
    if (running || !openingResult_.ready() || !frame.error.isEmpty() || fingerprint.isEmpty())
        return {};
    // Stop background image work before queuing eviction. The existing close
    // barrier drains this job before it releases Nickel's publication service.
    retiring = true;
    ++revision;
    newest->store(revision);
    cancelSearch();
    frame.image = {};
    frame.markup = {};
    frame.damage = {};
    frame.damageFrom = 0;
    frame.state["cached_pages"] = 0;
    frame.resources["allocated_bytes"] = 0;
    frame.resources["pending_images"] = 0;
    frame.resources["ready_images"] = 0;
    auto retained = std::unique_ptr<ReaderSession>(new ReaderSession(engine_, placeholderFamily_));
    retained->frame = frame;
    retained->documentAuthor = documentAuthor;
    retained->documentCover = documentCover;
    retained->frame.turnDirection = 0;
    retained->fingerprint = fingerprint;
    retained->syncDigest_ = syncDigest_;
    retained->syncFilenameDigest_ = syncFilenameDigest_;
    retained->syncFilename_ = syncFilename_;
    retained->desired = desired;
    retained->desiredChapterMode = desiredChapterMode;
    retained->temporaryAppearance = temporaryAppearance;
    retained->originalAppearance = originalAppearance;
    retained->desiredSize = desiredSize;
    retained->lease_ = lease_;
    retained->identity_ = identity_;
    retained->positions_ = positions_;
    cancelSource();
    const auto engine = engine_;
    kobalt::qt::invoke(
            engineWorker(),
            [engine] {
                EngineJob activity;
                engine->releaseRetired();
                engine->releaseImages();
                diagnostic("retained-images-released",
                           { { "cached_pages", engine->cachedPages() },
                             { "resource_cache", engine->resourceStats() } });
                // Keep the parsed book and its pages for the next opening. The reader
                // has closed, so this write delays no page.
                QElapsedTimer timer;
                timer.start();
                const bool saved = engine->saveDocumentCache();
                diagnostic("document-cache-save",
                           { { "saved", saved }, { "elapsed_ms", double(timer.elapsed()) } });
            },
            Qt::QueuedConnection);
    return retained;
}

void ReaderSession::evictDocumentCache(bool allBooks, const QString &documentCache,
                                       const QString &previews)
{
    retiring = true;
    ++revision;
    newest->store(revision);
    cancelSearch();
    cancelSource();
    const auto engine = engine_;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, allBooks, documentCache, previews] {
                EngineJob activity;
                mainthread::blocking("document-cache-evict");
                bool removed = engine->removeDocumentCache(allBooks);
                // A book that opened without the cache has no folder of its own.
                if (allBooks && !removed && !documentCache.isEmpty()) {
                    const QFileInfo folder(documentCache);
                    removed = folder.isSymLink() ? QFile::remove(documentCache)
                                                 : QDir(documentCache).removeRecursively();
                }
                const bool tiles =
                        !allBooks || previews.isEmpty() || storage::removePreviewFiles(previews);
                diagnostic("document-cache-evicted",
                           { { "all_books", allBooks },
                             { "removed", removed },
                             { "previews_removed", tiles } },
                           DiagnosticSeverity::Warning);
            },
            Qt::QueuedConnection);
}

void ReaderSession::cancelSource()
{
    interop_.reset();
    if (usesWebKit())
        engine_ = sessionEngine(fonts_);
    layoutReady_ = false;
    newestLayout->fetch_add(1);
    cancelSearch();
    cancelPagePreview();
    cancelPendingTurn();
    if (lease_)
        lease_->cancel();
#ifdef KOBALT_WITH_WEBKIT
    closeWebKit();
#endif
    clearRenderProgress();
}

void ReaderSession::revokeSource()
{
    interop_.reset();
    if (usesWebKit())
        engine_ = sessionEngine(fonts_);
    layoutReady_ = false;
    newestLayout->fetch_add(1);
    cancelSearch();
    cancelPagePreview();
    cancelPendingTurn();
    if (lease_)
        lease_->revoke();
#ifdef KOBALT_WITH_WEBKIT
    closeWebKit();
#endif
    clearRenderProgress();
}

void ReaderSession::drain(std::function<void()> finished)
{
    kobalt::qt::invoke(
            engineWorker(),
            [finished] {
                kobalt::qt::invoke(
                        qApp,
                        [finished] {
#ifdef KOBALT_WITH_WEBKIT
                            webkit::BookClient::drain(finished);
#else
                            finished();
#endif
                        },
                        Qt::QueuedConnection);
            },

            Qt::QueuedConnection);
}

void ReaderSession::open(OpenRequest request, std::function<void(OpeningResult)> finished,
                         OpeningProgress progress, std::function<void(QImage)> coverReady,
                         std::function<void()> reusing)
{
    const auto selection =
            renderingEngine::resolve(request.backend, std::move(request.webKitRenderer),
                                     QFile::decodeName(qgetenv("KOBALT_WPE_RENDERER")),
#ifdef KOBALT_WITH_WEBKIT
                                     true);
#else
                                     false);
#endif
    quietTurns_ = 0;
    background_->count.store(false);
    fullDocumentPending_ = false;
    deferredOpeningSource_ = {};
    interop_.reset();
    syncedPosition_.clear();
    syncedPositionError_.clear();
    syncedRender_ = 0;
    syncMappingPending_ = false;
    sourceImportFinished_ = {};
    restoringSourceImport_ = false;
    syncDigest_.clear();
    syncFilename_ = QFileInfo(request.syncFilename.isNull() ? request.path : request.syncFilename)
                            .fileName();
    syncFilenameDigest_ = kosync::filenameDigest(syncFilename_);
    if (ownsLease_)
        cancelSource();
    ++revision;
    // A retained Blaze document cannot supply WebKit's opening. Drop this
    // facade's cached document through its existing worker-owned deleter.
    if (selection.backend == renderingEngine::Backend::WebKit && !selection.unavailable
        && !fingerprint.isEmpty())
        engine_ = sessionEngine(fonts_);
    layoutReady_ = false;
    newestLayout->fetch_add(1);
    layoutClock_.start();
    layoutReadyMilliseconds_ = -1;
    ++layoutStarts_;
    // A preview session shares the engine's progress with the reader.
    if (!preview_)
        engine_->progress->reset();
    newest->store(revision);
    cancelSearch();
    lease_ = request.lease;
    ownsLease_ = true;
    positions_ = request.positions;
    const auto positions = positions_;
    const auto markup = markupRequest_;
    const auto markupGeneration = markupGeneration_;
    const auto lease = lease_;
    const auto path = std::move(request.path), identity = std::move(request.identity);
    const auto size = request.size;
    const bool restartAtStart = request.restartAtStart;
    auto saved = std::move(request.saved);
    temporaryAppearance = request.temporaryAppearance;
    auto original = request.originalAppearance;
    appearance::migrateLineSpacing(original);
    originalAppearance = appearance::SavedInput(original);
    const auto pinnedAppearance = temporaryAppearance;
    const auto appearanceDefaults = std::move(request.appearanceDefaults);
    const auto nativeLocation = std::move(request.platformLocation);
    const auto documentCachePath = std::move(request.documentCachePath);
    const auto userStyleSheetPath = std::move(request.userStyleSheetPath);
    const auto coverPath = std::move(request.coverImagePath);
    const auto factory = std::move(request.resources);
    running = true;
    retiring = false;
    loadingImage = false;
    preview_ = false;
    openingPreview_.reset();
    desiredChapterMode = -1;
    desiredSize = size;
    destination.clear();
    pageDelta = 0;
    pageTarget = -1;
    fractionTarget = -1;
    turning = false;
    pendingTurn = 0;
    QPointer<ReaderSession> guard(this);
    auto engine = engine_;
    // A failed open may still have inspected this archive and recorded its
    // fingerprint. It is not a retained readable document, even on this facade.
    const auto retainedHash = !usesWebKit() && openingResult_.ready() && frame.error.isEmpty()
                    && identity_ == identity
            ? fingerprint
            : QByteArray();
    const auto retainedSettings = frame.state;
    frame.formattingWarning = false;
    const auto systemFont = placeholderFamily_;
    const auto latest = newest;
    const auto job = revision;
    const auto notifyReuse = [guard, lease, job, reusing] {
        if (reusing)
            kobalt::qt::invoke(
                    qApp,
                    [guard, lease, job, reusing] {
                        if (guard && guard->revision == job && lease && !lease->revoked())
                            reusing();
                    },
                    Qt::QueuedConnection);
    };
    auto report = [guard, progress, lease, job](OpeningStage stage, int percent) {
        if (!progress)
            return;
        kobalt::qt::invoke(
                qApp,
                [guard, progress, stage, percent, lease, job] {
                    if (guard && guard->revision == job && lease && !lease->revoked())
                        progress(stage, percent);
                },
                Qt::QueuedConnection);
    };
    const auto current = [latest, job, lease] {
        return latest->load() == job && lease && !lease->revoked();
    };
    OpeningJob opening;
    opening.engine = engine;
    opening.fonts = fonts_;
    opening.path = path;
    opening.size = size;
    opening.saved = std::move(saved);
    opening.nativeLocation = nativeLocation;
    opening.lease = lease;
    opening.factory = factory;
    opening.positions = positions;
    opening.systemFont = systemFont;
    opening.documentCachePath = documentCachePath;
    opening.migrateKoboDocumentCache = request.migrateKoboDocumentCache;
    opening.userStyleSheetPath = userStyleSheetPath;
    opening.customPinsPath = request.customPinsPath;
    opening.dictionariesPath = request.dictionariesPath;
    opening.coverPath = coverPath;
    opening.pinnedAppearance = pinnedAppearance;
    opening.appearanceDefaults = appearanceDefaults;
    opening.restartAtStart = restartAtStart;
    opening.markup = markup;
    opening.markupGeneration = markupGeneration;
    opening.printed = usePublisherPageNumbers;
    opening.retainedHash = retainedHash;
    opening.retainedSettings = retainedSettings;
    opening.progress = report;
    opening.notifyReuse = notifyReuse;
    if (coverReady)
        opening.coverReady = [guard, lease, job, coverReady](QImage image) {
            kobalt::qt::invoke(
                    qApp,
                    [guard, lease, job, coverReady, image = std::move(image)]() mutable {
                        if (guard && guard->revision == job && !lease->revoked())
                            coverReady(std::move(image));
                    },
                    Qt::QueuedConnection);
        };
    opening.current = current;
    webKitPositionChanged_ = false;
    webKitFontChanged_ = false;
    webKitLineSpacingChanged_ = false;
    webKitFontFaceChanged_ = false;
    webKitWeightChanged_ = false;
    webKitOpticalSizeChanged_ = false;
    webKitAlignmentChanged_ = false;
    webKitHyphenationChanged_ = false;
    webKitMainMarksChanged_ = false;
#ifdef KOBALT_WITH_WEBKIT
    const auto renderer = selection.renderer;
    webKit_ = selection.backend == renderingEngine::Backend::WebKit;
#else
    webKit_ = false;
#endif
    kobalt::qt::invoke(
            engineWorker(),
            [guard, opening = std::move(opening), identity, finished, lease, job, selection
#ifdef KOBALT_WITH_WEBKIT
             ,
             renderer, progress
#endif
    ]() mutable {
                EngineJob activity;
                OpeningOutput output;
                if (selection.unavailable) {
                    output.outcome = OpeningResult::failed(OpeningFailureKind::HostUnavailable,
                                                           "error.webkit_unavailable");
                } else {
#ifdef KOBALT_WITH_WEBKIT
                    output = renderer.isEmpty() ? runOpening(opening) : runWebKitOpening(opening);
#else
                    output = runOpening(opening);
#endif
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, output = std::move(output), identity, finished, lease, job
#ifdef KOBALT_WITH_WEBKIT
                         ,
                         renderer, progress
#endif
                ]() mutable {
#ifdef KOBALT_WITH_WEBKIT
                            if (output.webSource.resources && guard && lease && !lease->revoked()
                                && guard->revision == job && guard->lease_ == lease) {
                                guard->interop_ = output.interop;
                                guard->openWebKit(renderer, std::move(output), identity, finished,
                                                  progress);
                                return;
                            }
                            if (output.webSource.resources)
                                webkit::BookClient::releaseSource(std::move(output.webSource));
#endif
                            if (!guard)
                                return;
                            guard->completeOpening(std::move(output), identity, finished, lease,
                                                   job);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

appearance::Patch ReaderSession::OpeningPreview::fontEdit() const
{
    const int choice = fontChoice.load();
    if (choice > 0)
        return appearance::Patch(qt::object({ { "font_pixels", choice } }));
    if (choice < 0)
        return appearance::Patch(qt::object({ { "font_face", faces.at(-1 - choice) } }));
    return {};
}

void ReaderSession::completeOpening(OpeningOutput output, const QString &identity,
                                    std::function<void(OpeningResult)> finished,
                                    const std::shared_ptr<SourceLease> &lease, quint64 job)
{
    QPointer<ReaderSession> guard(this);
    if (revision == job && lease_ == lease && lease && !lease->revoked() && output.outcome.ready())
        markupRequest_.sourceFingerprint = output.digest;
    completeFrameMarkup(
            std::move(output.frame), job, lease,
            [guard, outcome = output.outcome, digest = output.digest,
             syncDigest = output.syncDigest, identity, savedMatches = output.savedMatches, finished,
             lease, job, deferredSource = std::move(output.deferredSource),
             customPins = std::move(output.customPins)](ReaderFrame result) mutable {
                if (!guard || guard->revision != job || guard->lease_ != lease)
                    return;
                if (!lease || lease->revoked()) {
                    result = {};
                    const auto kind = lease && lease->end() == SourceLease::End::Revoked
                            ? OpeningFailureKind::Revoked
                            : OpeningFailureKind::Cancelled;
                    outcome =
                            OpeningResult::failed(kind, strings::key("error.opening_interrupted"));
                }
                guard->documentAuthor = result.author;
                guard->documentCover = result.cover;
                guard->running = false;
                guard->frame = result;
                guard->openingResult_ = outcome;
                guard->deferredOpeningSource_ = outcome.ready() ? deferredSource : Location{};
                guard->layoutReady_ = outcome.ready();
                guard->customPins_ = outcome.ready() ? customPins : storage::CustomPins();
                guard->desired = result.state;
                guard->fingerprint = digest;
                guard->syncDigest_ = outcome.ready() ? syncDigest : QByteArray();
                if (!outcome.ready()) {
                    guard->syncFilenameDigest_.clear();
                    guard->syncFilename_.clear();
                }
                guard->savedMatched = savedMatches;
                guard->identity_ = identity;
                finished(outcome);
                if (guard) {
#ifdef KOBALT_WITH_WEBKIT
                    if (guard->usesWebKit())
                        guard->refreshWebKitMainRange();
                    if (guard->usesWebKit())
                        guard->refreshWebKitPrintedPage();
                    if (guard->usesWebKit())
                        guard->refreshWebKitChapters();
#endif
                    guard->startPendingSearch();
                    // Let the opening callback queue presentation before idle rendering.
                    guard->resumeIdleWork(1, job);
                }
            });
}

#ifdef KOBALT_WITH_WEBKIT
namespace {
QMargins webKitMargins(const QJsonObject &state)
{
    const int horizontal = state.value("margin_pixels").toInt();
    return { horizontal,
             state.value("top_margin_pixels").toInt(defaultVerticalMarginPixels(horizontal)),
             horizontal,
             state.value("bottom_margin_pixels").toInt(defaultVerticalMarginPixels(horizontal)) };
}

int webKitColumns(const QJsonObject &state, QSize body)
{
    return state.value("two_columns_landscape").toBool() ? (body.width() > body.height() ? 2 : 1)
                                                         : state.value("columns").toInt(1);
}

int webKitGap(const QJsonObject &state, int fontPixels, int columns)
{
    return columns == 2
            ? qRound(fontPixels
                     * state.value("column_spacing_percent").toInt(defaultColumnSpacingPercent)
                     / 100.0)
            : 0;
}

std::string webKitFontFamily(const QString &requested, const QString &defaultFamily,
                             const QVector<ReadingFont> &catalog)
{
    if (requested.isEmpty())
        return {};
    const auto key = fontFamilyKey(requested);
    const auto defaultKey = fontFamilyKey(defaultFamily);
    const auto bundledKey = fontFamilyKey(defaultFontFace);
    std::string fallback, bundled;
    for (const auto &font : catalog) {
        if (font.family.size() > 512)
            continue;
        const auto family = font.family.toStdString();
        if (!retained::Appearance::validFontFamily(family))
            continue;
        const auto candidate = fontFamilyKey(font.family);
        if (candidate == key)
            return family;
        if (candidate == defaultKey)
            fallback = family;
        if (candidate == bundledKey)
            bundled = family;
    }
    return fallback.empty() ? bundled : fallback;
}

QString webKitSelectedFamily(const QJsonObject &state, const QVector<ReadingFont> &catalog)
{
    return QString::fromStdString(
            webKitFontFamily(state.value("font_face").toString(),
                             state.value("default_font_face").toString(defaultFontFace), catalog));
}

FontWeightAxis webKitWeightAxis(const QVector<ReadingFont> &catalog, const QString &family)
{
    const auto axis = fontWeightAxis(catalog, family);
    return axis.minimum >= 1 && axis.maximum <= 1000 ? axis : FontWeightAxis{};
}

FontOpticalSizeAxis webKitOpticalAxis(const QVector<ReadingFont> &catalog, const QString &family)
{
    const auto axis = fontOpticalSizeAxis(catalog, family);
    return axis.minimum >= 1 && axis.maximum <= 65535 && axis.defaultValue > 0
            ? axis
            : FontOpticalSizeAxis{};
}

retained::Alignment webKitAlignment(const QString &value)
{
    if (value == "left")
        return retained::Alignment::Left;
    if (value == "justify")
        return retained::Alignment::Justify;
    if (value == "center")
        return retained::Alignment::Center;
    if (value == "right")
        return retained::Alignment::Right;
    return retained::Alignment::Publisher;
}

retained::Appearance webKitAppearance(const QJsonObject &state, QSize body,
                                      const QVector<ReadingFont> &catalog)
{
    const auto pixels = state.value("font_pixels").toInt(18);
    const auto columns = webKitColumns(state, body);
    retained::Appearance result{
        unsigned(pixels), unsigned(columns), unsigned(webKitGap(state, pixels, columns)),
        uint16_t(state.value("line_spacing").toInt(defaultLineSpacing)),
        webKitFontFamily(state.value("font_face").toString(),
                         state.value("default_font_face").toString(defaultFontFace), catalog)
    };
    const auto family = QString::fromStdString(result.fontFamily);
    result.alignment = webKitAlignment(state.value("text_alignment").toString("left"));
    result.paragraphSpacing =
            int16_t(appearance::paragraphSpacing(state.value("paragraph_spacing")));
    result.paragraphIndent = int16_t(appearance::paragraphIndent(state.value("paragraph_indent")));
    result.wordSpacing = uint8_t(state.value("word_spacing").toInt(100));
    const auto widows = state.value("widows_orphans").toString();
    result.widowsOrphans = widows == "avoid" ? retained::WidowsOrphans::Avoid
            : widows == "allow"              ? retained::WidowsOrphans::Allow
                                             : retained::WidowsOrphans::Publisher;
    const auto weight = webKitWeightAxis(catalog, family);
    const auto hyphenation = state.value("hyphenation").toString("off");
    result.hyphenation = hyphenation == "on" ? retained::Hyphenation::On
            : hyphenation == "auto"          ? retained::Hyphenation::Publisher
                                             : retained::Hyphenation::Off;
    result.darkMode = state.value("dark_mode").toBool();
    result.normalizePageMargins = state.value("normalize_page_margins").toBool(true);
    result.reduceChapterSpacing = state.value("reduce_chapter_spacing").toBool();
    result.normalizeTextColors = state.value("normalize_text_colors").toBool();
    result.normalizeLightWeights = state.value("normalize_light_weights").toBool();
    if (!family.isEmpty() && weight.available()) {
        result.fontWeight = uint16_t(
                qBound(weight.minimum, state.value("font_weight").toInt(defaultVariableFontWeight),
                       weight.maximum));
        result.normalWeight = uint16_t(qBound(weight.minimum, weight.defaultValue, weight.maximum));
        if (result.normalizeLightWeights)
            result.fontWeight = qMax(result.fontWeight, result.normalWeight);
    }
    const auto optical = webKitOpticalAxis(catalog, family);
    if (!family.isEmpty() && optical.available())
        result.opticalSize = uint16_t(
                normalizedOpticalSize(optical, state.value("font_optical_size").toDouble()));
    QString sans = "IBM Plex Sans";
    for (const auto &font : catalog)
        if (font.family == publisherSansFontFace)
            sans = font.family;
    const std::array<QString, 3> defaults{ QString(defaultFontFace), sans,
                                           QString(monospaceFontFace) };
    for (size_t i = 0; i < defaults.size(); ++i) {
        const auto requested = state.value(appearance::fallbackFontKeys[i]).toString();
        // Preserve native publisher defaults across the whole publication,
        // including spine items that do not use its admitted embedded fonts.
        if (i < 2 && requested.isEmpty() && state.value("wpe_embedded_fonts").toBool())
            continue;
        auto family = webKitFontFamily(requested.isEmpty() ? defaults[i] : requested, defaults[i],
                                       catalog);
        if (!family.empty())
            result.genericFamilies[i] = std::move(family);
    }
    return result;
}

void applyWebKitPage(ReaderFrame &frame, const webkit::Page &page, quint64 job, int delta,
                     const QByteArray &fingerprint, bool preview = false)
{
    frame.image = page.image;
    frame.content = page.content;
    frame.imageBodySize = page.viewport.body;
    frame.imageOrigin = page.viewport.content.topLeft();
    frame.imagePaper = page.appearance.darkMode ? Qt::black : Qt::white;
    frame.resources["renderer_pid"] = double(page.rendererPid);
    frame.resources["source_restoration"] = page.restoration == Restoration::Exact
            ? QStringLiteral("exact")
            : page.restoration == Restoration::Approximate ? QStringLiteral("approximate")
                                                           : QStringLiteral("unresolved");
    frame.state["columns"] = int(page.appearance.columns);
    frame.state["column_spacing"] = int(page.appearance.gap);
    frame.state["margin_pixels"] = page.viewport.content.left();
    frame.state["top_margin_pixels"] = page.viewport.content.top();
    frame.state["bottom_margin_pixels"] = page.viewport.body.height() - page.viewport.content.y()
            - page.viewport.content.height();
    frame.pageInfo = page.pages;
    frame.mainSourceProgress = {};
    frame.mainSourceFirst = frame.mainSourceAfter = {};
    frame.sourceReading = {};
    if (page.pages.bookPages.exact() && page.pages.bookPage.exact())
        frame.pageInfo.bookProgress = Query<double>::exact(
                pageProgressFraction(page.pages.bookPage.value(), page.pages.bookPages.value()),
                page.pages.bookPages.generation());
    frame.nativePosition.clear();
    frame.nativePositionError.clear();
    frame.sourceLocation = page.anchor;
    frame.links = page.links;
    frame.pageStart = sourcePositionToken(page.anchor, fingerprint);
    frame.printedPage.clear();
    frame.printedPosition.clear();
    frame.state["position"] = frame.pageStart;
    frame.markup = {};
    frame.renderId = job;
    frame.turnDirection = delta;
    frame.error.clear();
    const auto column = page.pages.chapterPage.value();
    const auto columns = page.pages.chapterPages.value();
    frame.state["font_pixels"] = int(page.appearance.fontPixels);
    frame.state["text_font_face"] = QString::fromStdString(page.appearance.fontFamily);
    frame.state["wpe_font_weight"] = int(page.appearance.fontWeight);
    frame.state["wpe_font_optical_size"] = int(page.appearance.opticalSize);
    frame.state["line_spacing"] = int(page.appearance.lineSpacing);
    frame.state["line_spacing_version"] = 1;
    frame.state["page"] = column;
    frame.state["pages"] = columns;
    frame.state["chapter_page"] = column + 1;
    frame.state["chapter_pages"] = columns;
    // Appearance previews keep the confirmed passage's source selection.
    // Only adoption of a reading frame starts a new source lookup.
    if (!preview) {
        frame.contentsSelection = {};
        frame.state["chapter_title"] = QString();
        frame.chapterSourceProgress = {};
        frame.chapterSpinePages = false;
    }
    // A measured spine item can contain several table-of-contents entries.
    frame.chapterPageCount = { frame.state.value("chapter_title").toString(), column + 1, columns };
    frame.state["continues_before"] = page.before;
    frame.state["continues_after"] = page.after;
    frame.state["next_page"] = column + 1 < columns ? column + 1 : column;
    diagnostic("wpe-frame",
               { { "render_id", double(job) },
                 { "column", column },
                 { "spine", page.spineIndex },
                 { "font_pixels", int(page.appearance.fontPixels) },
                 { "turn", delta } },
               false);
    if (page.requestId)
        diagnostic("frame-ready",
                   { { "render_id", double(job) },
                     { "page", column },
                     { "renderer_pid", double(page.rendererPid) },
                     { "wpe_request", double(page.requestId) } },
                   false);
}
} // namespace

void ReaderSession::openWebKit(const QString &renderer, OpeningOutput output,
                               const QString &identity, std::function<void(OpeningResult)> finished,
                               OpeningProgress progress)
{
    const auto size = desiredSize;
    QSize capacity = size;
    if (auto *screen = QGuiApplication::primaryScreen()) {
        const auto screenSize = screen->size();
        if (qint64(screenSize.width()) * screenSize.height() > qint64(size.width()) * size.height()
            && spike::validGeometry(screenSize.width(), screenSize.height(), spike::maxFrameBytes))
            capacity = screenSize;
    }
    const auto lease = lease_;
    const auto job = revision;
    const auto margins = webKitMargins(output.frame.state);
    const auto renderAppearance =
            webKitAppearance(output.frame.state, size, output.frame.fontCatalog);
    const bool hideNonlinear = output.frame.state.value("hide_nonlinear_fragments").toBool();
    webKitClient_ = new webkit::BookClient(renderer, std::move(output.webSource), capacity);
    const auto anchor = webKitClient_->contains(output.webStart) ? output.webStart : Location{};
    QPointer<ReaderSession> guard(this);
    webKitClient_->wordsChanged = [guard] {
        if (guard)
            guard->refreshWebKitWords();
    };
    pendingWebKitOpen_ = [guard, lease, job, identity, finished, progress,
                          output = std::move(output)](webkit::Page page) mutable {
        if (!guard || guard->revision != job || guard->lease_ != lease)
            return;
        if (lease->revoked() || !page.error.isEmpty() || page.image.isNull()) {
            output.outcome =
                    OpeningResult::failed(OpeningFailureKind::Io, "opening.wpe-render", page.error);
            output.frame = {};
            guard->closeWebKit();
        } else {
            guard->webKitClient_->accept(page);
            applyWebKitPage(output.frame, page, job, 0, output.digest);
            if (progress)
                progress(OpeningStage::Ready, 100);
        }
        if (guard && guard->revision == job && guard->lease_ == lease)
            guard->completeOpening(std::move(output), identity, finished, lease, job);
    };
    webKitClient_->render(
            size, renderAppearance, 0, newestLayout->load(),
            [guard, lease, job](webkit::Page page) {
                if (!guard || guard->revision != job || guard->lease_ != lease)
                    return;
                if (auto finish = std::exchange(guard->pendingWebKitOpen_, {}))
                    finish(std::move(page));
            },
            anchor, {}, false, margins, {}, hideNonlinear);
    if (progress && guard && guard->revision == job && guard->lease_ == lease
        && guard->pendingWebKitOpen_)
        progress(OpeningStage::Ready, 0);
}

namespace {
int markedWebKitChapter(const QVector<ChapterLink> &links, const QJsonObject &marks, bool start)
{
    const auto mark = marks.value(start ? "start" : "end").toObject();
    const int index = mark.value("index").toInt(-1);
    return index >= 0 && index < links.size() && !links[index].position.isEmpty()
                    && links[index].title == mark.value("title").toString()
            ? index
            : -1;
}
} // namespace

QString ReaderSession::webKitChapterBoundary(int index, bool after) const
{
    const auto &links = frame.chapters;
    if (!webKitClient_ || index < 0 || index >= links.size() || links[index].position.isEmpty())
        return {};
    const auto first = links[index].position;
    if (!after)
        return first;
    const auto resources = webKitClient_->resources();
    const auto spine = resources->spine();
    const auto item = [&](const QString &position) {
        return webKitClient_->sourceItemIndex(position);
    };
    int last = item(first);
    if (last < 0)
        return {};
    for (int i = index + 1; i < links.size(); ++i) {
        const int next = item(links[i].position);
        if (next < 0)
            continue;
        if (links[i].depth <= links[index].depth) {
            if (next == last && QUrl(links[i].position) != QUrl(first))
                return links[i].position;
            // Unlisted spine sections belong to the chapter before them.
            if (next > last)
                return QString::fromUtf8(resources->url(spine[next]));
        } else
            last = qMax(last, next);
    }
    if (last + 1 < spine.size())
        return QString::fromUtf8(resources->url(spine[last + 1]));
    return QStringLiteral(""); // Exclusive end of the admitted spine.
}

void ReaderSession::webKitMainBounds(const QJsonObject &marks, bool filtered,
                                     std::function<void(Query<double>, Query<double>)> finished)
{
    if (!webKitClient_ || !lease_ || lease_->revoked())
        return;
    const auto job = revision;
    const auto lease = lease_;
    const LayoutGeneration generation{ lease->generation(), 0 };
    const int startIndex = markedWebKitChapter(frame.chapters, marks, true);
    const int endIndex = markedWebKitChapter(frame.chapters, marks, false);
    const auto first = webKitChapterBoundary(startIndex, false);
    const auto after = webKitChapterBoundary(endIndex, true);
    QPointer<ReaderSession> guard(this);
    const auto defaults = [guard, job, lease, generation, first, after, endIndex, filtered,
                           finished](Query<double> defaultFirst, Query<double> defaultAfter) {
        if (!guard || guard->revision != job || guard->lease_ != lease || lease->revoked())
            return;
        const auto gotFirst = [guard, job, lease, generation, after, endIndex, filtered,
                               defaultAfter, finished](Query<double> start) {
            if (!guard || guard->revision != job || guard->lease_ != lease || lease->revoked())
                return;
            const auto gotAfter = [guard, job, lease, start, finished](Query<double> end) {
                if (guard && guard->revision == job && guard->lease_ == lease && !lease->revoked())
                    finished(start, end);
            };
            if (endIndex < 0)
                gotAfter(defaultAfter);
            else if (after.isEmpty())
                gotAfter(Query<double>::estimated(1, QueryBasis::Bytes, generation));
            else
                guard->webKitClient_->sourceBoundary(after, filtered, gotAfter);
        };
        if (first.isEmpty())
            gotFirst(defaultFirst);
        else
            guard->webKitClient_->sourceBoundary(first, filtered, gotFirst);
    };
    if (startIndex >= 0 && endIndex >= 0)
        defaults({}, {}); // Both manual sides are independent of publication hints.
    else
        webKitClient_->defaultMainBounds(filtered, defaults);
}

void ReaderSession::refreshWebKitMainRange()
{
    if (!webKitClient_ || !lease_ || lease_->revoked() || busy())
        return;
    const auto marks = mainTextMarks();
    const bool bounded = markedWebKitChapter(frame.chapters, marks, true) >= 0
            || markedWebKitChapter(frame.chapters, marks, false) >= 0
            || webKitClient_->hasDefaultMainBounds();
    frame.state["main_text_bounded"] = bounded;
    frame.mainSourceProgress = sourceProgress();
    frame.mainSourceFirst = Query<double>::estimated(0, QueryBasis::Bytes);
    frame.mainSourceAfter = Query<double>::estimated(1, QueryBasis::Bytes);
    if (!bounded) {
        refreshWebKitWords();
        const auto ticks = webKitClient_->chapterTicks(
                0, 1, frame.state.value("hide_nonlinear_fragments").toBool(),
                frame.imageBodySize.width() / qMax(1, readingPixels(12)));
        if (ticks != frame.chapterTicks) {
            frame.chapterTicks = ticks;
            if (updated)
                updated();
        }
        return;
    }
    frame.mainSourceProgress = Query<double>::pending({ lease_->generation(), 0 });
    frame.mainSourceFirst = frame.mainSourceAfter = frame.mainSourceProgress;
    refreshWebKitWords();
    const auto request = ++webKitMainRequest_;
    QPointer<ReaderSession> guard(this);
    webKitMainBounds(marks, false, [guard, request, marks](auto first, auto after) {
        if (!guard || guard->webKitMainRequest_ != request || guard->mainTextMarks() != marks)
            return;
        if (!first.ready() || !after.ready()) {
            if (!guard->frame.chapterTicks.isEmpty()) {
                guard->frame.chapterTicks.clear();
                if (guard->updated)
                    guard->updated();
            }
            return;
        }
        // Repair crossed saved choices against the full publication, never
        // against a projection that can exclude a valid non-linear range.
        if (first.value() >= after.value()) {
            auto repaired = marks;
            repaired.remove(markedWebKitChapter(guard->frame.chapters, marks, false) >= 0
                                    ? "end"
                                    : "start");
            if (repaired != marks)
                guard->applyChapterMarks(repaired);
            return;
        }
        const bool filtered = guard->frame.state.value("hide_nonlinear_fragments").toBool();
        guard->webKitMainBounds(
                marks, filtered, [guard, request, marks, filtered](auto start, auto end) {
                    if (!guard || guard->webKitMainRequest_ != request
                        || guard->mainTextMarks() != marks)
                        return;
                    if (!start.ready() || !end.ready() || start.value() >= end.value()
                        || !guard->sourceProgress().ready()) {
                        if (!guard->frame.chapterTicks.isEmpty()) {
                            guard->frame.chapterTicks.clear();
                            if (guard->updated)
                                guard->updated();
                        }
                        return;
                    }
                    const auto current = guard->sourceProgress();
                    guard->frame.mainSourceFirst = start;
                    guard->frame.mainSourceAfter = end;
                    guard->frame.mainSourceProgress =
                            Query<double>::estimated(qBound(0.0,
                                                            (current.value() - start.value())
                                                                    / (end.value() - start.value()),
                                                            1.0),
                                                     QueryBasis::Bytes, current.generation());
                    guard->refreshWebKitWords();
                    guard->frame.chapterTicks = guard->webKitClient_->chapterTicks(
                            start.value(), end.value(), filtered,
                            guard->frame.imageBodySize.width() / qMax(1, readingPixels(12)));
                    if (guard->updated)
                        guard->updated();
                });
    });
}

void ReaderSession::webKitChapterBoundaryActions(
        int index, std::function<void(QVector<ChapterBoundaryAction>)> finished)
{
    const auto firstTarget = webKitChapterBoundary(index, false);
    const auto afterTarget = webKitChapterBoundary(index, true);
    if (!webKitClient_ || !lease_ || lease_->revoked() || busy() || firstTarget.isEmpty()) {
        finished({});
        return;
    }
    const auto original = mainTextMarks();
    const auto job = revision;
    QPointer<ReaderSession> guard(this);
    const auto current = [guard, job, original] {
        return guard && guard->currentSourceFrame(job) && guard->mainTextMarks() == original;
    };

    struct Inputs
    {
        Query<double> defaultFirst, defaultAfter, oldFirst, oldAfter, entryFirst;
    };

    const auto inputs = std::make_shared<Inputs>();
    const auto create = [guard, index, original, current, inputs,
                         finished](Query<double> entryAfter) {
        if (!current())
            return;
        const auto value = [](const Query<double> &query) {
            return query.ready() ? query.value() : -1;
        };
        QVector<ChapterBoundaryAction> actions;
        for (bool start : { true, false }) {
            const auto key = start ? "start" : "end";
            for (bool reset : { false, true }) {
                auto marks = qt::editableObject(original);
                double first = value(inputs->oldFirst), after = value(inputs->oldAfter);
                if (reset) {
                    if (!marks.contains(key))
                        continue;
                    marks.remove(key);
                    (start ? first : after) =
                            value(start ? inputs->defaultFirst : inputs->defaultAfter);
                } else {
                    if (!inputs->entryFirst.ready()
                        || (!start
                            && (!entryAfter.ready()
                                || inputs->entryFirst.value() >= entryAfter.value())))
                        continue;
                    const auto &link = guard->frame.chapters[index];
                    // Blaze reconstructs its anchor from this supported index/title fallback.
                    marks[key] = qt::object({ { "index", index },
                                              { "title", link.title },
                                              { "position", link.position } });
                    if (start) {
                        first = inputs->entryFirst.value();
                        const bool later =
                                markedWebKitChapter(guard->frame.chapters, original, true) >= 0
                                && inputs->oldFirst.ready() && first > inputs->oldFirst.value();
                        if (marks.contains("end") && (later || (after >= 0 && first >= after))) {
                            marks.remove("end");
                            after = value(inputs->defaultAfter);
                        }
                    } else
                        after = entryAfter.value();
                }
                if (first < 0 || after < 0 || first >= after)
                    continue;
                actions.append({ start, reset, [guard, current, marks] {
                                    if (!current())
                                        return false;
                                    guard->applyChapterMarks(marks);
                                    return true;
                                } });
            }
        }
        finished(actions);
    };
    const auto gotEntry = [guard, current, inputs, afterTarget, create](Query<double> first) {
        if (!current())
            return;
        inputs->entryFirst = first;
        if (afterTarget.isEmpty())
            create(Query<double>::estimated(1, QueryBasis::Bytes,
                                            { guard->lease_->generation(), 0 }));
        else
            guard->webKitClient_->sourceBoundary(afterTarget, false, create);
    };
    const auto gotOriginal = [guard, current, inputs, firstTarget, gotEntry](auto first,
                                                                             auto after) {
        if (!current())
            return;
        inputs->oldFirst = first;
        inputs->oldAfter = after;
        guard->webKitClient_->sourceBoundary(firstTarget, false, gotEntry);
    };
    webKitClient_->defaultMainBounds(
            false, [guard, current, inputs, original, gotOriginal](auto first, auto after) {
                if (!current())
                    return;
                inputs->defaultFirst = first;
                inputs->defaultAfter = after;
                guard->webKitMainBounds(original, false, gotOriginal);
            });
}

void ReaderSession::refreshWebKitChapters()
{
    if (!webKitClient_ || !lease_ || lease_->revoked() || busy() || pendingTurn
        || frame.image.isNull())
        return;
    const auto job = revision;
    const auto lease = lease_;
    const auto position = frame.pageStart;
    QPointer<ReaderSession> guard(this);
    webKitClient_->chapterSelection([guard, job, lease, position](auto selection) {
        if (!guard || guard->revision != job || guard->lease_ != lease || lease->revoked()
            || guard->busy() || guard->frame.pageStart != position)
            return;
        const auto map = guard->webKitClient_->chapterSourceMap(
                guard->frame.state.value("hide_nonlinear_fragments").toBool());
        const auto &previous = guard->frame.sourceChapterMap;
        const bool changed = guard->frame.contentsSelection != selection
                || map.state() != previous.state()
                || (map.ready() && previous.ready() && map.value() != previous.value());
        guard->frame.contentsSelection = selection;
        guard->frame.sourceChapterMap = map;
        guard->frame.chapterSourceProgress = guard->webKitClient_->chapterProgress(
                selection, guard->frame.state.value("hide_nonlinear_fragments").toBool());
        guard->frame.chapterSpinePages = guard->webKitClient_->chapterUsesSpinePages(selection);
        const auto title =
                selection.current < 0 ? QString() : guard->frame.chapters[selection.current].title;
        guard->frame.state["chapter_title"] = title;
        guard->frame.chapterPageCount.title = title;
        guard->refreshWebKitMainRange();
        if (guard && changed && guard->updated)
            guard->updated();
    });
}

void ReaderSession::refreshWebKitWords()
{
    if (!webKitClient_ || !lease_ || lease_->revoked() || busy() || frame.image.isNull())
        return;
    SourceReadingStats next;
    next.filtered = frame.state.value("hide_nonlinear_fragments").toBool();
    const auto words = [this, &next](double first, double after) {
        return webKitClient_->sourceWords(first, after, next.filtered);
    };
    const auto count = [](const Query<double> &value) -> qint64 {
        return value.ready() ? qint64(std::round(value.value())) : -1;
    };
    const auto current = sourceProgress();
    next.volume = count(words(0, 1));
    if (current.ready()) {
        const auto before = words(0, current.value());
        if (before.ready())
            next.before = before.value();
        next.volumeLeft = count(words(current.value(), 1));
    }
    if (frame.mainSourceFirst.ready() && frame.mainSourceAfter.ready()) {
        const double first = frame.mainSourceFirst.value(), after = frame.mainSourceAfter.value();
        next.main = count(words(first, after));
        if (current.ready())
            next.mainLeft = count(words(qBound(first, current.value(), after), after));
    }
    QVector<ChapterLink> graph;
    if (frame.sourceChapterMap.ready()) {
        const auto &map = frame.sourceChapterMap.value();
        QVector<int> order;
        for (int i = 0; i < map.starts.size(); ++i)
            if (map.starts[i] >= 0)
                order.append(i);
        std::stable_sort(order.begin(), order.end(),
                         [&](int a, int b) { return map.starts[a] < map.starts[b]; });
        bool complete = true;
        for (int i = 0; i < order.size(); ++i) {
            const int index = order[i];
            const double first = map.starts[index];
            const double after = i + 1 < order.size() ? map.starts[order[i + 1]] : map.after;
            auto chapter = frame.chapters[index];
            chapter.words = count(words(first, after));
            chapter.page = -1;
            complete = complete && chapter.words >= 0;
            graph.append(std::move(chapter));
            if (index == frame.contentsSelection.current) {
                next.chapter = graph.last().words;
                if (current.ready())
                    next.chapterLeft = count(words(qBound(first, current.value(), after), after));
            }
        }
        if (!complete)
            graph.clear();
    }
    const bool changed = next != frame.sourceReading || graph != frame.chapterGraph;
    frame.sourceReading = next;
    frame.totalWords = next.volume;
    frame.mainWords = next.main;
    frame.chapterGraph = std::move(graph);
    if (changed && updated)
        updated();
}

void ReaderSession::refreshWebKitPrintedPage()
{
    if (!usePublisherPageNumbers || !webKitClient_ || !lease_ || lease_->revoked() || busy()
        || pendingTurn || frame.image.isNull())
        return;
    const auto job = revision;
    const auto lease = lease_;
    const auto request = ++webKitPrintedRequest_;
    QPointer<ReaderSession> guard(this);
    webKitClient_->printedPage([guard, job, lease, request](QString label) {
        if (!guard || guard->revision != job || guard->lease_ != lease || lease->revoked()
            || guard->webKitPrintedRequest_ != request || !guard->usePublisherPageNumbers
            || guard->busy() || guard->frame.printedPage == label)
            return;
        guard->frame.printedPage = label;
        guard->frame.printedPosition = label;
        if (guard->printedLabelsChanged)
            guard->printedLabelsChanged();
        if (guard && guard->updated)
            guard->updated();
    });
}

void ReaderSession::closeWebKit()
{
    if (auto *client = std::exchange(webKitClient_, nullptr)) {
        client->close();
        turning = false;
        if (auto finish = std::exchange(pendingWebKitOpen_, {})) {
            // Match the worker opening path when a live session loses its source.
            // A destroyed session or a newer request drops this completion.
            qt::invoke(qApp, [finish] { finish({}); }, Qt::QueuedConnection);
        } else {
            running = false;
        }
    }
}

void ReaderSession::dispatchWebKit()
{
    if (preview_)
        return dispatchWebKitPreview();
    if (!webKitClient_ || !lease_ || lease_->revoked())
        return;
    webKitClient_ = webKitClient_->recover();
    running = true;
    const auto delta = std::exchange(pageDelta, 0);
    turning = delta != 0;
    QString fragment;
    const auto target = std::exchange(destination, {});
    const auto fraction = std::exchange(fractionTarget, -1);
    // Canonical resume points can lie inside the visible page. Keep that
    // exact point through reflow, separately from the frame's visible edges.
    const auto canonical = target.isEmpty() && delta == 0 && fraction < 0
            ? frame.sourceLocation
            : sourcePositionFromToken(target, fingerprint);
    const auto anchor = target.isEmpty() && delta == 0 && fraction < 0 && canonical.valid()
            ? canonical
            : webKitClient_->destination(target, fingerprint, &fragment);
    SpineProgress::Target sourceTarget;
    if (fraction >= 0)
        sourceTarget = webKitClient_->sourceTarget(
                fraction, desired.value("hide_nonlinear_fragments").toBool());
    const auto lease = lease_;
    const auto job = revision;
    const auto margins = webKitMargins(desired);
    const auto applied = appearance::Requested::fromResolvedState(desired);
    QPointer<ReaderSession> guard(this);
    webKitClient_->render(
            desiredSize, webKitAppearance(desired, desiredSize, frame.fontCatalog), delta,
            newestLayout->load(),
            [guard, lease, job, delta, target, fraction, applied, canonical](webkit::Page result) {
                if (!guard || guard->lease_ != lease)
                    return;
                guard->running = false;
                guard->turning = false;
                if (lease->revoked())
                    return;
                if (guard->revision != job) {
                    // A reflow supersedes the pixels, while an unfinished jump
                    // still needs to reach its destination in the new layout.
                    if (guard->destination.isEmpty())
                        guard->destination = target;
                    if (guard->fractionTarget < 0 && guard->destination.isEmpty())
                        guard->fractionTarget = fraction;
                    return guard->dispatchWebKit();
                }
                const bool rollback = guard->restoringSourceImport_;
                const bool rejectedImport = !rollback && guard->sourceImportFinished_
                        && (result.restoration != Restoration::Exact || result.image.isNull());
                if (rejectedImport && !result.image.isNull()) {
                    // A successful approximate render changed the renderer's
                    // committed DOM. Restore the confirmed source view before
                    // reporting failure or accepting further geometry queries.
                    auto completed = std::exchange(guard->sourceImportFinished_, {});
                    guard->sourceImportFinished_ = [completed](QString) {
                        completed(strings::get("kosync.position_error"));
                    };
                    guard->restoringSourceImport_ = true;
                    guard->destination = guard->frame.state.value("position").toString();
                    guard->pageDelta = 0;
                    guard->fractionTarget = -1;
                    return guard->dispatchWebKit();
                }
                if (!result.image.isNull() && !rejectedImport) {
                    guard->webKitClient_->accept(result);
                    guard->webKitPositionChanged_ |=
                            !rollback && (delta != 0 || !target.isEmpty() || fraction >= 0);
                    guard->webKitFontChanged_ |= guard->frame.state.value("font_pixels").toInt()
                            != int(result.appearance.fontPixels);
                    guard->webKitLineSpacingChanged_ |=
                            guard->frame.state.value("line_spacing").toInt()
                            != int(result.appearance.lineSpacing);
                    guard->webKitFontFaceChanged_ |= guard->frame.state.value("font_face")
                            != applied.fields().value("font_face");
                    guard->webKitWeightChanged_ |= guard->frame.state.value("font_weight")
                            != applied.fields().value("font_weight");
                    guard->webKitOpticalSizeChanged_ |=
                            guard->frame.state.value("font_optical_size")
                            != applied.fields().value("font_optical_size");
                    guard->webKitAlignmentChanged_ |= guard->frame.state.value("text_alignment")
                            != applied.fields().value("text_alignment");
                    guard->webKitHyphenationChanged_ |= guard->frame.state.value("hyphenation")
                            != applied.fields().value("hyphenation");
                    applied.replaceIn(guard->frame.state);
                    applyWebKitPage(guard->frame, result, job, delta, guard->fingerprint);
                    if (canonical.valid() && result.restoration == Restoration::Exact) {
                        guard->frame.sourceLocation = canonical;
                        guard->frame.state["position"] =
                                sourcePositionToken(canonical, guard->fingerprint);
                    }
                } else if (!result.boundary && !rejectedImport) {
                    guard->frame.error = result.error;
                    guard->cancelPendingTurn();
                }
                guard->layoutReady_ = !guard->frame.image.isNull();
                guard->desired = guard->frame.state;
                guard->clearRenderProgress();
                if (!guard || guard->lease_ != lease || guard->revision != job)
                    return;
                if (result.boundary && guard->turnBoundary)
                    guard->turnBoundary(delta);
                guard->restoringSourceImport_ = false;
                if (auto completed = std::exchange(guard->sourceImportFinished_, {}))
                    completed(rejectedImport || result.image.isNull()
                                      ? strings::get("kosync.position_error")
                                      : QString());
                if (guard && guard->updated)
                    guard->updated();
                if (guard && guard->revision == job)
                    guard->refreshWebKitMainRange();
                if (guard && guard->revision == job)
                    guard->refreshWebKitPrintedPage();
                if (guard && guard->revision == job)
                    guard->refreshWebKitChapters();
                if (guard && !guard->busy() && guard->revision == job)
                    guard->startPendingSearch();
                if (!guard || !guard->pendingTurn || guard->revision != job)
                    return;
                QTimer::singleShot(0, guard, [guard, lease, job] {
                    if (!guard || guard->lease_ != lease || guard->revision != job)
                        return;
                    const int direction = std::exchange(guard->pendingTurn, 0);
                    if (direction && !guard->turn(direction) && guard->turnBoundary)
                        guard->turnBoundary(direction);
                });
            },
            anchor, fragment, false, margins, {},
            desired.value("hide_nonlinear_fragments").toBool(), sourceTarget);
}

void ReaderSession::dispatchWebKitPreview()
{
    auto *source = webKitPreviewSource_.data();
    if (!source || !source->webKitClient_ || !lease_ || lease_->revoked()
        || source->lease_ != lease_) {
        running = false;
        frame.error = strings::get("error.opening_interrupted");
        if (auto finished = std::exchange(pendingWebKitPreviewOpen_, {}))
            finished(frame.error);
        return;
    }
    source->webKitClient_ = source->webKitClient_->recover();
    running = true;
    const auto lease = lease_;
    const auto job = revision;
    const auto applied = appearance::Requested::fromResolvedState(desired);
    QPointer<ReaderSession> guard(this);
    const auto finish = [guard, lease, job, applied](webkit::Page result) {
        if (!guard || guard->lease_ != lease || lease->revoked())
            return;
        guard->running = false;
        if (guard->revision != job)
            return guard->dispatchWebKitPreview();
        if (!result.image.isNull()) {
            applied.replaceIn(guard->frame.state);
            applyWebKitPage(guard->frame, result, job, 0, guard->fingerprint, true);
            guard->layoutReady_ = true;
            guard->desired = guard->frame.state;
        } else {
            guard->frame.error = result.error;
            guard->layoutReady_ = false;
        }
        guard->clearRenderProgress();
        if (!guard)
            return;
        if (auto finished = std::exchange(guard->pendingWebKitPreviewOpen_, {}))
            finished(guard->frame.error);
        if (guard && guard->updated)
            guard->updated();
    };
    // The owner allocates frame IDs and owns the committed wire generation.
    // This facade's revision only coalesces edits and guards its callbacks.
    source->webKitClient_->render(
            desiredSize, webKitAppearance(desired, desiredSize, frame.fontCatalog), 0,
            source->newestLayout->load(),
            [finish, latest = newest, lease, job](webkit::Page result) {
                if (result.image.isNull())
                    return finish(std::move(result));
                // Keep one pool slot for the confirmed reader and release the
                // temporary slot before another edit needs to render. Durable
                // editor pixels belong to the facade, copied on the worker.
                qt::invoke(
                        engineWorker(),
                        [finish, latest, lease, job, result = std::move(result)]() mutable {
                            if (latest->load() == job && !lease->revoked()) {
                                result.image = result.image.copy();
                                if (result.image.isNull())
                                    result.error = strings::get(
                                            "error.could_not_create_appearance_preview");
                            } else
                                result.image = {};
                            qt::invoke(
                                    qApp,
                                    [finish, result = std::move(result)]() mutable {
                                        finish(std::move(result));
                                    },
                                    Qt::QueuedConnection);
                        },
                        Qt::QueuedConnection);
            },
            source->frame.sourceLocation, {}, true, webKitMargins(desired),
            [latest = newest, lease, job] { return latest->load() == job && !lease->revoked(); },
            desired.value("hide_nonlinear_fragments").toBool());
}
#endif

bool ReaderSession::adjustWebKitFont(int delta)
{
    if (!usesWebKit() || !openingResult_.ready() || frame.image.isNull() || !lease_
        || lease_->revoked() || temporaryTypography())
        return false;
#ifdef KOBALT_WITH_WEBKIT
    const auto old = desired.value("font_pixels").toInt(18);
    return setWebKitFontPixels(qBound(minimumFontPixels(), old + delta, maximumFontPixels()));
#else
    Q_UNUSED(delta);
    return false;
#endif
}

#ifdef KOBALT_WITH_WEBKIT
bool ReaderSession::setWebKitFontPixels(int pixels)
{
    if (pixels == desired.value("font_pixels").toInt(18))
        return false;
    desired["font_pixels"] = pixels;
    request(true, RenderReason::Appearance);
    return true;
}
#endif

void ReaderSession::openPreview(ReaderSession &source, QSize size,
                                std::function<void(QString)> finished,
                                std::function<void(ReaderSession &)> firstEdit)
{
    if (source.usesWebKit()) {
#ifdef KOBALT_WITH_WEBKIT
        if (ownsLease_)
            cancelSource();
        ownsLease_ = false;
        webKit_ = true;
        preview_ = true;
        webKitPreviewSource_ = &source;
        lease_ = source.lease_;
        positions_ = source.positions_;
        fingerprint = source.fingerprint;
        openingResult_ = source.openingResult_;
        frame = source.frame;
        desired = frame.state;
        desiredSize = size;
        layoutReady_ = false;
        running = true;
        pendingWebKitPreviewOpen_ = std::move(finished);
        ++revision;
        newest->store(revision);
        newestLayout->fetch_add(1);
        if (firstEdit)
            firstEdit(*this);
        dispatchWebKitPreview();
#else
        QTimer::singleShot(0, this,
                           [finished] { finished(strings::get("error.no_section_to_preview")); });
#endif
        return;
    }
    if (ownsLease_)
        cancelSource();
    ownsLease_ = false;
    lease_ = source.lease_;
    positions_ = source.positions_;
    usePublisherPageNumbers = source.usePublisherPageNumbers;
    markupRequest_ = source.markupRequest_;
    markupGeneration_ = source.markupGeneration_;
    openingResult_ = {};
    layoutReady_ = false;
    ++revision;
    newestLayout->fetch_add(1);
    newest->store(revision);
    const auto job = revision;
    const auto lease = lease_;
    running = true;
    turning = false;
    pendingTurn = 0;
    preview_ = true;
    const auto opening = std::make_shared<OpeningPreview>();
    opening->size = size;
    opening->faces = source.frame.fonts;
    openingPreview_ = opening;
    // A preview starts with the visible book's settings and font catalog.
    // Edits can use them while the worker opens the isolated document.
    frame.state = source.frame.state;
    frame.fonts = source.frame.fonts;
    frame.fontCatalog = source.frame.fontCatalog;
    desired = frame.state;
    desiredChapterMode = -1;
    desiredSize = size;
    if (firstEdit)
        firstEdit(*this);
    QPointer<ReaderSession> guard(this);
    const auto positions = positions_;
    const auto markup = markupRequest_;
    const auto markupGeneration = markupGeneration_;
    auto engine = engine_, book = source.engine_;
    const auto latest = newest;
    kobalt::qt::invoke(
            engineWorker(),
            [guard, engine, book, size, finished, lease, job, positions, latest, markup,
             markupGeneration, opening, printed = usePublisherPageNumbers] {
                EngineJob activity;
                if (latest->load() != job) {
                    return;
                }
                QElapsedTimer timer;
                timer.start();
                diagnostic("preview-start");
                QString error;
                ReaderFrame result;
                auto openedFont = opening->fontEdit();
                const auto open = [&] {
                    if (engine->openPreview(*book, size, &error, openedFont))
                        return true;
                    if (openedFont.fields().isEmpty() || lease->revoked() || latest->load() != job)
                        return false;
                    // If the new layout cannot open at this passage, let the
                    // ordinary preview open first and apply the edit afterwards.
                    openedFont = {};
                    error.clear();
                    return engine->openPreview(*book, size, &error);
                };
                if (!lease || lease->revoked())
                    result.error = strings::get("error.opening_interrupted");
                else if (!open())
                    result.error = error;
                else if (latest->load() != job) {
                    diagnostic(
                            "preview-end",
                            { { "elapsed_ms", double(timer.elapsed()) }, { "completed", false } },
                            false);
                    return;
                } else
                    result = capture(*engine, positions, false, markup, markupGeneration, printed);
                diagnostic("preview-end",
                           { { "elapsed_ms", double(timer.elapsed()) },
                             { "failed", !result.error.isEmpty() } });
                kobalt::qt::invoke(
                        qApp,
                        [guard, result = std::move(result), finished, lease, job, size,
                         openedFont]() mutable {
                            if (!guard) {
                                return;
                            }
                            guard->completeFrameMarkup(
                                    std::move(result), job, lease,
                                    [guard, finished, lease, job, size,
                                     openedFont](ReaderFrame result) mutable {
                                        if (!guard || guard->revision != job
                                            || guard->lease_ != lease)
                                            return;
                                        if (!lease || lease->revoked()) {
                                            result = {};
                                            result.error =
                                                    strings::get("error.opening_interrupted");
                                        }
                                        const auto requested = guard->requestedAppearance();
                                        const auto opened =
                                                guard->displayedAppearance().settings.edited(
                                                        openedFont);
                                        const bool edited =
                                                requested != opened || guard->desiredSize != size;
                                        guard->openingPreview_.reset();
                                        guard->running = false;
                                        guard->frame = result;
                                        guard->layoutReady_ = !result.image.isNull()
                                                && result.state.value("pages").toInt() > 0;
                                        guard->desired = result.state;
                                        if (edited && guard->layoutReady_) {
                                            requested.replaceIn(guard->desired);
                                            guard->request(true);
                                        }
                                        finished(result.error);
                                        if (guard) {
                                            guard->startPendingSearch();
                                            guard->loadImages();
                                        }
                                    });
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

bool ReaderSession::setVerticalMargins(int margin)
{
    if (temporaryTypography())
        return false;
    if (margin < 0 || margin > maximumMarginPixels())
        return false;
    if (margin != topMargin() || margin != bottomMargin()) {
        desired["top_margin_pixels"] = margin;
        desired["bottom_margin_pixels"] = margin;
        request(true);
    }
    return true;
}

appearance::SavedInput ReaderSession::persistentAppearance() const
{
    return temporaryTypography() ? originalAppearance : appearance::SavedInput(frame.state);
}

void ReaderSession::editAppearance(const appearance::Patch &patch, QSize size)
{
    requestAppearance(requestedAppearance().edited(patch), size);
}

void ReaderSession::showFullDocument(quint64 job)
{
    if (!currentSourceFrame(job))
        return;
    fullDocumentPending_ = true;
    // The layout took this long. The next turn shows it, maybe much later.
    if (layoutReadyMilliseconds_ < 0 && layoutClock_.isValid())
        layoutReadyMilliseconds_ = layoutClock_.elapsed();
}

void ReaderSession::setPublisherPageNumbers(bool enabled)
{
    if (usePublisherPageNumbers == enabled)
        return;
    usePublisherPageNumbers = enabled;
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        ++webKitPrintedRequest_;
        if (enabled)
            refreshWebKitPrintedPage();
        else {
            frame.printedPage.clear();
            frame.printedPosition.clear();
        }
        return;
    }
#endif
    if (enabled && layoutReady_ && !frame.image.isNull() && !frame.printedPages.isEmpty())
        request();
}

// Return history stores source positions. Their print labels survive a reflow,
// including one queued by the same settings change that enabled them.
void ReaderSession::printedPageLabels(QStringList positions,
                                      std::function<void(QHash<QString, QString>)> finished)
{
    if (usesWebKit()) {
#ifdef KOBALT_WITH_WEBKIT
        if (webKitClient_ && currentSourceFrame(revision) && !busy()) {
            positions.removeDuplicates();
            const auto job = revision;
            const auto lease = lease_;
            QPointer<ReaderSession> guard(this);
            const auto next = [guard, job, lease, positions,
                               finished](auto self, int index,
                                         QHash<QString, QString> labels) -> void {
                if (!guard || guard->lease_ != lease || !guard->currentSourceFrame(job))
                    return;
                if (index == positions.size()) {
                    finished(labels);
                    return;
                }
                const auto position = positions[index];
                guard->webKitClient_->printedPage(
                        position, [guard, self, index, position, labels](QString label) mutable {
                            if (!guard)
                                return;
                            if (!label.isEmpty())
                                labels.insert(position, label);
                            // Cached results can complete synchronously. Yield between
                            // entries so a long return history cannot monopolize input.
                            qt::later(0, guard,
                                      [self, index, labels] { self(self, index + 1, labels); });
                        });
            };
            next(next, 0, {});
            return;
        }
#endif
        finished({});
        return;
    }
    const auto lease = lease_;
    QPointer<ReaderSession> guard(this);
    qt::invoke(
            engineWorker(),
            [guard, engine = engine_, lease, positions, finished] {
                EngineJob activity;
                QHash<QString, QString> labels;
                for (const auto &position : positions) {
                    if (!lease || lease->revoked())
                        return;
                    labels.insert(position, engine->printedPageLabel(position));
                }
                qt::invoke(
                        qApp,
                        [guard, lease, labels, finished] {
                            if (guard && guard->lease_ == lease && lease && !lease->revoked())
                                finished(labels);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::requestAppearance(const appearance::Requested &settings, QSize size,
                                      int chapterMode)
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        if ((!webKitClient_ && !webKitPreviewSource_) || !lease_ || lease_->revoked()
            || frame.image.isNull())
            return;
        auto next = desired;
        if (!temporaryTypography())
            settings.replaceIn(next);
        auto supported = desired;
        const auto chooseFamily = [&](const char *key) {
            const auto face = next.value(key);
            if (!face.isString()
                || (face != desired.value(key) && !face.toString().isEmpty()
                    && (face.toString().size() > 512 || !frame.fonts.contains(face.toString())
                        || !retained::Appearance::validFontFamily(face.toString().toStdString()))))
                return false;
            supported[key] = face;
            return true;
        };
        if (!chooseFamily("font_face"))
            return;
        for (const auto *key : appearance::fallbackFontKeys)
            if (!chooseFamily(key))
                return;
        const auto family = webKitSelectedFamily(next, frame.fontCatalog);
        const auto weight = webKitWeightAxis(frame.fontCatalog, family);
        const auto optical = webKitOpticalAxis(frame.fontCatalog, family);
        for (const auto *key : { "font_weight", "font_optical_size" }) {
            // Presets and defaults also carry axes for fonts that do not
            // provide them. Keep those saved fields while applying the
            // supported text choices; a static font has no native axis edit.
            if (family.isEmpty()
                || (key == QStringLiteral("font_weight") ? !weight.available()
                                                         : !optical.available()))
                continue;
            const auto value = next.value(key);
            if (value != desired.value(key)) {
                const auto number = value.toDouble(-1);
                if (!value.isDouble() || !std::isfinite(number) || number != std::floor(number))
                    return;
                if (key == QStringLiteral("font_weight")) {
                    if (family.isEmpty() || !weight.available() || number < weight.minimum
                        || number > weight.maximum)
                        return;
                } else if (family.isEmpty() || !optical.available()
                           || (number != 0
                               && (number < optical.minimum || number > optical.maximum)))
                    return;
            }
            supported[key] = value;
        }
        supported["font_pixels"] =
                qBound(minimumFontPixels(), next.value("font_pixels").toInt(defaultFontPixels()),
                       maximumFontPixels());
        const auto spacingValue = next.value("line_spacing");
        const int lineSpacing = spacingValue.toInt(defaultLineSpacing);
        if (!spacingValue.isDouble() || spacingValue.toDouble() != lineSpacing || lineSpacing < 100
            || lineSpacing > maximumLineSpacing)
            return;
        supported["line_spacing"] = lineSpacing;
        supported["line_spacing_version"] = 1;
        const auto alignment = next.value("text_alignment");
        if (!alignment.isString()
            || (alignment != desired.value("text_alignment") && alignment.toString() != "publisher"
                && webKitAlignment(alignment.toString()) == retained::Alignment::Publisher))
            return;
        supported["text_alignment"] = alignment;
        for (const auto *key : { "paragraph_spacing", "paragraph_indent" }) {
            const auto value = next.value(key);
            const auto percent = value.toInt(-2);
            const auto maximum = key == QStringLiteral("paragraph_spacing") ? 200 : 300;
            if (!value.isDouble() || value.toDouble() != percent || percent < -1
                || percent > maximum)
                return;
            supported[key] = percent;
        }
        const auto wordValue = next.value("word_spacing");
        const auto wordSpacing = wordValue.toInt();
        if (!wordValue.isDouble() || wordValue.toDouble() != wordSpacing
            || !appearance::validWordSpacing(wordSpacing))
            return;
        supported["word_spacing"] = wordSpacing;
        const auto widowsValue = next.value("widows_orphans");
        const auto widows = widowsValue.toString();
        if (!widowsValue.isString()
            || (widows != "publisher" && widows != "avoid" && widows != "allow"))
            return;
        supported["widows_orphans"] = widows;
        const auto hyphenationValue = next.value("hyphenation");
        const auto hyphenation = hyphenationValue.toString();
        if (!hyphenationValue.isString()
            || (hyphenation != "auto" && hyphenation != "on" && hyphenation != "off"))
            return;
        supported["hyphenation"] = hyphenation;
        if (!next.value("dark_mode").isBool())
            return;
        supported["dark_mode"] = next.value("dark_mode");
        if (!next.value("hide_nonlinear_fragments").isBool())
            return;
        supported["hide_nonlinear_fragments"] = next.value("hide_nonlinear_fragments");
        for (const auto *key : appearance::nativeNormalizationKeys) {
            if (!next.value(key).isBool())
                return;
            supported[key] = next.value(key);
        }
        for (const auto *key : appearance::marginKeys) {
            const auto value = next.value(key);
            if (!value.isUndefined()) {
                const int pixels = value.toInt(-1);
                if (!value.isDouble() || value.toDouble() != pixels || pixels < 0
                    || pixels > maximumMarginPixels())
                    return;
                supported[key] = pixels;
            }
        }
        const auto columns = next.value("columns").toInt(1);
        const auto spacing =
                next.value("column_spacing_percent").toInt(defaultColumnSpacingPercent);
        if (columns < 1 || columns > 2 || spacing < 100 || spacing > 300)
            return;
        supported["columns"] = columns;
        supported["two_columns_landscape"] = next.value("two_columns_landscape").toBool();
        supported["column_spacing_percent"] = spacing;
        const bool resized = size.isValid() && size != desiredSize;
        if (resized)
            desiredSize = size;
        if (resized || supported != desired) {
            desired = supported;
            request(true, resized ? RenderReason::PageLayout : RenderReason::Appearance);
        }
        return;
    }
#endif
    // While the appearance changes, a count would be thrown away.
    quietTurns_ = 0;
    background_->count.store(false);
    auto next = desired;
    if (temporaryTypography())
        appearance::copy(next, temporaryAppearance);
    else
        settings.replaceIn(next);
    const bool resized = size.isValid() && size != desiredSize;
    if (resized)
        desiredSize = size;
    const int previousMode = desiredChapterMode >= 0
            ? desiredChapterMode
            : (frame.state.contains("book_fraction") ? 1 : 0);
    // Hybrid rendering: another appearance or page size goes back to the
    // chapter, which is quick, and the whole book follows in the background.
    // The same appearance keeps what is shown. An automatic Hybrid edit
    // requests chapter mode even when the last frame is still a chapter:
    // the worker may have adopted the whole book before that frame arrives.
    // A Text preview owns a single section. Reflow it in place; it has no
    // whole-book layout to switch to or rebuild in the background.
    if (preview_)
        chapterMode = -1;
    else if (chapterMode == hybridChapterMode
             || (chapterMode < 0 && renderingMode::countsInBackground()))
        chapterMode = next != desired || resized ? 1 : -1;
    if (chapterMode >= 0)
        fullDocumentPending_ = false;
    const bool modeChanged = chapterMode >= 0 && chapterMode != previousMode;
    if (next != desired || resized || modeChanged) {
        if (chapterMode >= 0)
            desiredChapterMode = chapterMode;
        const auto previousBionic = desired.value("bold_reading").toString("off");
        const auto nextBionic = next.value("bold_reading").toString("off");
        const auto reason = nextBionic != previousBionic
                ? (nextBionic == "off" ? RenderReason::DisableBionic : RenderReason::EnableBionic)
                : (next == desired && resized ? RenderReason::PageLayout
                                              : RenderReason::Appearance);
        // Only the chapter mode changes: Hybrid shows the whole book that its
        // build laid out.
        switchingMode_ = next == desired && !resized;
        desired = next;
        request(true, reason);
        switchingMode_ = false;
    }
}

bool ReaderSession::style(int pixels, int spacing)
{
    return style(pixels, spacing, fontFace(), margin(), alignment());
}

bool ReaderSession::style(int pixels, int spacing, const QString &face, int margin)
{
    return style(pixels, spacing, face, margin, alignment());
}

bool ReaderSession::style(int pixels, int spacing, const QString &face, int margin,
                          const QString &alignment)
{
    if (temporaryTypography())
        return false;
    if (pixels < minimumFontPixels() || pixels > maximumFontPixels() || spacing < 100
        || spacing > maximumLineSpacing || margin < 0 || margin > maximumMarginPixels()
        || (!face.isEmpty() && !frame.fonts.contains(face))
        || (alignment != "publisher" && alignment != "left" && alignment != "justify"
            && alignment != "center" && alignment != "right"))
        return false;
    auto next = desired;
    next["font_pixels"] = pixels;
    next["line_spacing"] = spacing;
    next["font_face"] = face;
    next["margin_pixels"] = margin;
    next["text_alignment"] = alignment;
    if (next != desired) {
        desired = next;
        request(true);
    }
    return true;
}

void ReaderSession::setDarkMode(bool enabled)
{
    if (temporaryTypography())
        return;
    if (desired.value("dark_mode").toBool(false) == enabled)
        return;
    desired["dark_mode"] = enabled;
    request(true);
}

bool ReaderSession::setThickness(int steps)
{
    if (usesWebKit() || temporaryTypography() || steps < 0 || steps > 12
        || desired.value("bold_reading").toString("off") != "off")
        return false;
    if (steps != thickness()) {
        desired["weight_steps"] = steps;
        request(true);
    }
    return true;
}

FontWeightAxis ReaderSession::weightAxis() const
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit())
        return webKitWeightAxis(frame.fontCatalog,
                                webKitSelectedFamily(desired, frame.fontCatalog));
#endif
    return fontWeightAxis(frame.fontCatalog, fontFace());
}

FontOpticalSizeAxis ReaderSession::opticalSizeAxis() const
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit())
        return webKitOpticalAxis(frame.fontCatalog,
                                 webKitSelectedFamily(desired, frame.fontCatalog));
#endif
    return fontOpticalSizeAxis(frame.fontCatalog, fontFace());
}

bool ReaderSession::setWeight(int steps)
{
    if (temporaryTypography())
        return false;
    const auto axis = weightAxis();
    if (usesWebKit() && !axis.available())
        return false;
    if (axis.available() ? (steps < axis.minimum || steps > axis.maximum)
                         : (steps < 0 || steps > 12))
        return false;
    if (!usesWebKit() && desired.value("bold_reading").toString("off") != "off")
        return false;
    if (steps != weight()) {
        desired[axis.available() ? "font_weight" : "weight_steps"] = steps;
        request(true);
    }
    return true;
}

bool ReaderSession::setOpticalSize(double points)
{
    const auto axis = opticalSizeAxis();
    if (temporaryTypography() || !axis.available() || !std::isfinite(points)
        || (points < axis.minimum || points > axis.maximum) || points != std::floor(points))
        return false;
    if (points != opticalSize()) {
        desired["font_optical_size"] = points;
        request(true);
    }
    return true;
}

bool ReaderSession::setBookBeautifier(bool enabled)
{
    if (usesWebKit() || temporaryTypography())
        return false;
    for (const auto *key : appearance::beautifierKeys)
        desired[key] = enabled;
    request(true);
    return true;
}

bool ReaderSession::setHyphenation(const QString &mode)
{
    if (temporaryTypography())
        return false;
    if (mode != "auto" && mode != "on" && mode != "off")
        return false;
    if (mode != hyphenation()) {
        desired["hyphenation"] = mode;
        request(true);
    }
    return true;
}

bool ReaderSession::canTurn() const
{
    return !retiring && !preview_ && openingResult_.ready() && lease_ && !lease_->revoked()
            && pages() > 0 && (!running || turning);
}

bool ReaderSession::paginationPending() const
{
    return renderingMode::countsInBackground() && !preview_ && !retiring && openingResult_.ready()
            && frame.state.contains("book_fraction")
            && !frame.state.value("whole_book_ready").toBool()
            && !frame.state.value("whole_book_failed").toBool();
}

void ReaderSession::requestMenuPagination()
{
    if (!paginationPending() || background_->count.exchange(true))
        return;
    // The initial estimate may already have finished and left the worker idle.
    resumeIdleWork(0, revision);
}

void ReaderSession::cancelPendingTurn()
{
    pendingTurn = 0;
}

void ReaderSession::pauseHybridTurnPreparation(bool paused)
{
#ifdef KOBALT_WITH_WEBKIT
    if (webKitClient_)
        webKitClient_->pauseWords(paused);
#endif
    if (paused) {
        auto allowed = HybridTurnPreparation::Allowed;
        background_->hybridTurn.compare_exchange_strong(allowed, HybridTurnPreparation::Paused,
                                                        std::memory_order_relaxed);
    } else if (background_->hybridTurn.exchange(HybridTurnPreparation::Allowed,
                                                std::memory_order_relaxed)
               == HybridTurnPreparation::Deferred) {
        resumeIdleWork(0, revision);
    }
}

bool ReaderSession::turn(int direction)
{
    if ((direction != -1 && direction != 1) || !canTurn())
        return false;
    if (running || pendingTurn) {
        if (pendingTurn != direction)
            diagnostic("page-turn-buffered",
                       { { "direction", direction }, { "replaced", pendingTurn != 0 } }, false);
        pendingTurn = direction;
        return true;
    }
    // An engine with the text of only some spine items continues past its
    // first and last page.
    if ((direction < 0 && page() == 0 && !frame.state.value("continues_before").toBool())
        || (direction > 0 && nextPage() == page()
            && !frame.state.value("continues_after").toBool()))
        return false;
    pageDelta = direction;
    pageTarget = -1;
    fractionTarget = -1;
    destination.clear();
    cancelSearch();
    // A reader who turns pages has settled on the appearance: the count of
    // the whole book is worth its work from here on.
    if (++quietTurns_ == backgroundCountTurns && renderingMode::countsInBackground())
        background_->count.store(true);
    ++revision;
    newest->store(revision);
    dispatch(true);
    return true;
}

bool ReaderSession::go(int target)
{
    if (usesWebKit())
        return false;
    // The worker may already have left the slice whose numbers are on screen.
    if (running && frame.state.contains("book_fraction"))
        return false;
    if (target < 0 || target >= pages())
        return false;
    pageTarget = target;
    pageDelta = 0;
    fractionTarget = -1;
    destination.clear();
    request();
    return true;
}

bool ReaderSession::goToFraction(double fraction)
{
    if (!(fraction >= 0 && fraction <= 1))
        return false;
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()
        && (busy() || !webKitClient_ || !lease_ || lease_->revoked()
            || !webKitClient_
                        ->sourceTarget(fraction,
                                       frame.state.value("hide_nonlinear_fragments").toBool())
                        .valid()))
        return false;
#endif
    fractionTarget = fraction;
    pageTarget = -1;
    pageDelta = 0;
    destination.clear();
    request();
    return true;
}

bool ReaderSession::canNavigateSourcePosition(const QString &position) const
{
    if (!usesWebKit())
        return sourcePositionFromToken(position, fingerprint).valid();
#ifdef KOBALT_WITH_WEBKIT
    return webKitClient_ && lease_ && !lease_->revoked()
            && webKitClient_->destination(position, fingerprint).valid();
#else
    return false;
#endif
}

bool ReaderSession::goTo(const QString &anchor, bool keepLayout)
{
    if (usesWebKit() && !busy() && anchor.startsWith('/')) {
        running = true;
        QPointer<ReaderSession> guard(this);
        const auto job = revision;
        translatePositions({ anchor }, [guard, job](QStringList mapped) {
            if (!guard)
                return;
            guard->running = false;
            if (guard->revision != job) {
                if (guard->lease_ && !guard->lease_->revoked())
                    guard->dispatch(false);
                return;
            }
            if (mapped.size() == 1 && !mapped.first().isEmpty())
                guard->goTo(mapped.first());
            else {
                if (guard->navigationFailed)
                    guard->navigationFailed(strings::get("error.could_not_find_that_passage"));
                if (guard && guard->updated)
                    guard->updated();
            }
        });
        return true;
    }
    if (usesWebKit() && (busy() || !canNavigateSourcePosition(anchor)))
        return false;
    if (anchor.isEmpty())
        return false;
    keepDestinationLayout = keepLayout;
    destination = anchor;
    chapterTarget = -1;
    pageDelta = 0;
    pageTarget = -1;
    fractionTarget = -1;
    request();
    return true;
}

bool ReaderSession::goToChapter(int index)
{
    const auto list = chapters();
    if (index < 0 || index >= list.size() || list[index].position.isEmpty())
        return false;
    if (usesWebKit())
        return goTo(list[index].position);
    keepDestinationLayout = false;
    destination = list[index].position;
    chapterTarget = index;
    pageDelta = 0;
    pageTarget = -1;
    fractionTarget = -1;
    request();
    return true;
}

bool ReaderSession::goToNative(const QString &location, std::function<void(QString)> finished)
{
    return importPosition(location, true, std::move(finished));
}

bool ReaderSession::goToSyncedPosition(const QString &position,
                                       std::function<void(QString)> finished)
{
    return importPosition(position, false, std::move(finished));
}

bool ReaderSession::importPosition(const QString &location, bool native,
                                   std::function<void(QString)> finished)
{
    if (usesWebKit()) {
        if (busy() || !interop_ || !lease_ || lease_->revoked())
            return false;
        const auto interop = interop_;
        const auto lease = lease_;
        const auto job = revision;
        QPointer<ReaderSession> guard(this);
        running = true;
        qt::invoke(
                engineWorker(),
                [guard, interop, lease, job, location, native, finished] {
                    EngineJob activity;
                    Restoration quality;
                    const auto source = interop->source(location, native, &quality);
                    const auto token = quality == Restoration::Exact
                            ? sourcePositionToken(source, interop->fingerprint())
                            : QString();
                    qt::invoke(
                            qApp,
                            [guard, lease, job, token, finished] {
                                if (!guard || guard->lease_ != lease)
                                    return;
                                guard->running = false;
                                if (guard->revision != job) {
                                    if (lease && !lease->revoked())
                                        guard->dispatch(false);
                                    finished(strings::get("kosync.position_error"));
                                    return;
                                }
                                if (!guard->currentSourceFrame(job) || token.isEmpty()) {
                                    finished(strings::get("kosync.position_error"));
                                    return;
                                }
                                guard->sourceImportFinished_ = finished;
                                if (!guard->goTo(token)) {
                                    guard->sourceImportFinished_ = {};
                                    finished(strings::get("kosync.position_error"));
                                }
                            },
                            Qt::QueuedConnection);
                },
                Qt::QueuedConnection);
        return true;
    }
    if (running || retiring || !lease_ || lease_->revoked() || !layoutReady_)
        return false;
    cancelPendingTurn();
    cancelSearch();
    running = true;
    const auto job = ++revision;
    newest->store(job);
    auto engine = engine_;
    const auto positions = positions_;
    const auto markup = markupRequest_;
    const auto markupGeneration = markupGeneration_;
    QPointer<ReaderSession> guard(this);
    const auto lease = lease_;
    kobalt::qt::invoke(
            engineWorker(),
            [guard, engine, location, native, finished, job, lease, positions, markup,
             markupGeneration, printed = usePublisherPageNumbers] {
                EngineJob activity;
                diagnostic("native-import-start");
                QString error;
                if (native)
                    engine->goToPlatform(positions, location, &error);
                else if (!engine->goTo(location))
                    error = strings::get("kosync.position_error");
                auto result = capture(*engine, positions, true, markup, markupGeneration, printed);
                diagnostic("native-import-end", { { "failed", !error.isEmpty() } });
                kobalt::qt::invoke(
                        qApp,
                        [guard, result, error, finished, job, lease] {
                            if (!guard) {
                                return;
                            }
                            guard->completeFrameMarkup(
                                    std::move(result), job, lease,
                                    [guard, error, finished, job, lease](ReaderFrame result) {
                                        if (!guard || guard->lease_ != lease)
                                            return;
                                        guard->running = false;
                                        if (lease->revoked())
                                            return;
                                        if (job != guard->revision) {
                                            // The owner saves the displayed position in finished().
                                            // Wait for the requested layout before acknowledging it.
                                            const auto position = result.state.value("position");
                                            guard->dispatch(false, [guard, position, error, finished] {
                                                if (error.isEmpty()
                                                    && guard->frame.state.value("position")
                                                            != position)
                                                    finished(strings::get(
                                                            "error.could_not_find_that_passage"));
                                                else
                                                    finished(error);
                                            });
                                            return;
                                        }
                                        if (error.isEmpty()
                                            && guard->frame.sourceLocation != result.sourceLocation)
                                            guard->deferredOpeningSource_ = {};
                                        guard->frame = result;
                                        finished(error);
                                        if (!guard || guard->lease_ != lease || lease->revoked()
                                            || guard->running || guard->revision != job)
                                            return;
                                        if (guard->updated)
                                            guard->updated();
                                        if (guard) {
                                            guard->startPendingSearch();
                                            guard->loadImages();
                                        }
                                    });
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
    return true;
}

void ReaderSession::describeSourcePosition(const QString &position, bool native,
                                           std::function<void(SyncedPositionDescription)> finished)
{
    const auto interop = interop_;
    const auto resources = webResources();
    const auto current = frame.sourceLocation;
    const auto lease = lease_;
    const auto job = revision;
    QPointer<ReaderSession> guard(this);
    qt::invoke(
            engineWorker(),
            [guard, interop, resources, current, lease, job, position, native, finished] {
                EngineJob activity;
                SyncedPositionDescription result;
                Restoration quality = Restoration::Unresolved;
                const auto incoming = interop && lease && !lease->revoked()
                        ? interop->source(position, native, &quality)
                        : Location{};
                bool valid = false;
                if (quality == Restoration::Exact && resources)
                    result.comparison.direction =
                            resources->compareLocations(incoming, current, &valid);
                if (valid) {
                    result.comparison.status = PositionComparison::Status::Compared;
                    if (!native)
                        result.chapter = interop->chapter(incoming);
                } else
                    result.comparison.error =
                            strings::get(native ? "error.no_supported_native_reading_position"
                                                : "kosync.position_error");
                qt::invoke(
                        qApp,
                        [guard, lease, job, result, finished]() mutable {
                            if (!guard)
                                return;
                            if (guard->lease_ != lease || !guard->currentSourceFrame(job)
                                || guard->busy()) {
                                result = {};
                                result.comparison.status = PositionComparison::Status::Stale;
                            }
                            finished(result);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::describeSyncedPosition(const QString &position,
                                           std::function<void(SyncedPositionDescription)> finished)
{
    if (usesWebKit()) {
        describeSourcePosition(position, false, std::move(finished));
        return;
    }
    const auto engine = engine_;
    const auto lease = lease_;
    const auto job = revision;
    const bool ready = layoutReady_;
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, position, lease, job, ready, finished,
             printed = usePublisherPageNumbers] {
                EngineJob activity;
                SyncedPositionDescription result;
                if (ready && lease && !lease->revoked()) {
                    result.comparison.direction = engine->describePosition(
                            position, &result.chapter, &result.page, &result.comparison.error,
                            [lease] { return !lease->revoked(); });
                    if (result.comparison.error.isEmpty()) {
                        result.comparison.status = PositionComparison::Status::Compared;
                        if (printed)
                            result.printedPage = engine->printedPageLabel(position);
                    }
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, lease, job, result, finished]() mutable {
                            if (!guard)
                                return;
                            if (guard->revision != job || guard->running || guard->lease_ != lease
                                || !lease || lease->revoked()) {
                                result = {};
                                result.comparison.status = PositionComparison::Status::Stale;
                            }
                            finished(std::move(result));
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::compareNativePosition(const QString &location,
                                          std::function<void(PositionComparison)> finished)
{
    if (usesWebKit()) {
        describeSourcePosition(location, true, [finished](SyncedPositionDescription result) {
            finished(result.comparison);
        });
        return;
    }
    auto engine = engine_;
    const auto positions = positions_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, location, finished, job, positions] {
                EngineJob activity;
                QString error;
                const int direction = engine->comparePlatformPosition(positions, location, &error);
                kobalt::qt::invoke(
                        qApp,
                        [guard, direction, error, finished, job] {
                            if (!guard)
                                return;
                            PositionComparison result;
                            if (!guard->currentSourceFrame(job) || guard->running)
                                result.status = PositionComparison::Status::Stale;
                            else if (!error.isEmpty())
                                result.error = error;
                            else {
                                result.status = PositionComparison::Status::Compared;
                                result.direction = direction;
                            }
                            finished(result);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::coverImage(QSize maximumSize, std::function<void(QImage)> finished,
                               QString preferredPath)
{
    coverImage(
            maximumSize, [finished](QImage image, QFileInfo) { finished(std::move(image)); },
            preferredPath);
}

void ReaderSession::coverImage(QSize maximumSize, std::function<void(QImage, QFileInfo)> finished,
                               QString preferredPath, bool preferEmbedded)
{
    auto engine = engine_;
    const auto lease = lease_;
    const bool webKit = usesWebKit();
    const auto resources = webResources();
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, lease, maximumSize, preferredPath, preferEmbedded, webKit, resources,
             finished] {
                EngineJob activity;
                QFileInfo before(preferredPath);
                const auto bytes = before.size();
                const auto modified = before.lastModified();
                QString usedPath;
                QImage image;
                if (lease && !lease->revoked()) {
                    if (!webKit) {
                        image = engine->coverImage(maximumSize, preferredPath, &usedPath,
                                                   preferEmbedded);
                    } else {
                        if (preferEmbedded && resources)
                            image = resources->coverImage(maximumSize);
                        if (image.isNull() && !lease->revoked() && !preferredPath.isEmpty()) {
                            auto hostCover =
                                    engine->coverImage(maximumSize, preferredPath, &usedPath);
                            // A retained Blaze cover can belong to a previous publication.
                            if (!usedPath.isEmpty())
                                image = std::move(hostCover);
                        }
                        if (image.isNull() && !preferEmbedded && resources)
                            image = resources->coverImage(maximumSize);
                    }
                }
                const QFileInfo after(usedPath);
                const auto source = !usedPath.isEmpty() && before.isAbsolute() && before.isFile()
                                && bytes == after.size() && modified == after.lastModified()
                        ? before
                        : QFileInfo();
                kobalt::qt::invoke(
                        qApp,
                        [guard, lease, image = std::move(image), source, finished]() mutable {
                            if (!guard)
                                return;
                            const bool valid = guard->lease_ == lease && lease && !lease->revoked();
                            finished(valid ? std::move(image) : QImage(),
                                     valid ? source : QFileInfo());
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::sleepOverlay(const QStringList &directories,
                                 std::function<void(QImage)> finished)
{
    const auto lease = lease_;
    const QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [guard, lease, directories, finished = std::move(finished)] {
                auto image = lease && !lease->revoked() ? storage::loadSleepOverlay(directories)
                                                        : QImage();
                kobalt::qt::invoke(
                        qApp,
                        [guard, lease, image = std::move(image), finished]() mutable {
                            if (guard && guard->lease_ == lease && lease && !lease->revoked())
                                finished(std::move(image));
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

BookmarkLocations captureBookmarkLocations(Engine &engine, const QStringList &positions,
                                           bool rangeEndpoints, bool sourceOrder,
                                           const std::function<bool()> &current, bool printed)
{
    BookmarkLocations result;
    result.pages = engine.pagesOf(positions, rangeEndpoints, sourceOrder ? &result.order : nullptr,
                                  current);
    result.bookPages = result.pages;
    if (engine.partOfBook()) {
        result.bookPages = engine.bookPages(positions, current, rangeEndpoints);
        for (int &page : result.bookPages)
            page = page > 0 ? page - 1 : -1;
    }
    for (const auto &position : positions) {
        if (current && !current())
            return {};
        result.chapters.append(engine.chapterTitle(position));
        if (printed)
            result.printedPages.append(engine.printedPageLabel(
                    position, rangeEndpoints && result.printedPages.size() % 2 == 1));
    }
    return result;
}

void ReaderSession::sleepWallpapers(const QStringList &directories, const QStringList &wanted,
                                    QSize bound,
                                    std::function<void(QStringList, QVector<QImage>)> finished)
{
    const auto lease = lease_;
    const QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [guard, lease, directories, wanted, bound, finished = std::move(finished)] {
                QStringList names;
                QVector<QImage> images;
                if (lease && !lease->revoked()) {
                    names = storage::sleepWallpapers(directories);
                    for (const auto &name : wanted)
                        images.append(storage::loadSleepWallpaper(directories, name, bound));
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, lease, names = std::move(names), images = std::move(images),
                         finished]() mutable {
                            if (guard && guard->lease_ == lease && lease && !lease->revoked())
                                finished(std::move(names), std::move(images));
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::bookmarkPages(QStringList positions, std::function<void(QVector<int>)> finished,
                                  bool rangeEndpoints)
{
    bookmarkPageLabels(
            std::move(positions),
            [finished](BookmarkLocations result) { finished(std::move(result.bookPages)); },
            rangeEndpoints, false);
}

void ReaderSession::bookmarkPageLabels(QStringList positions,
                                       std::function<void(BookmarkLocations)> finished,
                                       bool rangeEndpoints, bool wantPrinted)
{
    const auto layout = layoutRevision();
    const auto lease = lease_;
    bookmarkLocations(
            positions,
            [this, positions, layout, lease, rangeEndpoints, wantPrinted,
             finished](BookmarkLocations result) {
                // My Words needs a label for this position even when the chapter gives
                // way to the whole book while its first lookup is queued.
                if (layout != layoutRevision() && layoutReady_ && lease_ == lease && lease
                    && !lease->revoked()) {
                    bookmarkPageLabels(positions, finished, rangeEndpoints, wantPrinted);
                    return;
                }
                finished(std::move(result));
            },
            rangeEndpoints, false, {}, wantPrinted);
}

void ReaderSession::bookmarkLocations(QStringList positions,
                                      std::function<void(BookmarkLocations)> finished,
                                      bool rangeEndpoints, bool sourceOrder,
                                      std::shared_ptr<std::atomic_bool> cancelled, bool wantPrinted)
{
    if (usesWebKit()) {
        if (std::any_of(positions.cbegin(), positions.cend(),
                        [](const QString &p) { return p.startsWith('/'); })) {
            QPointer<ReaderSession> guard(this);
            translatePositions(positions,
                               [guard, finished, rangeEndpoints, sourceOrder, cancelled,
                                wantPrinted](QStringList mapped) {
                                   if (guard && !mapped.isEmpty())
                                       guard->bookmarkLocations(mapped, finished, rangeEndpoints,
                                                                sourceOrder, cancelled,
                                                                wantPrinted);
                                   else
                                       finished({});
                               });
            return;
        }

        const auto anchor = sourcePositionToken(frame.sourceLocation, fingerprint);
        const auto href = frame.sourceLocation.href;
        const auto chapter = chapterTitle();
        const auto current = page();
        const auto absolute = hasExactBookPage() ? bookPage() : -1;
        const auto render = renderId();
        QTimer::singleShot(
                0, this,
                [this, positions, finished, anchor, current, absolute, render, href, chapter,
                 cancelled] {
                    BookmarkLocations locations;
                    if (render == renderId() && lease_ && !lease_->revoked()
                        && (!cancelled || !cancelled->load())) {
                        for (const auto &position : positions) {
                            const auto location = sourcePositionFromToken(position, fingerprint);
                            const bool sameItem = location.valid() && location.href == href;
                            const bool atPageStart = !anchor.isEmpty() && position == anchor;
                            locations.pages.append(atPageStart ? current : -1);
                            locations.order.append(-1);
                            locations.bookPages.append(atPageStart ? absolute : -1);
                            locations.chapters.append(sameItem ? chapter : QString());
                        }
                    }
                    finished(std::move(locations));
                });
        return;
    }
    const auto digest = fingerprint;
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto latest = newestLayout;
    const auto job = latest->load();
    const auto lease = lease_;
    const bool ready = layoutReady_;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, positions, finished, job, latest, lease, ready, rangeEndpoints,
             sourceOrder, cancelled, digest, printed = wantPrinted && usePublisherPageNumbers] {
                EngineJob activity;
                BookmarkLocations locations;
                const auto current = [latest, job, lease, ready, cancelled] {
                    return ready && latest->load() == job && lease && !lease->revoked()
                            && (!cancelled || !cancelled->load());
                };
                if (current()) {
                    auto anchors = positions;
                    for (QString &position : anchors) {
                        position = blazeAnchor(*engine, position, digest);
                    }
                    locations = captureBookmarkLocations(*engine, anchors, rangeEndpoints,
                                                         sourceOrder, current, printed);
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, locations, finished, job, lease, cancelled] {
                            if (!guard)
                                return;
                            finished(guard->layoutRevision() == job && guard->lease_ == lease
                                                     && lease && !lease->revoked()
                                                     && (!cancelled || !cancelled->load())
                                             ? locations
                                             : BookmarkLocations{});
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::displayedText(int page, std::function<void(QString)> finished)
{
    if (usesWebKit()) {
        // The conversion document is not a source of displayed text. Retain
        // WebKit's plain-line placeholder until it has its own page excerpt.
        qt::invoke(this, [finished] { finished({}); }, Qt::QueuedConnection);
        return;
    }
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto lease = lease_;
    const bool ready = layoutReady_;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, page, finished, lease, ready] {
                EngineJob activity;
                QString text;
                if (ready && lease && !lease->revoked())
                    text = engine->pageExcerpt(page);
                kobalt::qt::invoke(
                        qApp,
                        [guard, text, finished, lease] {
                            if (guard && guard->lease_ == lease && lease && !lease->revoked())
                                finished(text);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::pageSummary(int page, std::function<void(QString, QString)> finished)
{
    pageSummary(page, [finished = std::move(finished)](const PageSummary &summary) {
        finished(summary.start, summary.excerpt);
    });
}

void ReaderSession::pageSummary(int page, std::function<void(PageSummary)> finished)
{
    if (usesWebKit()) {
        PageSummary summary;
        if (page == this->page()) {
            summary.start = frame.pageStart;
            summary.chapter = chapterTitle();
            summary.bookPage = hasExactBookPage() ? bookPage() : -1;
        }
        QTimer::singleShot(0, this, [this, finished, summary, job = revision] {
            finished(!busy() && currentSourceFrame(job) ? summary : PageSummary{});
        });
        return;
    }
    const bool pairedWindow =
            frame.state.contains("book_fraction") && frame.state.value("columns").toInt() == 2;
    const auto shown = page == this->page() ? frame.pageStart : QString();
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto latest = newestLayout;
    const auto job = latest->load();
    const auto lease = lease_;
    const bool ready = layoutReady_;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, page, finished, job, latest, lease, ready, shown, pairedWindow,
             printed = usePublisherPageNumbers] {
                EngineJob activity;
                PageSummary summary;
                if (ready && latest->load() == job && lease && !lease->revoked()) {
                    const int local =
                            shown.isEmpty() ? page : engine->pagesOf({ shown }).value(0, -1);
                    if (local >= 0) {
                        summary.start = shown.isEmpty() ? engine->pageStart(local) : shown;
                        summary.excerpt = engine->pageExcerpt(local);
                        if (printed)
                            summary.printedPage = engine->printedPageLabel(summary.start);
                        summary.chapter = engine->chapterTitle(summary.start);
                        if (pairedWindow && engine->fullDocumentReady() && !summary.start.isEmpty())
                            summary.bookPage =
                                    qMax(-1, engine->bookPages({ summary.start }).value(0) - 1);
                    }
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, summary, finished, job, lease] {
                            if (!guard)
                                return;
                            const bool current = guard->layoutRevision() == job
                                    && guard->lease_ == lease && lease && !lease->revoked();
                            finished(current ? summary : PageSummary{});
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::cancelPagePreview()
{
    newestPreview->fetch_add(1);
#ifdef KOBALT_WITH_WEBKIT
    if (webKitClient_)
        webKitClient_->cancelPreview();
#endif
}

#ifdef KOBALT_WITH_WEBKIT
void ReaderSession::scaleWebKitPreview(QImage image, webkit::Viewport viewport, QSize bounds,
                                       quint64 request, quint64 job,
                                       std::function<void(QImage)> finished)
{
    const auto token = newestPreview;
    const auto latest = newest;
    const auto lease = lease_;
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [guard, image = std::move(image), viewport, bounds, request, job, token, latest, lease,
             finished, paper = frame.imagePaper] {
                if (token->load() != request || latest->load() != job || lease->revoked())
                    return;
                if (!viewport.valid())
                    return;
                QImage scaled(viewport.body.scaled(bounds, Qt::KeepAspectRatio),
                              QImage::Format_RGB32);
                scaled.fill(paper.rgb());
                {
                    QPainter painter(&scaled);
                    painter.setRenderHint(QPainter::SmoothPixmapTransform);
                    painter.scale(double(scaled.width()) / viewport.body.width(),
                                  double(scaled.height()) / viewport.body.height());
                    painter.drawImage(viewport.content.topLeft(), image);
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, scaled, request, job, token, latest, lease, finished] {
                            if (guard && token->load() == request && latest->load() == job
                                && !lease->revoked())
                                finished(scaled);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}
#endif

void ReaderSession::previewPage(int page, QSize bounds, std::function<void(QImage)> finished)
{
    cancelPagePreview();
    if (running || retiring || !lease_ || lease_->revoked() || page < 0 || page >= pages()
        || bounds.isEmpty() || qint64(bounds.width()) * bounds.height() > 1024 * 1024)
        return;
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        if (page == this->page())
            scaleWebKitPreview(frame.image,
                               { imageBodySize(), QRect(frame.imageOrigin, frame.image.size()) },
                               bounds, newestPreview->load(), revision, finished);
        else if (webKitClient_)
            previewWebKitPage(page - this->page(), bounds, {},
                              [finished](QImage image, bool) { finished(std::move(image)); });
        return;
    }
#endif
    const auto request = newestPreview->load();
    const auto token = newestPreview;
    const auto latest = newest;
    const auto job = revision;
    const auto lease = lease_;
    const auto engine = engine_;
    const auto markup = markupRequest_;
    const auto markupGeneration = markupGeneration_;
    const bool dark = frame.state.value("dark_mode").toBool(false);
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, page, bounds, finished, request, token, latest, job, lease, markup,
             markupGeneration, dark] {
                if (token->load() != request || latest->load() != job || lease->revoked())
                    return;
                EngineJob activity;
                auto full = engine->image(page);
                if (!full.isNull() && !markup.saved.isEmpty()) {
                    QVector<QPair<QString, QString>> ranges;
                    for (const auto &range : markup.saved)
                        ranges.append(qMakePair(range.start, range.end));
                    const auto geometry = engine->pageRangeRects(page, ranges);
                    bool marked = false;
                    for (const auto &rectangles : geometry)
                        marked = marked || !rectangles.isEmpty();
                    if (marked) {
                        QPainter painter(&full);
                        QRegion covered;
                        for (int index = geometry.size() - 1; index >= 0; --index) {
                            QRegion region;
                            for (const auto &rect : geometry[index])
                                region += rect;
                            render::paintHighlightMark(
                                    painter, geometry[index], region - covered,
                                    render::highlightTint(markup.saved[index].color),
                                    markup.saved[index].style, dark);
                            covered += region;
                        }
                    }
                }
                const auto image =
                        full.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                if (token->load() != request || latest->load() != job || lease->revoked())
                    return;
                kobalt::qt::invoke(
                        qApp,
                        [guard, image, finished, token, latest, job, request, lease,
                         markupGeneration] {
                            if (guard && token->load() == request && latest->load() == job
                                && !lease->revoked()
                                && guard->markupGeneration_ == markupGeneration)
                                finished(image);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

#ifdef KOBALT_WITH_WEBKIT
void ReaderSession::previewWebKitPage(int delta, QSize bounds, QStringList bookmarkPositions,
                                      std::function<void(QImage, bool)> finished)
{
    const auto job = revision;
    const auto request = newestPreview->load();
    QPointer<ReaderSession> guard(this);
    if (!frame.image.isNull() && !frame.error.isEmpty()) {
        finished({}, false);
        return;
    }
    webKitClient_->render(
            imageBodySize(), webKitAppearance(frame.state, imageBodySize(), frame.fontCatalog),
            delta, newestLayout->load(),
            [guard, job, request, bounds, bookmarkPositions, finished](webkit::Page page) {
                if (!guard || !guard->currentSourceFrame(job)
                    || request != guard->newestPreview->load())
                    return;
                if (page.image.isNull()) {
                    finished({}, false);
                    return;
                }
                const bool marked = bookmarkPositions.contains(
                        sourcePositionToken(page.anchor, guard->fingerprint));
                guard->scaleWebKitPreview(
                        std::move(page.image), page.viewport, bounds, request, job,
                        [finished, marked](QImage image) { finished(std::move(image), marked); });
            },
            {}, {}, true, webKitMargins(frame.state), {},
            frame.state.value("hide_nonlinear_fragments").toBool());
}
#endif

void ReaderSession::previewAdjacentPage(int direction, QSize bounds, QStringList bookmarkPositions,
                                        std::function<void(QImage, bool)> finished)
{
    cancelPagePreview();
    if (running || retiring || !lease_ || lease_->revoked() || (direction != -1 && direction != 1)
        || bounds.isEmpty() || qint64(bounds.width()) * bounds.height() > 1024 * 1024)
        return;
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit() && webKitClient_) {
        previewWebKitPage(direction, bounds, std::move(bookmarkPositions), std::move(finished));
        return;
    }
#endif
    const auto request = newestPreview->load();
    const auto token = newestPreview;
    const auto latest = newest;
    const auto job = revision;
    const auto lease = lease_;
    const auto engine = engine_;
    const auto markup = markupRequest_;
    const auto markupGeneration = markupGeneration_;
    const bool dark = frame.state.value("dark_mode").toBool(false);
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, direction, bounds, finished, request, token, latest, job, lease, markup,
             markupGeneration, dark, bookmarkPositions,
             adoptingFullDocument = fullDocumentPending_] {
                const auto current = [token, request, latest, job, lease] {
                    return token->load() == request && latest->load() == job && !lease->revoked();
                };
                if (!current())
                    return;
                EngineJob activity;
                BackgroundDiagnostic diagnostic("Adjacent page preview", *engine, current);
                EngineSlowdownScope slowdown(true, [&current] { return !current(); });
                QVector<QPair<QString, QString>> ranges;
                for (const auto &range : markup.saved)
                    ranges.append(qMakePair(range.start, range.end));
                auto preview = engine->previewTurn(direction, ranges, current, bookmarkPositions,
                                                   adoptingFullDocument);
                if (!current() || preview.image.isNull())
                    return;
                if (!preview.image.isNull() && !markup.saved.isEmpty()) {
                    QPainter painter(&preview.image);
                    QRegion covered;
                    for (int index = preview.ranges.size() - 1; index >= 0; --index) {
                        QRegion region;
                        for (const auto &rect : preview.ranges[index])
                            region += rect;
                        render::paintHighlightMark(painter, preview.ranges[index], region - covered,
                                                   render::highlightTint(markup.saved[index].color),
                                                   markup.saved[index].style, dark);
                        covered += region;
                    }
                }
                const auto image =
                        preview.image.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                slowdown.checkpoint();
                if (!current())
                    return;
                kobalt::qt::invoke(
                        qApp,
                        [guard, image, bookmarked = preview.bookmarked, finished, token, latest,
                         job, request, lease, markupGeneration] {
                            if (guard && token->load() == request && latest->load() == job
                                && !lease->revoked()
                                && guard->markupGeneration_ == markupGeneration)
                                finished(image, bookmarked);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

namespace {
ReaderSession::AppearanceImage textPreview(const QImage &image, int cropTop, int inset)
{
    if (image.isNull() || pageNeedsTextSample(image))
        return {};
    cropTop = qBound(0, cropTop, image.height() - 1);
    if (pageTextOnly(image))
        return { image, cropTop };
    const auto illustrations = pageContent(image).images.rectangles;
    if (illustrations.isEmpty())
        return { image, cropTop };

    // Use complete rows outside illustrations, so a tall image cannot be
    // mistaken for a line of text that extends past the preview.
    QRegion rows(QRect(0, cropTop, 1, image.height() - cropTop));
    for (const auto &illustration : illustrations)
        rows -= QRect(0, illustration.top(), 1, illustration.height());
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    const auto bands = rows.rects();
#else
    const auto &bands = rows;
#endif
    const auto hasInk = [&image](int y) {
        const auto paper = image.pixel(0, y);
        for (int x = 1; x < image.width(); ++x) {
            if (image.pixel(x, y) != paper)
                return true;
        }
        return false;
    };
    for (const auto &band : bands) {
        for (int y = band.top(); y <= band.bottom(); ++y) {
            if (!hasInk(y))
                continue;
            if (band.top() == cropTop)
                return { image, cropTop };
            int end = y + 1;
            while (end <= band.bottom() && hasInk(end))
                ++end;
            return { image, qMax(band.top(), y - inset), false, end - cropTop };
        }
    }
    return {};
}
} // namespace

void ReaderSession::appearancePage(PreviewPage kind, int cropTop, int inset,
                                   std::function<void(AppearanceImage)> finished)
{
    cancelPagePreview();
    if (running || retiring || !lease_ || lease_->revoked())
        return;
    const auto request = newestPreview->load();
    const auto token = newestPreview;
    const auto latest = newest;
    const auto job = revision;
    const auto lease = lease_;
    const auto engine = engine_;
    const auto native = usesWebKit();
    const auto body = imageBodySize();
    const auto origin = imageOrigin();
    const auto paper = imagePaper();
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, kind, fonts = fonts_, source = image(), settings = state(), cropTop,
             inset, finished, request, token, latest, job, lease, native, body, origin, paper] {
                if (token->load() != request || latest->load() != job || lease->revoked())
                    return;
                EngineJob activity;
                DiagnosticOperation operation("appearance-preview-page");
                const auto render = [&]() -> AppearanceImage {
                    if (native) {
                        // The shared sample widget expects a complete body.
                        // Compose its temporary image here on the worker.
                        QImage page(body, QImage::Format_RGB32);
                        page.fill(paper.rgb());
                        {
                            QPainter painter(&page);
                            painter.drawImage(origin, source);
                        }
                        if (kind == PreviewPage::Text) {
                            const auto crop = textPreview(page, cropTop, inset);
                            if (!crop.image.isNull())
                                return crop;
                        }
                        return { page, cropTop };
                    }
                    if (kind == PreviewPage::Layout)
                        return { engine->imageFromAnchor(true), cropTop };
                    if (!pageNeedsTextSample(source)) {
                        const bool illustrated = !pageTextOnly(source)
                                && !pageContent(source).images.rectangles.isEmpty();
                        const auto body = illustrated ? source : engine->imageFromAnchor(false);
                        const auto preview = textPreview(body, cropTop, inset);
                        if (!preview.image.isNull())
                            return preview;
                    }
                    return { drawReadingTextSample(fonts, source.size(), settings), cropTop, true };
                };
                const auto result = render();
                kobalt::qt::invoke(
                        qApp,
                        [guard, result, finished, token, latest, job, request, lease] {
                            if (guard && token->load() == request && latest->load() == job
                                && !lease->revoked())
                                finished(result);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::translatePositions(QStringList positions,
                                       std::function<void(QStringList)> finished)
{
    const auto interop = interop_;
    const auto lease = lease_;
    const auto job = revision;
    QPointer<ReaderSession> guard(this);
    qt::invoke(
            engineWorker(),
            [guard, interop, lease, job, positions, finished]() mutable {
                EngineJob activity;
                for (auto &position : positions)
                    position = interop && lease && !lease->revoked() ? interop->token(position)
                                                                     : QString();
                qt::invoke(
                        qApp,
                        [guard, lease, job, positions, finished] {
                            if (guard)
                                finished(guard->lease_ == lease && guard->currentSourceFrame(job)
                                                 ? positions
                                                 : QStringList{});
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

bool ReaderSession::prepareSyncedPosition()
{
    if (!usesWebKit())
        return true;
    if (syncedRender_ == renderId())
        return true;
    if (syncMappingPending_ || busy() || !interop_ || !lease_ || lease_->revoked())
        return false;
    syncMappingPending_ = true;
    const auto interop = interop_;
    const auto lease = lease_;
    const auto job = revision;
    const auto render = renderId();
    const auto location = frame.sourceLocation;
    const bool native = bool(positions_);
    QPointer<ReaderSession> guard(this);
    qt::invoke(
            engineWorker(),
            [guard, interop, lease, job, render, location, native] {
                EngineJob activity;
                Restoration quality;
                auto position = interop->blaze(location, &quality);
                const auto error = quality == Restoration::Exact && !position.isEmpty()
                        ? QString()
                        : strings::get("kosync.position_error");
                QString nativeError, nativePosition;
                if (native && error.isEmpty())
                    nativePosition = interop->native(location, &nativeError);
                qt::invoke(
                        qApp,
                        [guard, lease, job, render, position, error, nativePosition, nativeError] {
                            if (!guard || guard->lease_ != lease)
                                return;
                            guard->syncMappingPending_ = false;
                            if (!guard->currentSourceFrame(job) || guard->renderId() != render)
                                return;
                            guard->syncedRender_ = render;
                            guard->syncedPosition_ = error.isEmpty() ? position : QString();
                            guard->syncedPositionError_ = error;
                            guard->frame.nativePosition = nativePosition;
                            guard->frame.nativePositionError = nativeError;
                            if (guard->updated)
                                guard->updated();
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
    return false;
}

void ReaderSession::nativePosition(std::function<void(QString, QString)> finished)
{
    if (usesWebKit()) {
        const auto interop = interop_;
        const auto location = frame.sourceLocation;
        const auto lease = lease_;
        const auto job = revision;
        const auto render = renderId();
        QPointer<ReaderSession> guard(this);
        qt::invoke(
                engineWorker(),
                [guard, interop, location, lease, job, render, finished] {
                    EngineJob activity;
                    QString error;
                    const auto position = interop && lease && !lease->revoked()
                            ? interop->native(location, &error)
                            : QString();
                    if (position.isEmpty() && error.isEmpty())
                        error = strings::get("error.no_supported_native_reading_position");
                    qt::invoke(
                            qApp,
                            [guard, lease, job, render, position, error, finished] {
                                if (!guard || guard->lease_ != lease)
                                    return;
                                if (!guard->currentSourceFrame(job)
                                    || guard->renderId() != render) {
                                    finished({}, strings::get("error.could_not_find_that_passage"));
                                    return;
                                }
                                guard->frame.nativePosition = position;
                                guard->frame.nativePositionError = error;
                                finished(position, error);
                            },
                            Qt::QueuedConnection);
                },
                Qt::QueuedConnection);
        return;
    }
    auto engine = engine_;
    const auto positions = positions_;
    QPointer<ReaderSession> guard(this);
    const auto lease = lease_;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, finished, lease, positions] {
                EngineJob activity;
                diagnostic("native-export-start");
                QString error;
                const auto location = engine->platformPosition(positions, &error);
                diagnostic("native-export-end",
                           { { "failed", !error.isEmpty() },
                             { "error_code", diagnosticErrorCode(error) } });
                kobalt::qt::invoke(
                        qApp,
                        [guard, location, error, finished, lease] {
                            if (guard && guard->lease_ == lease)
                                finished(location, error);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

std::shared_ptr<WebResources> ReaderSession::webResources() const
{
#ifdef KOBALT_WITH_WEBKIT
    if (webKitClient_)
        return webKitClient_->resources();
#endif
    return {};
}

void ReaderSession::intersectingRanges(const QString &start, const QString &end,
                                       QVector<QPair<QString, QString>> ranges,
                                       std::function<void(QVector<int>)> finished)
{
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto latest = newestLayout;
    const auto job = latest->load();
    const auto lease = lease_;
    const bool ready = layoutReady_;
    const auto web = webResources();
    kobalt::qt::invoke(
            engineWorker(),
            [engine, web, guard, job, latest, lease, ready, start, end, ranges = std::move(ranges),
             finished, digest = fingerprint]() mutable {
                EngineJob activity;
                if (!web)
                    for (auto &range : ranges) {
                        range.first = blazeAnchor(*engine, range.first, digest);
                        range.second = blazeAnchor(*engine, range.second, digest);
                    }
                const auto result = ready && latest->load() == job && lease && !lease->revoked()
                        ? (web ? web->intersectingRanges(start, end, ranges)
                               : engine->intersectingRanges(blazeAnchor(*engine, start, digest),
                                                            blazeAnchor(*engine, end, digest),
                                                            ranges))
                        : QVector<int>();
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, lease, result, finished, web] {
                            if (guard) {
                                finished(guard->layoutRevision() == job && guard->lease_ == lease
                                                         && lease && !lease->revoked()
                                                 ? result
                                                 : (web ? QVector<int>{ -1 } : QVector<int>()));
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

bool ReaderSession::currentSourceFrame(quint64 job) const
{
    return revision == job && lease_ && !lease_->revoked();
}

void ReaderSession::annotationPageEdges(std::function<void(AnnotationPageEdges)> finished)
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        if (!webKitClient_ || busy()) {
            finished({});
            return;
        }
        QPointer<ReaderSession> guard(this);
        webKitClient_->annotationPageEdges([guard, job = revision,
                                            finished](AnnotationPageEdges edges) {
            if (guard)
                finished(guard->currentSourceFrame(job) && !guard->busy() ? std::move(edges)
                                                                          : AnnotationPageEdges{});
        });
        return;
    }
#endif
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, finished] {
                EngineJob activity;
                const auto result = engine->annotationPageEdges();
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, result, finished] {
                            if (guard)
                                finished(guard->currentSourceFrame(job) && !guard->running
                                                 ? result
                                                 : AnnotationPageEdges{});
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::annotationTokenAt(QPoint point, std::function<void(AnnotationToken)> finished,
                                      const QString &boundary, bool start)
{
    if (usesWebKit()) {
        wordAt(point, [finished](WordSelection word) {
            AnnotationToken token;
            static_cast<WordSelection &>(token) = std::move(word);
            finished(std::move(token));
        });
        return;
    }
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, point, finished, boundary, start, digest = fingerprint] {
                EngineJob activity;
                const auto anchor = blazeAnchor(*engine, boundary, digest);
                const auto result = boundary.isEmpty() ? engine->annotationTokenAt(point)
                        : anchor.isEmpty()             ? AnnotationToken{}
                                           : engine->annotationDragTokenAt(point, anchor, start);
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, result, finished] {
                            if (guard) {
                                finished(guard->currentSourceFrame(job) && !guard->running
                                                 ? result
                                                 : AnnotationToken());
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::annotationRange(const QString &startTokenStart, const QString &startTokenEnd,
                                    const QString &endTokenStart, const QString &endTokenEnd,
                                    std::function<void(TextRange)> finished, bool endTokenPolicy,
                                    bool startTokenPolicy)
{
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    const auto latest = newest;
    const auto web = webResources();
    kobalt::qt::invoke(
            engineWorker(),
            [engine, web, guard, job, startTokenStart, startTokenEnd, endTokenStart, endTokenEnd,
             finished, endTokenPolicy, startTokenPolicy, latest, digest = fingerprint] {
                EngineJob activity;
                const auto result = web
                        ? (latest->load() == job
                                   ? web->selectionRange({ startTokenStart, startTokenEnd,
                                                           endTokenStart, endTokenEnd })
                                   : TextRange{})
                        : engine->annotationRange(blazeAnchor(*engine, startTokenStart, digest),
                                                  blazeAnchor(*engine, startTokenEnd, digest),
                                                  blazeAnchor(*engine, endTokenStart, digest),
                                                  blazeAnchor(*engine, endTokenEnd, digest),
                                                  endTokenPolicy, startTokenPolicy,
                                                  [latest, job] { return latest->load() == job; });
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, result, finished] {
                            if (guard) {
                                finished(guard->currentSourceFrame(job) ? result : TextRange());
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::annotationRange(const QString &start, const QString &end,
                                    std::function<void(TextRange)> finished)
{
    if (usesWebKit()) {
        textRange(start, end, std::move(finished), false);
        return;
    }
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, start, end, finished, digest = fingerprint] {
                EngineJob activity;
                const auto result = engine->annotationRange(blazeAnchor(*engine, start, digest),
                                                            blazeAnchor(*engine, end, digest));
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, result, finished] {
                            if (guard) {
                                finished(guard->currentSourceFrame(job) ? result : TextRange());
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::textRange(const QString &start, const QString &end,
                              std::function<void(TextRange)> finished, bool withContext)
{
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto latest = newestLayout;
    const auto job = latest->load();
    const auto lease = lease_;
    const bool ready = layoutReady_;
    const auto web = webResources();
    kobalt::qt::invoke(
            engineWorker(),
            [engine, web, guard, job, latest, lease, ready, start, end, finished, withContext,
             digest = fingerprint] {
                EngineJob activity;
                const auto result = ready && latest->load() == job && lease && !lease->revoked()
                        ? (web ? web->textRange(start, end, withContext)
                               : engine->textRange(blazeAnchor(*engine, start, digest),
                                                   blazeAnchor(*engine, end, digest), withContext))
                        : TextRange();
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, lease, result, finished] {
                            if (guard) {
                                finished(guard->layoutRevision() == job && guard->lease_ == lease
                                                         && lease && !lease->revoked()
                                                 ? result
                                                 : TextRange());
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::wordAt(QPoint point, std::function<void(WordSelection)> finished)
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        if (busy() || !webKitClient_) {
            finished({});
            return;
        }
        QPointer<ReaderSession> guard(this);
        webKitClient_->wordAt(point, [guard, job = revision, finished](WordSelection word) {
            if (guard)
                finished(guard->currentSourceFrame(job) && !guard->busy() ? std::move(word)
                                                                          : WordSelection{});
        });
        return;
    }
#endif
    if (running)
        return;
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, point, finished] {
                EngineJob activity;
                const auto result = engine->wordAt(point);
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, result, finished] {
                            if (guard && guard->currentSourceFrame(job) && !guard->running)
                                finished(result);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

bool ReaderSession::canPreviewImage(QPoint point) const
{
    return pageImageAtPoint(frame.image.size(), imageContent().images, point - imageOrigin());
}

QRect ReaderSession::singleImage() const
{
    return pageSingleImage(frame.image.size(), imageContent()).translated(imageOrigin());
}

void ReaderSession::imageAt(QPoint point, std::function<void(QImage)> finished,
                            const QString &resource)
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        const auto scope = webResources();
        const auto address = resource.isEmpty() && webKitClient_
                ? webKitClient_->imageResource(point)
                : resource;
        if (busy() || !scope || address.isEmpty()) {
            finished({});
            return;
        }
        const auto lease = lease_;
        const auto job = revision;
        QPointer<ReaderSession> guard(this);
        qt::invoke(
                engineWorker(),
                [scope, address, lease, job, guard, finished] {
                    const auto image =
                            lease && !lease->revoked() ? scope->image(address.toUtf8()) : QImage();
                    qt::invoke(
                            qApp,
                            [guard, job, lease, image, finished] {
                                if (guard)
                                    finished(guard->currentSourceFrame(job)
                                                             && guard->lease_ == lease
                                                             && !guard->busy()
                                                     ? image
                                                     : QImage());
                            },
                            Qt::QueuedConnection);
                },
                Qt::QueuedConnection);
        return;
    }
#endif
    if (running)
        return;
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, point, finished, resource] {
                EngineJob activity;
                const auto image = engine->imageAt(point, resource);
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, image, finished] {
                            if (guard)
                                finished(guard->currentSourceFrame(job) && !guard->running
                                                 ? image
                                                 : QImage());
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::linkDetails(const QString &source, std::function<void(LinkDetails)> finished,
                                std::function<bool()> current)
{
    if (!lease_ || lease_->revoked())
        return;
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        const auto link =
                std::find_if(frame.links.cbegin(), frame.links.cend(),
                             [&source](const PageLink &entry) { return source == entry.source; });
        if (!webKitClient_ || busy() || link == frame.links.cend()) {
            QTimer::singleShot(0, this, [finished, current] {
                if (!current || current())
                    finished({});
            });
            return;
        }
        QPointer<ReaderSession> guard(this);
        webKitClient_->linkDetails(*link,
                                   [guard, job = revision, finished, current](LinkDetails result) {
                                       if (guard && guard->currentSourceFrame(job) && !guard->busy()
                                           && (!current || current()))
                                           finished(std::move(result));
                                   });
        return;
    }
#endif
    if (running)
        return;
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    const auto stillCurrent = [latest = newest, job, lease = lease_, current] {
        return latest->load() == job && !lease->revoked() && (!current || current());
    };
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, source, finished, stillCurrent] {
                EngineJob activity;
                if (!stillCurrent())
                    return;
                const auto result = engine->linkDetails(source, true, stillCurrent);
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, result, finished, stillCurrent] {
                            if (guard && guard->currentSourceFrame(job) && !guard->running
                                && stillCurrent())
                                finished(result);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

ReaderSession::~ReaderSession()
{
    newestLayout->fetch_add(1);
    cancelPagePreview();
    renderProgressChanged = {};
    if (ownsLease_)
        cancelSource();
    newest->fetch_add(1);
    cancelSearch();
}

void ReaderSession::interruptSearch()
{
    if (searchCancelled) {
        searchCancelled->store(true);
    }
    searchCancelled.reset();
}

void ReaderSession::cancelSearch()
{
    searchQuery.clear();
    searchFinished = {};
    interruptSearch();
}

void ReaderSession::search(const QString &query, std::function<void(SearchBatch)> finished,
                           SearchScope scope, const QString &origin, bool details)
{
    cancelSearch();
    searchWithDetails = details;
    if (query.trimmed().isEmpty() || query.size() > 256 || !finished) {
        return;
    }
    searchScope = scope;
    searchOrigin = origin;
    searchQuery = query.trimmed();
    searchFinished = std::move(finished);
    startPendingSearch();
}

void ReaderSession::startPendingSearch()
{
    if (running || searchCancelled || searchQuery.isEmpty() || !searchFinished) {
        return;
    }
    if (retiring || !lease_ || lease_->revoked() || !frame.error.isEmpty()) {
        cancelSearch();
        return;
    }
    searchCancelled = std::make_shared<std::atomic_bool>(false);
    SearchCursor cursor;
    cursor.prepareWholeBook = renderingMode::countsInBackground();
    searchNext(searchQuery, cursor, 0, revision, searchCancelled, searchFinished, true);
}

void ReaderSession::searchDetails(QVector<SearchHit> hits, SearchScope scope, const QString &origin,
                                  std::function<void(QVector<SearchHit>)> finished)
{
    if (running || retiring || !lease_ || lease_->revoked())
        return;
    if (usesWebKit()) {
        finished(std::move(hits));
        return;
    }
    const auto engine = engine_;
    const auto lease = lease_;
    const auto job = revision;
    const auto latest = newest;
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, lease, job, latest, guard, hits, scope, origin, finished,
             printed = usePublisherPageNumbers] {
                if (lease->revoked() || latest->load() != job)
                    return;
                EngineJob activity;
                if (lease->revoked() || latest->load() != job)
                    return;
                auto result = engine->searchDetails(hits, scope, origin);
                if (printed)
                    for (auto &hit : result)
                        hit.printedPage = engine->printedPageLabel(hit.start);
                kobalt::qt::invoke(
                        qApp,
                        [guard, lease, job, result, finished] {
                            if (guard && guard->lease_ == lease && !lease->revoked()
                                && guard->revision == job && !guard->running)
                                finished(result);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::prepareSearch()
{
    if (usesWebKit())
        return;
    if (running || searchCancelled || !searchQuery.isEmpty() || retiring || !lease_
        || lease_->revoked())
        return;
    searchCancelled = std::make_shared<std::atomic_bool>(false);
    prepareSearchNext(revision, searchCancelled);
}

bool ReaderSession::hasPageSearchBoundary() const
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit())
        return webKitClient_ && webKitClient_->hasPageSearchBoundary();
#endif
    return true;
}

void ReaderSession::prepareSearchNext(quint64 job, std::shared_ptr<std::atomic_bool> cancelled)
{
    const auto engine = engine_;
    const auto lease = lease_;
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, lease, guard, job, cancelled] {
                if (cancelled->load() || !lease || lease->revoked())
                    return;
                EngineJob activity;
                if (cancelled->load() || lease->revoked())
                    return;
                const bool done = engine->prepareSearch();
                kobalt::qt::invoke(
                        qApp,
                        [guard, lease, job, cancelled, done] {
                            if (!guard || cancelled->load() || lease->revoked()
                                || guard->lease_ != lease || guard->revision != job
                                || guard->running)
                                return;
                            if (done)
                                guard->searchCancelled.reset();
                            else
                                guard->prepareSearchNext(job, cancelled);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::searchNext(QString query, SearchCursor cursor, int count, quint64 job,
                               std::shared_ptr<std::atomic_bool> cancelled,
                               std::function<void(SearchBatch)> finished, bool reset)
{
    const auto engine = engine_;
    const auto lease = lease_;
    const auto scope = searchScope;
    const bool details = searchWithDetails;
    const auto origin = searchOrigin;
    const auto latest = newest;
    const bool needsBookPages = cursor.prepareWholeBook && frame.state.contains("book_fraction")
            && !frame.state.value("whole_book_ready").toBool();
    QPointer<ReaderSession> guard(this);
    const auto publish = [guard, query, count, job, cancelled, finished, reset,
                          lease](SearchBatch result) {
        if (!guard || cancelled->load() || !lease || lease->revoked() || guard->lease_ != lease
            || guard->revision != job || guard->running)
            return;
        // Keep the UI subscription after completion so reflow can replace
        // its anchors and details. Eager callers remain one-shot searches.
        if (result.done && guard->searchWithDetails) {
            guard->searchQuery.clear();
            guard->searchFinished = {};
            guard->searchCancelled.reset();
        }
        result.reset = reset;
        finished(result);
        if (guard && !cancelled->load() && !lease->revoked() && !result.done
            && guard->searchCancelled == cancelled && guard->revision == job && !guard->running)
            guard->searchNext(query, result.cursor, count + result.hits.size(), job, cancelled,
                              finished, false);
    };
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit() && webKitClient_) {
        webKitClient_->searchText(query, cursor, scope, reset, cancelled, publish);
        return;
    }
#endif
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, query, cursor, count, job, cancelled, lease, scope, origin, details,
             latest, needsBookPages, publish] {
                if (cancelled->load() || !lease || lease->revoked())
                    return;
                EngineJob activity;
                if (cancelled->load() || lease->revoked())
                    return;
                auto result = engine->searchText(
                        query, cursor, count ? (details ? 32 : 512) : 1, scope, origin, details,
                        [cancelled, lease] { return !cancelled->load() && !lease->revoked(); });
                // Dismissing the search discards hits, but the prepared pagination
                // still belongs to this book and layout until its revision changes.
                const auto currentFrame = [lease, latest, job] {
                    return !lease->revoked() && latest->load() == job;
                };
                if (needsBookPages && currentFrame() && engine->fullDocumentReady())
                    publishPageEstimate(*engine, currentFrame, guard, job, lease);
                kobalt::qt::invoke(
                        qApp, [publish, result] { publish(result); }, Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::completeFrameMarkup(ReaderFrame result, quint64 job,
                                        const std::shared_ptr<SourceLease> &lease,
                                        std::function<void(ReaderFrame)> finished)
{
    if (usesWebKit() || revision != job || lease_ != lease || !lease || lease->revoked()
        || result.image.isNull() || !result.error.isEmpty()) {
        finished(std::move(result));
        return;
    }
    if (result.markup.request == markupRequest_) {
        result.markup.generation = markupGeneration_;
        finished(std::move(result));
        return;
    }
    if (markupRequest_.draftStart.isEmpty()
        && result.markup.request.saved == markupRequest_.saved) {
        result.markup.request = markupRequest_;
        result.markup.generation = markupGeneration_;
        result.markup.draft = {};
        finished(std::move(result));
        return;
    }
    // A close, edit or recolor can change markup while a page is rendering.
    // Correct only its geometry before publishing or advancing a buffered turn.
    // One pending frame and one bounded geometry job remain owned by this chain.
    const auto request = markupRequest_;
    const auto generation = markupGeneration_;
    const auto engine = engine_;
    const auto latest = newest;
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, latest, result = std::move(result), request, generation, job, lease,
             finished]() mutable {
                EngineJob activity;
                if (latest->load() == job && lease && !lease->revoked()) {
                    result.markup = captureFrameMarkup(*engine, request, generation,
                                                       result.image.cacheKey());
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, result = std::move(result), job, lease, finished]() mutable {
                            if (guard) {
                                guard->completeFrameMarkup(std::move(result), job, lease,
                                                           std::move(finished));
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

quint64 ReaderSession::setMarkup(const ReaderMarkupRequest &input)
{
    auto request = input;
    request.sourceFingerprint = fingerprint;
    if (request.saved.size() > 2000) {
        return markupGeneration_;
    }
    const auto valid = [](const QString &anchor) {
        return !anchor.isEmpty() && anchor.size() <= 4096;
    };
    // Draft moves share the already validated saved ranges.
    const bool savedChanged = request.saved != markupRequest_.saved;
    if (savedChanged) {
        for (const auto &range : request.saved) {
            if (!valid(range.start) || !valid(range.end))
                return markupGeneration_;
        }
    }
    if ((!request.draftStart.isEmpty() || !request.draftEnd.isEmpty())
        && (!valid(request.draftStart) || !valid(request.draftEnd))) {
        return markupGeneration_;
    }
    if (savedChanged || request.sourceFingerprint != markupRequest_.sourceFingerprint
        || request.draftStart != markupRequest_.draftStart
        || request.draftEnd != markupRequest_.draftEnd) {
        markupRequest_ = request;
        ++markupGeneration_;
    }
    return markupGeneration_;
}

void ReaderSession::captureMarkup(std::function<void(bool)> finished)
{
    if (running || frame.image.isNull() || !lease_ || lease_->revoked()) {
        finished(false);
        return;
    }
    const auto request = markupRequest_;
    const auto generation = markupGeneration_;
    const auto imageKey = frame.image.cacheKey();
    if (request.saved.isEmpty() && request.draftStart.isEmpty()) {
        frame.markup = {};
        frame.markup.request = request;
        frame.markup.generation = generation;
        frame.markup.imageKey = imageKey;
        finished(true);
        return;
    }
    if (usesWebKit()) {
        QPointer<ReaderSession> guard(this);
        const auto job = revision;
        QVector<QPair<QString, QString>> ranges;
        for (const auto &item : request.saved)
            ranges.append({ item.start, item.end });
        rangeRectGroups(std::move(ranges),
                        [guard, request, generation, imageKey, job,
                         finished](QVector<QVector<QRect>> groups) {
                            if (!guard)
                                return;
                            if (!guard->currentSourceFrame(job) || guard->busy()
                                || guard->markupGeneration_ != generation
                                || groups.size() != request.saved.size()) {
                                finished(false);
                                return;
                            }
                            ReaderMarkupFrame markup;
                            markup.request = request;
                            markup.generation = generation;
                            markup.imageKey = imageKey;
                            for (int i = 0; i < groups.size(); ++i)
                                markup.saved.append({ std::move(groups[i]), request.saved[i].color,
                                                      request.saved[i].style });
                            if (request.draftStart.isEmpty()) {
                                guard->frame.markup = std::move(markup);
                                finished(true);
                                return;
                            }
                            guard->annotationGeometry(
                                    request.draftStart, request.draftEnd,
                                    [guard, generation, job, markup = std::move(markup),
                                     finished](AnnotationGeometry draft) mutable {
                                        const bool current = guard && guard->currentSourceFrame(job)
                                                && !guard->busy()
                                                && guard->markupGeneration_ == generation;
                                        if (current) {
                                            markup.draft = std::move(draft);
                                            guard->frame.markup = std::move(markup);
                                        }
                                        finished(current);
                                    });
                        });
        return;
    }
    const auto engine = engine_;
    const auto job = revision;
    const auto lease = lease_;
    const auto latest = newest;
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, lease, latest, request, generation, imageKey, finished] {
                EngineJob activity;
                const bool prepared = latest->load() == job && lease && !lease->revoked();
                auto result = prepared ? captureFrameMarkup(*engine, request, generation, imageKey)
                                       : ReaderMarkupFrame();
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, lease, result = std::move(result), generation, imageKey,
                         finished, prepared]() mutable {
                            if (!guard) {
                                return;
                            }
                            const bool current = prepared && guard->revision == job
                                    && !guard->running && guard->lease_ == lease && lease
                                    && !lease->revoked() && guard->markupGeneration_ == generation
                                    && guard->frame.image.cacheKey() == imageKey;
                            if (current) {
                                guard->frame.markup = std::move(result);
                            }
                            finished(current);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::annotationGeometry(const QString &start, const QString &end,
                                       std::function<void(AnnotationGeometry)> finished)
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        if (start.startsWith('/') || end.startsWith('/')) {
            QPointer<ReaderSession> guard(this);
            translatePositions({ start, end }, [guard, finished](QStringList mapped) {
                if (guard && mapped.size() == 2 && !mapped[0].isEmpty() && !mapped[1].isEmpty())
                    guard->annotationGeometry(mapped[0], mapped[1], finished);
                else
                    finished({});
            });
            return;
        }
        if (busy() || !webKitClient_) {
            finished({});
            return;
        }
        QPointer<ReaderSession> guard(this);
        webKitClient_->rangeGeometry(
                start, end, [guard, job = revision, finished](AnnotationGeometry geometry) {
                    if (guard)
                        finished(guard->currentSourceFrame(job) && !guard->busy()
                                         ? std::move(geometry)
                                         : AnnotationGeometry{});
                });
        return;
    }
#endif
    if (running) {
        return;
    }
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, start, end, finished, digest = fingerprint] {
                EngineJob activity;
                const auto geometry = engine->annotationGeometry(
                        blazeAnchor(*engine, start, digest), blazeAnchor(*engine, end, digest));
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, geometry, finished] {
                            if (guard && guard->currentSourceFrame(job) && !guard->running) {
                                finished(geometry);
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::rangeRects(const QString &start, const QString &end,
                               std::function<void(QVector<QRect>)> finished)
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        if (start.startsWith('/') || end.startsWith('/')) {
            QPointer<ReaderSession> guard(this);
            translatePositions({ start, end }, [guard, finished](QStringList mapped) {
                if (guard && mapped.size() == 2 && !mapped[0].isEmpty() && !mapped[1].isEmpty())
                    guard->rangeRects(mapped[0], mapped[1], finished);
                else
                    finished({});
            });
            return;
        }
        if (busy() || !webKitClient_) {
            finished({});
            return;
        }
        QPointer<ReaderSession> guard(this);
        webKitClient_->rangeRects(start, end,
                                  [guard, job = revision, finished](QVector<QRect> rects) {
                                      if (guard)
                                          finished(guard->currentSourceFrame(job) && !guard->busy()
                                                           ? std::move(rects)
                                                           : QVector<QRect>{});
                                  });
        return;
    }
#endif
    if (running)
        return;
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, start, end, finished, digest = fingerprint] {
                EngineJob activity;
                const auto result = engine->rangeRects(blazeAnchor(*engine, start, digest),
                                                       blazeAnchor(*engine, end, digest));
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, result, finished] {
                            if (guard && guard->currentSourceFrame(job) && !guard->running)
                                finished(result);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::rangeRects(QVector<QPair<QString, QString>> ranges,
                               std::function<void(QVector<QRect>)> finished)
{
    if (running) {
        return;
    }
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, ranges = std::move(ranges), finished, digest = fingerprint] {
                EngineJob activity;
                QVector<QRect> rectangles;
                for (const auto &range : ranges) {
                    rectangles += engine->rangeRects(blazeAnchor(*engine, range.first, digest),
                                                     blazeAnchor(*engine, range.second, digest));
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, rectangles, finished] {
                            if (guard && guard->currentSourceFrame(job) && !guard->running) {
                                finished(rectangles);
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::rangeRectGroups(QVector<QPair<QString, QString>> ranges,
                                    std::function<void(QVector<QVector<QRect>>)> finished)
{
    if (running) {
        return;
    }
    if (ranges.size() > 2000) {
        finished({});
        return;
    }
    if (usesWebKit()) {
        struct Batch
        {
            QVector<QPair<QString, QString>> ranges;
            QVector<QVector<QRect>> groups;
        };

        auto batch = std::make_shared<Batch>();
        batch->ranges = std::move(ranges);
        batch->groups.reserve(batch->ranges.size());
        auto step = std::make_shared<std::function<void()>>();
        QPointer<ReaderSession> guard(this);
        *step = [guard, job = revision, batch, finished,
                 again = std::weak_ptr<std::function<void()>>(step)] {
            if (!guard)
                return;
            if (!guard->currentSourceFrame(job) || guard->busy()) {
                finished({});
                return;
            }
            const auto index = batch->groups.size();
            if (index == batch->ranges.size()) {
                finished(std::move(batch->groups));
                return;
            }
            const auto &range = batch->ranges[index];
            guard->rangeRects(range.first, range.second,
                              [guard, batch, next = again.lock()](QVector<QRect> rects) {
                                  if (!guard)
                                      return;
                                  batch->groups.append(std::move(rects));
                                  QTimer::singleShot(0, guard, [next] { (*next)(); });
                              });
        };
        (*step)();
        return;
    }
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, ranges = std::move(ranges), finished, digest = fingerprint] {
                EngineJob activity;
                QVector<QVector<QRect>> groups;
                groups.reserve(ranges.size());
                int remaining = 65536;
                for (const auto &range : ranges) {
                    auto rectangles = remaining > 0
                            ? engine->rangeRects(blazeAnchor(*engine, range.first, digest),
                                                 blazeAnchor(*engine, range.second, digest))
                            : QVector<QRect>();
                    if (rectangles.size() > remaining) {
                        rectangles.resize(remaining);
                    }
                    remaining -= rectangles.size();
                    groups.append(std::move(rectangles));
                }
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, groups, finished] {
                            if (guard && guard->currentSourceFrame(job) && !guard->running) {
                                finished(groups);
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::resize(QSize size)
{
    if (size == desiredSize || size.width() < 320 || size.height() < 240)
        return;
    desiredSize = size;
    // Hybrid rendering: another page size goes back to the chapter, as
    // another appearance does in requestAppearance(). Laying out the whole
    // book again would hold up the reader; it follows in the background.
    if (!usesWebKit() && !preview_ && renderingMode::countsInBackground()) {
        quietTurns_ = 0;
        background_->count.store(false);
        fullDocumentPending_ = false;
        desiredChapterMode = 1;
    }
    request(true, RenderReason::PageLayout);
}

int ReaderSession::firstMainPage() const
{
    return qBound(0, frame.state.value("main_text_first").toInt() - 1, qMax(0, bookPages() - 1));
}

int ReaderSession::lastMainPage() const
{
    const int last = frame.state.value("main_text_last").toInt();
    return last > 0 ? qBound(firstMainPage(), last - 1, qMax(0, bookPages() - 1)) : bookPages() - 1;
}

double ReaderSession::mainProgress() const
{
    if (usesWebKit() && frame.mainSourceProgress.ready())
        return frame.mainSourceProgress.value();
    if (firstMainPage() == 0 && lastMainPage() == bookPages() - 1)
        return progressFraction();
    return mainPage() < 0 ? 0 : pageProgressFraction(mainPage(), mainPages());
}

QVector<double> ReaderSession::chapterTicks() const
{
    return frame.chapterTicks;
}

int ReaderSession::mainPercent() const
{
    if (usesWebKit() && frame.mainSourceProgress.ready())
        return qBound(0, int(frame.mainSourceProgress.value() * 100), 100);
    if (firstMainPage() == 0 && lastMainPage() == bookPages() - 1)
        return progressPercent();
    return mainPage() < 0 ? 0 : pageProgressPercent(mainPage(), mainPages());
}

// Resolve only the rows and scrubber positions the interface asks to display.
QString ReaderSession::navigationPrintedPage(int index, bool chapter)
{
    if (usesWebKit() || index < 0 || frame.printedPages.isEmpty() || !layoutReady_ || busy()
        || !lease_)
        return {};
    const auto layout = layoutRevision();
    const bool window = frame.state.contains("book_fraction");
    if (layout != printedLayout_ || window != printedWindow_) {
        printedScreenLabels_.clear();
        printedChapterLabels_.clear();
        printedLayout_ = layout;
        printedWindow_ = window;
    }
    if (!chapter && window)
        return {};
    if (!chapter && index == page())
        return frame.printedPage;
    auto &labels = chapter ? printedChapterLabels_ : printedScreenLabels_;
    const auto found = labels.constFind(index);
    if (found != labels.constEnd())
        return found.value();
    labels.insert(index, {});
    QPointer<ReaderSession> guard(this);
    const auto engine = engine_;
    const auto lease = lease_;
    const auto latest = newestLayout;
    qt::invoke(
            engineWorker(),
            [guard, engine, lease, latest, layout, window, chapter, index] {
                EngineJob activity;
                if (lease->revoked() || latest->load() != layout || engine->partOfBook() != window)
                    return;
                QString position;
                if (chapter) {
                    const auto links = engine->chapters();
                    if (index < links.size())
                        position = engine->chapterBoundaryPosition(links, index);
                } else
                    position = engine->pageStart(index);
                bool deferred = position.isEmpty();
                const auto label = engine->printedPageLabel(position, false, &deferred);
                qt::invoke(
                        qApp,
                        [guard, lease, layout, window, chapter, index, label, deferred] {
                            if (!guard || guard->lease_ != lease || lease->revoked()
                                || guard->layoutRevision() != layout
                                || guard->printedLayout_ != layout
                                || guard->printedWindow_ != window)
                                return;
                            auto &labels = chapter ? guard->printedChapterLabels_
                                                   : guard->printedScreenLabels_;
                            if (deferred)
                                labels.remove(index);
                            else
                                labels.insert(index, label);
                            if (!label.isEmpty() && guard->printedLabelsChanged)
                                guard->printedLabelsChanged();
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
    return {};
}

QString ReaderSession::displayPageLabel(int absolute, const QString &style) const
{
    return bookPageLabel(absolute, firstMainPage(), lastMainPage(), style);
}

QString ReaderSession::displayBookPosition(const QString &style) const
{
    if (!hasBookProgress())
        return {};
    if (bookPages() <= 0 || (usesWebKit() && hasMainTextBoundary()))
        return sourceProgressEstimated()
                ? strings::get("common.estimated_total").arg(strings::percentage(mainPercent()))
                : strings::percentage(mainPercent());
    const auto label = displayPageLabel(bookPage(), style);
    if (mainPage() < 0 || mainPage() >= mainPages())
        return screenLabel(label, usePublisherPageNumbers);
    return strings::get(usePublisherPageNumbers ? "stats.screen_of" : "stats.page_of")
            .arg(label)
            .arg(headerfooter::pageTotal(mainPages(), mainPagesEstimated()));
}

void ReaderSession::chapterBoundaryActions(
        int index, std::function<void(QVector<ChapterBoundaryAction>)> finished)
{
    if (usesWebKit()) {
#ifdef KOBALT_WITH_WEBKIT
        webKitChapterBoundaryActions(index, std::move(finished));
#else
        finished({});
#endif
        return;
    }
    const auto links = frame.chapters;
    if (index < 0 || index >= links.size() || links[index].position.isEmpty() || !lease_)
        return;
    const auto engine = engine_;
    const auto lease = lease_;
    const auto job = revision;
    const QPointer<ReaderSession> guard(this);
    qt::invoke(
            engineWorker(),
            [engine, lease, job, guard, links, index, finished] {
                if (lease->revoked())
                    return;
                EngineJob activity;
                const auto original = engine->mainTextMarks;
                auto hints = engine->mainTextHints();
                bool hintsDeferred = false;
                if (!engine->validMainTextRange(hints.first, hints.second, &hintsDeferred))
                    hints.second.clear();
                QVector<ChapterBoundaryAction> actions;
                for (bool start : { true, false }) {
                    if (hintsDeferred)
                        break;
                    const auto key = start ? "start" : "end";
                    for (bool reset : { false, true }) {
                        bool deferred = false;
                        auto marks = qt::editableObject(original);
                        if (reset) {
                            if (!marks.contains(key))
                                continue;
                            marks.remove(key);
                        } else {
                            const auto &link = links[index];
                            const auto entryStart =
                                    engine->chapterBoundaryPosition(links, index, &deferred);
                            if (entryStart.isEmpty() || deferred)
                                continue;
                            const auto anchor = start
                                    ? entryStart
                                    : engine->afterChapter(links, index, &deferred);
                            if (anchor.isNull() || deferred
                                || (!start
                                    && !engine->validMainTextRange(entryStart, anchor, &deferred)))
                                continue;
                            marks[key] = qt::object({ { "index", index },
                                                      { "title", link.title },
                                                      { "position", link.position },
                                                      { "anchor", anchor } });
                        }
                        const auto anchor = [&marks](const char *side, const QString &fallback) {
                            const auto mark = marks.value(side).toObject();
                            return mark.contains("anchor") ? mark.value("anchor").toString()
                                                           : fallback;
                        };
                        const auto first = anchor("start", hints.first);
                        if (start && !reset && marks.contains("end")) {
                            const auto oldStart =
                                    original.value("start").toObject().value("anchor").toString();
                            // A later start begins a new range, even inside the previous range.
                            const bool startsLater = !oldStart.isEmpty()
                                    && engine->validMainTextRange(oldStart, first, &deferred);
                            const bool fits = startsLater || deferred
                                    || engine->validMainTextRange(
                                            first, anchor("end", hints.second), &deferred);
                            if (deferred)
                                continue;
                            if (startsLater || !fits)
                                marks.remove("end");
                        }
                        if (!engine->validMainTextRange(first, anchor("end", hints.second),
                                                        &deferred))
                            continue;
                        actions.append({ start, reset, [guard, job, original, marks] {
                                            if (!guard || !guard->currentSourceFrame(job)
                                                || guard->mainTextMarks() != original)
                                                return false;
                                            guard->applyChapterMarks(marks);
                                            return true;
                                        } });
                    }
                }
                qt::invoke(
                        qApp,
                        [guard, job, actions, finished] {
                            if (guard && guard->currentSourceFrame(job))
                                finished(actions);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::applyChapterMarks(const QJsonObject &marks)
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit()) {
        webKitMainMarksChanged_ |= mainTextMarks() != marks;
        frame.state["main_text_marks"] = marks;
        desired["main_text_marks"] = marks;
        refreshWebKitMainRange();
        if (updated)
            updated();
        return;
    }
#endif
    frame.state["main_text_marks"] = marks;
    const auto engine = engine_;
    const auto lease = lease_;
    qt::invoke(
            engineWorker(),
            [engine, lease, marks] {
                if (!lease->revoked())
                    engine->mainTextMarks = marks;
            },
            Qt::QueuedConnection);
    request();
}

void ReaderSession::setChapters(QVector<ChapterTarget> contents, QVector<ChapterTarget> graph)
{
    if (usesWebKit())
        return;
    const auto positions = positions_;
    const auto lease = lease_;
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto job = revision;
    kobalt::qt::invoke(
            engineWorker(),
            [engine, guard, job, contents, graph, positions, lease] {
                if (!lease || lease->revoked())
                    return;
                EngineJob activity;
                auto resolved = resolveChapterTargets(*engine, positions, contents, graph);
                engine->setChapters(std::move(resolved.contents), std::move(resolved.graph));
                ReaderFrame result;
                captureChapters(result, *engine);
                kobalt::qt::invoke(
                        qApp,
                        [guard, job, result, lease] {
                            // A later page or layout job captures these chapters itself. This
                            // metadata update must not cancel a search or replace a newer frame.
                            if (!guard || guard->lease_ != lease || lease->revoked()
                                || guard->revision != job || guard->running)
                                return;
                            guard->frame.chapters = result.chapters;
                            guard->frame.chapterPageCount = result.chapterPageCount;
                            guard->frame.chapterGraph = result.chapterGraph;
                            guard->frame.totalWords = result.totalWords;
                            guard->frame.mainWords = result.mainWords;
                            guard->frame.mainTextPagesEstimated = result.mainTextPagesEstimated;
                            guard->frame.contentsSelection = result.contentsSelection;
                            guard->frame.graphSelection = result.graphSelection;
                            for (auto it = result.state.begin(); it != result.state.end(); ++it)
                                guard->frame.state[it.key()] = it.value();
                            if (guard->updated)
                                guard->updated();
                            if (guard)
                                guard->loadImages();
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::loadImages()
{
    if (retiring || running || pendingTurn || loadingImage || !lease_ || lease_->revoked()
        || !openingResult_.ready() || frame.resources.value("pending_images").toInt() == 0
        || !frame.error.isEmpty())
        return;
    loadingImage = true;
    const auto engine = engine_;
    const auto latest = newest;
    const auto job = revision;
    QPointer<ReaderSession> guard(this);
    const auto lease = lease_;
    const auto positions = positions_;
    const auto markup = markupRequest_;
    const auto markupGeneration = markupGeneration_;
    const bool preview = preview_;
    kobalt::qt::invoke(
            engineWorker(),
            [guard, engine, latest, job, lease, preview, positions, markup, markupGeneration,
             printed = usePublisherPageNumbers] {
                EngineJob activity;
                ReaderFrame result;
                bool loaded = false;
                const auto current = [latest, job, lease] {
                    return latest->load() == job && !lease->revoked();
                };
                if (current()) {
                    const bool timing = diagnosticsActive();
                    QElapsedTimer timer;
                    if (timing)
                        timer.start();
                    loaded = engine->loadNextImage();
                    if (loaded && current())
                        result = capture(*engine, positions, false, markup, markupGeneration,
                                         printed);
                    if (loaded && timing)
                        diagnostic("image-load-end",
                                   { { "elapsed_ms", double(timer.elapsed()) },
                                     { "current", current() },
                                     { "failed", !engine->resourceError().isEmpty() } },
                                   false);
                }
                // Every loaded image invalidates page pixels. Refill once the batch is
                // complete, after handing over the current frame, rather than redrawing
                // neighbours that the next image will immediately invalidate.
                const bool refill = loaded && !preview && result.error.isEmpty()
                        && result.resources.value("pending_images").toInt() == 0 && current();
                kobalt::qt::invoke(
                        qApp,
                        [guard, loaded, refill, result = std::move(result), job, lease] {
                            if (!guard) {
                                return;
                            }
                            guard->completeFrameMarkup(
                                    std::move(result), job, lease,
                                    [guard, loaded, refill, job, lease](ReaderFrame result) {
                                        if (!guard || guard->lease_ != lease)
                                            return;
                                        guard->loadingImage = false;
                                        if (lease->revoked())
                                            return;
                                        if (loaded && !guard->running && job == guard->revision) {
                                            guard->frame = result;
                                            if (guard->updated)
                                                guard->updated();
                                        }
                                        if (guard) {
                                            if (refill && job == guard->revision)
                                                guard->resumeIdleWork(1, job);
                                            else if (loaded || job != guard->revision)
                                                guard->loadImages();
                                        }
                                    });
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void ReaderSession::resumeIdleWork(int direction, quint64 job)
{
    if (usesWebKit() || running || pendingTurn || retiring || !currentSourceFrame(job)
        || !frame.error.isEmpty())
        return;
    loadImages();
    if (loadingImage || preview_ || !openingResult_.ready())
        return;
    const auto engine = engine_;
    const auto latest = newest;
    const auto lease = lease_;
    const auto neighbours = std::make_shared<NeighbourJob>(neighbourJobs);
    QPointer<ReaderSession> guard(this);
    kobalt::qt::invoke(
            engineWorker(),
            [engine, latest, direction, job, guard, lease, neighbours, background = background_] {
                EngineJob activity;
                const bool timing = diagnosticsActive();
                QElapsedTimer timer;
                if (timing)
                    timer.start();
                const std::function<bool()> current = [latest, job, lease] {
                    return latest->load() == job && !lease->revoked();
                };
                prepareNeighbours(*engine, direction, current);
                if (timing)
                    diagnostic("neighbours-end",
                               { { "elapsed_ms", double(timer.elapsed()) },
                                 { "completed", current() } },
                               false);
                // Drawing a neighbour can discover deferred images. Publish them now
                // so they load before that page is requested.
                const auto resources = engine->resourceStats();
                const auto cachedPages = engine->cachedPages();
                // Keep the job active until the GUI receives the new slice coordinates.
                QJsonObject coordinates;
                capturePageCoordinates(coordinates, *engine);
                kobalt::qt::invoke(
                        qApp,
                        [guard, resources, cachedPages, coordinates, job, lease, neighbours] {
                            if (!guard || guard->lease_ != lease || guard->running
                                || !guard->currentSourceFrame(job))
                                return;
                            for (auto it = coordinates.begin(); it != coordinates.end(); ++it)
                                guard->frame.state[it.key()] = it.value();
                            guard->frame.resources = resources;
                            guard->frame.state["cached_pages"] = cachedPages;
                            guard->loadImages();
                            if (guard->idle && !guard->running && !guard->loadingImage)
                                guard->idle();
                        },
                        Qt::QueuedConnection);
                // The page estimate and the build of the whole book are not
                // neighbour work: they run after this job has ended, so
                // that the reader does not count as preparing pages for as
                // long as they take.
                // This continuation can land behind a drain marker after
                // the reader closes. Only an active job should own the engine.
                const std::weak_ptr<Engine> weakEngine = engine;
                const quint64 queued = engineWorkRequests();
                kobalt::qt::invoke(
                        engineWorker(),
                        [background, weakEngine, current, guard, job, lease, queued] {
                            const auto engine = weakEngine.lock();
                            if (!engine || !current())
                                return;
                            EngineJob activity;
                            // After the neighbour pages: the documents that
                            // the last turn replaced.
                            engine->releaseRetired();
                            refinePageEstimate(engine, current, guard, job, lease, queued,
                                               background);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

RenderProgress ReaderSession::renderProgress() const
{
    auto result = renderProgress_;
    if (result.active)
        result.elapsedMilliseconds = renderTimer.elapsed();
    return result;
}

void ReaderSession::beginRenderProgress(RenderReason reason)
{
    renderProgress_ = {};
    renderProgress_.active = true;
    renderProgress_.reason = reason;
    renderProgress_.revision = revision;
    renderTimer.start();
    if (renderProgressChanged)
        renderProgressChanged();
}

void ReaderSession::clearRenderProgress()
{
    if (!renderProgress_.active)
        return;
    renderProgress_ = {};
    renderTimer.invalidate();
    if (renderProgressChanged)
        renderProgressChanged();
}

void ReaderSession::request(bool appearanceChange, RenderReason reason)
{
    if (openingPreview_ && appearanceChange) {
        int choice = 0;
        if (desiredSize == openingPreview_->size) {
            const int pixels = desired.value("font_pixels").toInt();
            const auto face = desired.value("font_face").toString();
            auto changed = frame.state;
            if (pixels != frame.state.value("font_pixels").toInt() && pixels >= minimumFontPixels()
                && pixels <= maximumFontPixels()) {
                changed["font_pixels"] = pixels;
                choice = pixels;
            } else if (!face.isEmpty() && face != frame.state.value("font_face").toString()) {
                changed["font_face"] = face;
                choice = -1 - openingPreview_->faces.indexOf(face);
            }
            if (choice && !appearance::same(changed, desired))
                choice = 0;
        }
        openingPreview_->fontChoice.store(choice);
        return;
    }
    cancelPendingTurn();
    turning = false;
    if (appearanceChange) {
        fullDocumentPending_ = false;
        layoutReady_ = false;
        newestLayout->fetch_add(1);
        // Hybrid's switch to the whole book keeps the layout it has timed.
        if (!switchingMode_) {
            layoutClock_.start();
            layoutReadyMilliseconds_ = -1;
            ++layoutStarts_;
            if (!preview_)
                engine_->progress->reset();
        }
        interruptSearch();
    } else {
        cancelSearch();
    }
    ++revision;
    newest->store(revision);
    QPointer<ReaderSession> guard(this);
    if (appearanceChange || renderProgress_.active)
        beginRenderProgress(appearanceChange ? reason : renderProgress_.reason);
    if (!guard)
        return;
    if (!running)
        dispatch();
}

void ReaderSession::dispatch(bool pageTurn, std::function<void()> afterFrame)
{
#ifdef KOBALT_WITH_WEBKIT
    if (usesWebKit())
        return dispatchWebKit();
#endif
    running = true;
    turning = pageTurn;
    const auto positions = positions_;
    const auto markup = markupRequest_;
    const auto markupGeneration = markupGeneration_;
    const auto requested = desired;
    // The prepared document of the whole book is shown with this render.
    const bool keepLayout = std::exchange(keepDestinationLayout, false) && !destination.isEmpty();
    const bool swapToFull =
            !keepLayout && std::exchange(fullDocumentPending_, false) && desiredChapterMode < 0;
    // A ready notification is only a try. Keep it local to this job until
    // adoption succeeds, so a superseded try cannot request a full load.
    const auto chapterMode = desiredChapterMode;
    const auto size = desiredSize;
    const auto sourceAnchor = sourcePositionFromToken(destination, fingerprint);
    const auto anchor = std::exchange(destination, {});
    const int chapter = std::exchange(chapterTarget, -1);
    const auto delta = std::exchange(pageDelta, 0);
    const auto target = std::exchange(pageTarget, -1);
    const double fraction = std::exchange(fractionTarget, -1.0);
    const auto job = revision;
    auto engine = engine_;
    QPointer<ReaderSession> guard(this);
    const auto lease = lease_;
    const auto latest = newest;
    const auto layouts = newestLayout;
    const auto progress = [guard, job, lease, latest, painted = QElapsedTimer(),
                           previousStage = OpeningStage::Styles,
                           previousPercent = -1](OpeningStage stage, int percent) mutable {
        if (latest->load() != job || !lease || lease->revoked())
            return;
        percent = qBound(0, percent, 100);
        const bool changedStage = stage != previousStage;
        if (int(stage) < int(previousStage) || (!changedStage && percent <= previousPercent)) {
            return;
        }
        // Throttle on the worker before queuing GUI work. Phase boundaries and
        // completion stay immediate, as they do while opening a book.
        if (!changedStage && percent != 100 && painted.isValid() && painted.elapsed() < 200) {
            return;
        }
        previousStage = stage;
        previousPercent = percent;
        painted.start();
        kobalt::qt::invoke(
                qApp,
                [guard, job, lease, stage, percent] {
                    if (!guard || guard->revision != job || guard->lease_ != lease || !lease
                        || lease->revoked() || !guard->renderProgress_.active
                        || guard->renderProgress_.revision != job)
                        return;
                    auto &current = guard->renderProgress_;
                    if (current.stage == stage && current.percent == percent)
                        return;
                    current.stage = stage;
                    current.percent = percent;
                    if (guard->renderProgressChanged)
                        guard->renderProgressChanged();
                },
                Qt::QueuedConnection);
    };
    if (diagnosticsActive())
        diagnostic("render-queued", { { "render_id", double(job) }, { "delta", delta } }, false);
    kobalt::qt::invoke(
            engineWorker(),
            [guard, engine, requested, chapterMode, swapToFull, size, anchor, chapter, delta,
             sourceAnchor, target, fraction, job, lease, latest, layouts, progress, positions,
             markup, markupGeneration, afterFrame, printed = usePublisherPageNumbers] {
                EngineJob activity;
                const bool timing = diagnosticsActive();
                QElapsedTimer timer;
                if (timing)
                    timer.start();
                if (timing)
                    diagnostic("render-start",
                               { { "render_id", double(job) },
                                 { "page_turn", delta != 0 },
                                 { "jump", !anchor.isEmpty() || target >= 0 || fraction >= 0 } },
                               delta == 0);
                EngineSlowdownScope slowdown(true, [latest, job, lease] {
                    return latest->load() != job || !lease || lease->revoked();
                });
                const auto before = engine->settingsState();
                const auto oldSize = engine->viewport();
                auto oldPage = engine->page();
                const auto oldImage = engine->cachedImageKey(oldPage);
                int turned = engine->turnTarget(oldPage, delta);
                bool windowTurned = false;
                bool adopted = false;
                ReaderFrame result;
                bool appearanceChanged = false;
                // Turns carry the last requested settings. Only a settings or viewport
                // change needs validation and application; rotation can change the latter
                // without opening the menu.
                // The prepared document can be gone, after a change that
                // this render does not know. Loading the whole book here
                // would make the page turn wait: keep the chapter then.
                // In two columns the whole book can pair the columns otherwise
                // than the chapter. A turn there stays in the chapter; idle
                // time offers the switch again after it.
                const bool readyToSwap = swapToFull && oldSize == size
                        && appearance::same(before, requested) && engine->fullDocumentReady();
                bool continues = true;
                const int spreadTurn =
                        readyToSwap && delta ? engine->preparedSpreadTurn(delta, &continues) : -1;
                // Page numbers address the displayed chapter. Check the requested
                // spread after moving there, while its column pair is still known.
                const bool numberedHandoff = readyToSwap && target >= 0;
                if (numberedHandoff)
                    continues = engine->go(target) && engine->prepareMatchingSpread();
                const bool swap = readyToSwap && continues;
                const int mode = swap ? 0 : chapterMode;
                const bool modeChanged = mode >= 0 && engine->partOfBook() != (mode > 0);
                const bool unchanged =
                        !modeChanged && appearance::same(before, requested) && oldSize == size;
                bool applied = unchanged
                        || (modeChanged
                                    ? engine->setChapterMode(mode > 0, appearance::Patch(requested),
                                                             size, progress,
                                                             [latest, job, lease] {
                                                                 return latest->load() == job
                                                                         && lease
                                                                         && !lease->revoked();
                                                             })
                                    : engine->applyAppearance(appearance::Patch(requested), size,
                                                              progress));
                // The prepared document refused the place on screen. Nothing
                // else was asked: the reader stays with the chapter, and the
                // turn or jump of this render goes on there.
                const bool refused = !applied && swap && modeChanged
                        && appearance::same(before, requested) && oldSize == size;
                // The engine now pages the whole book, unless it refused.
                adopted = swap && modeChanged && !refused;
                if (refused) {
                    applied = true;
                    diagnostic("full-document-refused", { { "render_id", double(job) } },
                               DiagnosticSeverity::Warning);
                }
                if (!applied)
                    result.error = strings::get("error.could_not_update_text");
                else {
                    appearanceChanged = !unchanged && !refused
                            && ((modeChanged && !swap)
                                || !appearance::same(before, engine->settingsState())
                                || oldSize != engine->viewport());
                    if (swap && modeChanged && !refused) {
                        // The same page in the document of the whole book:
                        // a page turn goes on from there as a page turn.
                        oldPage = engine->page();
                        turned = engine->turnTarget(oldPage, delta);
                    }
                    if (!anchor.isEmpty()
                        && !(sourceAnchor.valid()   ? engine->goToLocation(sourceAnchor)
                                     : chapter >= 0 ? engine->goToChapter(chapter, anchor)
                                                    : engine->goTo(anchor)))
                        result.error = strings::get("error.could_not_find_that_passage");
                    else if (target >= 0 && !numberedHandoff)
                        engine->go(target);
                    else if (fraction >= 0)
                        engine->goToFraction(fraction);
                    else if (swap && !refused && spreadTurn >= 0)
                        windowTurned = engine->go(spreadTurn);
                    else if (delta) {
                        const int to = appearanceChanged ? engine->turnTarget(engine->page(), delta)
                                                         : turned;
                        // An engine with the text of only a part of the
                        // book decides each turn itself: the next page can
                        // need text that has no layout yet.
                        if (to == engine->page() || engine->partOfBook())
                            windowTurned = engine->turnInWindow(delta);
                        else
                            engine->go(to);
                    }
                }
                const auto error = result.error;
                // What the render spent before the frame: the appearance, the
                // turn or the jump. The rest is the capture of the frame.
                const double movedMs = timing ? timer.nsecsElapsed() / 1e6 : 0;
                // The panel needs far longer to draw a page than the engine does. Hand
                // the frame over first and prepare the neighbour pages after it.
                QJsonObject captureTimes;
                // Whether idle time drew the page that this render shows.
                const bool imageCached = timing && engine->cachedImageKey(engine->page()) != 0;
                result = capture(*engine, positions, false, markup, markupGeneration, printed,
                                 timing ? &captureTimes : nullptr);
                const double capturedMs = timing ? timer.nsecsElapsed() / 1e6 - movedMs : 0;
                if (!error.isEmpty())
                    result.error = error;
                // A turn into another part of the book is a page turn too.
                // Its page number starts again, so it does not match `turned`.
                if (!appearanceChanged && anchor.isEmpty() && result.error.isEmpty()
                    && qAbs(delta) == 1
                    && ((engine->page() == turned && turned != oldPage) || windowTurned))
                    result.turnDirection = delta;
                if (result.turnDirection && oldImage
                    && engine->preparedDamage(oldImage, result.image.cacheKey(), &result.damage))
                    result.damageFrom = oldImage;
                slowdown.checkpoint();
                if (timing)
                    diagnostic("render-end",
                               { { "render_id", double(job) },
                                 { "emulated_wait_ms", slowdown.addedMilliseconds() },
                                 { "page", engine->page() },
                                 { "cached_pages", engine->cachedPages() },
                                 { "loaded_pages", engine->pages() },
                                 { "resources", result.resources },
                                 { "book_fraction", engine->bookFraction() },
                                 { "move_ms", movedMs },
                                 { "capture_ms", capturedMs },
                                 { "capture", captureTimes },
                                 { "image_cached", imageCached },
                                 { "damage_prepared", result.damageFrom != 0 },
                                 { "elapsed_ms", double(timer.elapsed()) },
                                 { "failed", !result.error.isEmpty() } },
                               result.error.isEmpty() ? DiagnosticSeverity::Activity
                                                      : DiagnosticSeverity::Error);
                else if (!result.error.isEmpty())
                    // Release logging records failed renders only, not every page.
                    diagnostic("render-end", { { "failed", true } }, DiagnosticSeverity::Error);
                result.renderId = job;
                const bool failed = !result.error.isEmpty();
                kobalt::qt::invoke(
                        qApp,
                        [guard, result = std::move(result), job, lease, delta, failed, afterFrame,
                         layouts, adopted,
                         navigating = delta || !anchor.isEmpty() || target >= 0 || fraction >= 0] {
                            // Results of queries that ran before this render
                            // reached the GUI before this frame and describe
                            // the chapter that is still shown. Once the whole
                            // book is adopted, every later result must come
                            // from it. A refused switch keeps the chapter
                            // layout and its results.
                            if (adopted)
                                layouts->fetch_add(1);
                            if (!guard) {
                                return;
                            }
                            guard->completeFrameMarkup(
                                    std::move(result), job, lease,
                                    [guard, job, lease, delta, failed, afterFrame,
                                     navigating](ReaderFrame result) {
                                        if (!guard || guard->lease_ != lease)
                                            return;
                                        guard->running = false;
                                        guard->turning = false;
                                        if (!lease || lease->revoked()) {
                                            guard->clearRenderProgress();
                                            return;
                                        }
                                        // Do not flash intermediate layouts while newer settings wait.
                                        if (job != guard->revision) {
                                            guard->dispatch(false, afterFrame);
                                            return;
                                        }
                                        if (navigating && !failed
                                            && guard->frame.sourceLocation != result.sourceLocation)
                                            guard->deferredOpeningSource_ = {};
                                        guard->frame = result;
                                        // Explicit mode is pending intent, not the mode of
                                        // completed frames. Later requests use that frame.
                                        guard->desiredChapterMode = -1;
                                        if (diagnosticsActive())
                                            diagnostic("frame-ready",
                                                       { { "render_id", double(job) },
                                                         { "page", guard->page() } },
                                                       false);
                                        // A rejected jump or appearance edit can retain a
                                        // usable layout while reporting the command error.
                                        guard->layoutReady_ = !result.image.isNull()
                                                && result.state.value("pages").toInt() > 0;
                                        // This is the latest request. Keep the values the engine
                                        // resolved, including the pixel gap for the new font size.
                                        guard->desired = result.state;
                                        if (failed)
                                            guard->cancelPendingTurn();
                                        guard->clearRenderProgress();
                                        if (!guard || guard->lease_ != lease)
                                            return;
                                        if (afterFrame && !lease->revoked()) {
                                            afterFrame();
                                            if (!guard || guard->lease_ != lease || guard->running
                                                || guard->revision != job)
                                                return;
                                        }
                                        if (guard->updated)
                                            guard->updated();
                                        if (guard) {
                                            guard->startPendingSearch();
                                        }
                                        // Let the event loop compose this frame before starting the buffered
                                        // turn. The callback can open controls, change layout or close first.
                                        if (guard && guard->pendingTurn && guard->revision == job) {
                                            QTimer::singleShot(0, guard, [guard, job, lease] {
                                                if (!guard || guard->lease_ != lease
                                                    || guard->revision != job)
                                                    return;
                                                const int direction =
                                                        std::exchange(guard->pendingTurn, 0);
                                                if (direction && guard->canTurn()
                                                    && !guard->turn(direction)
                                                    && guard->turnBoundary)
                                                    guard->turnBoundary(direction);
                                                if (guard && guard->revision == job)
                                                    guard->resumeIdleWork(0, job);
                                            });
                                        }
                                        // Start refill after the GUI has painted this frame. Drawing and
                                        // comparing future pages must not compete with the requested paint.
                                        if (guard && !guard->pendingTurn && !failed)
                                            guard->resumeIdleWork(delta, job);
                                    });
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}
} // namespace kobalt
