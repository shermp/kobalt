#include "book_client.h"
#include "publication/source_position.h"
#include "render/page_content.h"
#include <QUrl>

#ifdef KOBALT_WITH_WEBKIT
#  include "engine/engine_worker.h"
#  include "font_config.h"
#  include "publication/source_lease.h"
#  include "support/diagnostics.h"
#  include "support/qt_compat.h"
#  include "platforms/webkit/socket-spike/frame-pool.h"
#  include "platforms/webkit/socket-spike/inherited-process.h"
#  include "platforms/webkit/socket-spike/user-style.h"

#  include <QCoreApplication>
#  include <QLocalSocket>
#  include <QPointer>
#  include <QProcessEnvironment>
#  include <QMap>
#  include <QTimer>
#  include <algorithm>
#  include <cerrno>
#  include <cmath>
#  include <limits>
#  include <signal.h>
#  include <sys/socket.h>
#  include <time.h>

namespace kobalt {
namespace webkit {
namespace {
struct CloseQueue
{
    unsigned active = 0;
    QVector<BookClient::Post> waiters;
};

CloseQueue &closingBooks()
{
    static CloseQueue queue;
    return queue;
}

void releaseClosingSource(Source source, BookClient::Post finished = {})
{
    qt::invoke(
            engineWorker(),
            [source = std::move(source), finished]() mutable {
                source = {};
                qt::invoke(
                        qApp,
                        [finished] {
                            if (finished)
                                finished();
                            auto &queue = closingBooks();
                            if (--queue.active == 0) {
                                for (const auto &callback : std::exchange(queue.waiters, {}))
                                    callback();
                            }
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

Page errorPage(const QString &error)
{
    Page failure;
    failure.error = error;
    return failure;
}

qint64 monotonicUs()
{
    timespec now{};
    return clock_gettime(CLOCK_MONOTONIC, &now) == 0
            ? qint64(now.tv_sec) * 1000000 + now.tv_nsec / 1000
            : 0;
}
} // namespace

void Source::indexSpine()
{
    uriIndices.clear();
    hrefIndices.clear();
    printedSpineItems.clear();
    chapterTargets.clear();
    chapterRows.clear();
    for (int i = 0; i < spine.size(); ++i) {
        if (!hrefIndices.contains(spine[i])) {
            hrefIndices.insert(spine[i], i);
            if (!printedPages.value(spine[i]).isEmpty())
                printedSpineItems.append(i);
        }
        if (i < uris.size() && !uriIndices.contains(uris[i]))
            uriIndices.insert(uris[i], i);
    }
    if (chapters.size() > maximumChapterEntries)
        return;
    for (const auto &link : chapters) {
        auto uri = QUrl::fromEncoded(link.position.toUtf8(), QUrl::StrictMode);
        const auto fragment = uri.fragment(QUrl::FullyDecoded);
        const bool valid = uri.isValid() && !uri.hasQuery()
                && fragment.toUtf8().size() <= int(spike::maxFragmentBytes)
                && !fragment.contains(QChar(0));
        uri.setFragment(QString());
        const int item = valid ? uriIndices.value(uri.toEncoded(), -1) : -1;
        if (item >= 0)
            chapterRows[item].append(chapterTargets.size());
        chapterTargets.append({ item, fragment });
    }
}

struct BookClient::Transport
{
    InheritedProcess child;
    QLocalSocket socket;
    QTimer deadline, retry, queryDeadline;
    std::string input;
    int inherited = -1;
    pid_t group = 0;
    qint64 requestedUs = 0, submittedUs = 0;
};

BookClient::BookClient(QString executable, Source source, QSize capacity)
    : QObject(qApp),
      transport_(new Transport),
      executable_(std::move(executable)),
      source_(std::move(source)),
      capacity_(capacity),
      measure_(qgetenv("KOBALT_WPE_PERF") == "1"),
      pool_(new FramePool(source_.lease->generation(), capacity.width(), capacity.height()))
{
    if (source_.hrefIndices.isEmpty())
        source_.indexSpine();
    sourceWords_.fill(-1, source_.spine.size());
    chapterStarts_.resize(source_.chapterTargets.size());
    for (int i = 0; i < source_.chapterTargets.size(); ++i) {
        const auto &target = source_.chapterTargets[i];
        if (target.item < 0)
            chapterStarts_[i] = Query<double>::unsupported({});
        else if (target.fragment.isEmpty())
            chapterStarts_[i] = source_.progress.boundary(target.item, 0, false);
    }
    auto &io = *transport_;
    io.deadline.setSingleShot(true);
    io.retry.setSingleShot(true);
    io.queryDeadline.setSingleShot(true);
    connect(&io.queryDeadline, &QTimer::timeout, this,
            [this] { fail(QStringLiteral("WebKit word lookup timed out")); });
    connect(&io.retry, &QTimer::timeout, this, [this] { submit(); });
    connect(&io.deadline, &QTimer::timeout, this, [this] {
        if (closing_)
            stopProcess();
        else
            fail(QStringLiteral("WebKit renderer timed out"));
    });
    connect(&io.socket, &QLocalSocket::readyRead, this, [this] { receive(); });
    connect(&io.socket, &QLocalSocket::stateChanged, this,
            [this](QLocalSocket::LocalSocketState state) {
                if (state == QLocalSocket::UnconnectedState && !closing_)
                    fail(QStringLiteral("WebKit renderer disconnected"));
            });
    connect(&io.child, &QProcess::started, this, [this] {
        auto &io = *transport_;
        if (io.inherited >= 0) {
            ::close(io.inherited);
            io.inherited = -1;
        }
#  if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        io.group = pid_t(io.child.pid());
#  else
        io.group = pid_t(io.child.processId());
#  endif
        if (closing_ || failed_)
            return stopProcess();
        greeting_ = true;
        std::string hello;
        spike::put(hello, pool_->generation, 8);
        spike::put(hello, pool_->capacity, 4);
        send(spike::PoolHello, hello);
    });
    connect(&io.child,
            static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished), this,
            [this](int, QProcess::ExitStatus) {
                stopProcess();
                if (!closing_)
                    fail(QStringLiteral("WebKit renderer exited"));
                settled();
            });
#  if QT_VERSION < QT_VERSION_CHECK(5, 6, 0)
    connect(&io.child, static_cast<void (QProcess::*)(QProcess::ProcessError)>(&QProcess::error),
#  else
    connect(&io.child, &QProcess::errorOccurred,
#  endif
            this, [this](QProcess::ProcessError error) {
                if (error != QProcess::FailedToStart)
                    return;
                if (!closing_)
                    fail(QStringLiteral("WebKit renderer could not start"));
                settled();
            });
}

BookClient::~BookClient()
{
    if (transport_->inherited >= 0)
        ::close(transport_->inherited);
}

void BookClient::start()
{
    if (!pool_->valid())
        return fail(QStringLiteral("Could not allocate WebKit frame pool"));
    auto &io = *transport_;
    int descriptors[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, descriptors))
        return fail(QStringLiteral("Could not create WebKit control socket"));
    // Qt owns the parent descriptor once it adopts it. Keep audit numbers
    // above the range normally opened during the child dynamic load.
    const int parent = fcntl(descriptors[0], F_DUPFD_CLOEXEC, 80);
    ::close(descriptors[0]);
    io.inherited = descriptors[1];
    const int sentinel = parent >= 0 ? fcntl(parent, F_DUPFD_CLOEXEC, 90) : -1;
    if (parent < 0 || sentinel < 0) {
        if (parent >= 0)
            ::close(parent);
        return fail(QStringLiteral("Could not reserve WebKit descriptors"));
    }
    if (!io.socket.setSocketDescriptor(parent, QLocalSocket::ConnectedState,
                                       QIODevice::ReadWrite)) {
        ::close(sentinel);
        ::close(parent);
        return fail(QStringLiteral("Could not attach WebKit control socket"));
    }
    io.child.passDescriptors({ { io.inherited, pool_->descriptor(0), pool_->descriptor(1) } },
                             true);
    const QStringList args{ QString::number(io.inherited),
                            QString::number(parent),
                            QString::number(sentinel),
                            QString::number(pool_->descriptor(0)),
                            QString::number(pool_->descriptor(1)),
                            QString::number(pool_->capacity) };
    io.child.setProcessChannelMode(QProcess::ForwardedChannels);
    if (source_.fonts) {
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("KOBALT_WPE_FONTCONFIG_FILE", source_.fonts->path());
        environment.insert("FONTCONFIG_FILE", source_.fonts->path());
        io.child.setProcessEnvironment(environment);
    }
    io.child.start(executable_, args);
    ::close(sentinel);
}

Location BookClient::destination(const QString &token, const QByteArray &fingerprint,
                                 QString *fragment) const
{
    const auto anchor = sourcePositionFromToken(token, fingerprint);
    if (anchor.valid())
        return contains(anchor) ? anchor : Location{};
    if (!token.startsWith(QStringLiteral("kobalt-epub://book-"))
        || token.size() > int(spike::maxBookHref + spike::maxFragmentBytes))
        return {};
    auto uri = QUrl::fromEncoded(token.toUtf8(), QUrl::StrictMode);
    if (!uri.isValid() || uri.hasQuery())
        return {};
    const auto id = uri.fragment(QUrl::FullyDecoded);
    if (id.toUtf8().size() > int(spike::maxFragmentBytes) || id.contains(QChar(0)))
        return {};
    uri.setFragment(QString());
    const auto index = source_.uriIndices.value(uri.toEncoded(), -1);
    if (index < 0)
        return {};
    if (fragment)
        *fragment = id;
    Location location;
    location.href = source_.spine[index];
    return location;
}

void BookClient::linkDetails(const PageLink &link, std::function<void(LinkDetails)> finished)
{
    LinkDetails details{ LinkKind::Passage, {}, link.source, {}, {}, {} };
    QString fragment;
    const auto location = destination(link.source, {}, &fragment);
    if (link.kind != LinkKind::Footnote || !location.valid() || fragment.isEmpty()) {
        QTimer::singleShot(0, this, [finished, details] { finished(details); });
        return;
    }
    qt::invoke(
            engineWorker(),
            [scope = source_.resources, member = location.href, fragment, finished,
             details]() mutable {
                details.html = scope->noteHtml(member, fragment);
                if (!details.html.isEmpty())
                    details.kind = LinkKind::Footnote;
                qt::invoke(qApp, [finished, details] { finished(details); }, Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void BookClient::wordAt(QPoint point, std::function<void(WordSelection)> finished)
{
    if (!displayed_.viewport.content.contains(point)) {
        finished({});
        return;
    }
    point = displayed_.viewport.toContent(point);
    std::string data;
    spike::put(data, unsigned(point.x()), 2);
    spike::put(data, unsigned(point.y()), 2);
    startQuery(spike::BookWordAt, std::move(data),
               [finished](QueryReply reply) { finished(std::move(reply.word)); });
}

void BookClient::annotationPageEdges(std::function<void(AnnotationPageEdges)> finished)
{
    const auto page = displayed_;
    const auto digest = source_.resources->fingerprint();
    QPointer<BookClient> guard(this);
    qt::invoke(
            engineWorker(),
            [scope = source_.resources, page, digest, guard, finished] {
                auto words = scope->pageWords(sourcePositionToken(page.anchor, digest),
                                              sourcePositionToken(page.pageEnd, digest));
                qt::invoke(
                        qApp,
                        [guard, page, words = std::move(words), finished] {
                            if (!guard || guard->closing_
                                || !(guard->displayed_.revision == page.revision)) {
                                finished({});
                                return;
                            }
                            if (words.first.text.isEmpty() || words.second.text.isEmpty()) {
                                finished({});
                                return;
                            }
                            auto edges = std::make_shared<AnnotationPageEdges>();
                            static_cast<WordSelection &>(edges->first) = words.first;
                            static_cast<WordSelection &>(edges->last) = words.second;
                            edges->continuesBefore = page.pages.chapterPage.ready()
                                    && (page.pages.chapterPage.value() > 0 || page.before);
                            edges->continuesAfter = page.pages.chapterPage.ready()
                                    && page.pages.chapterPages.ready()
                                    && (page.pages.chapterPage.value() + 1
                                                < page.pages.chapterPages.value()
                                        || page.after);
                            guard->rangeGeometry(
                                    words.first.start, words.first.end,
                                    [guard, page, edges, finished](AnnotationGeometry first) {
                                        if (!guard || guard->closing_
                                            || !(guard->displayed_.revision == page.revision)) {
                                            finished({});
                                            return;
                                        }
                                        edges->first.rectangles = std::move(first.rectangles);
                                        edges->start = first.start;
                                        edges->vertical = first.vertical;
                                        edges->columns = qMax(1, int(page.appearance.columns));
                                        guard->rangeGeometry(edges->last.start, edges->last.end,
                                                             [guard, page, edges,
                                                              finished](AnnotationGeometry last) {
                                                                 if (!guard || guard->closing_
                                                                     || !(guard->displayed_.revision
                                                                          == page.revision)) {
                                                                     finished({});
                                                                     return;
                                                                 }
                                                                 edges->last.rectangles =
                                                                         std::move(last.rectangles);
                                                                 edges->end = last.end;
                                                                 edges->vertical |= last.vertical;
                                                                 finished(std::move(*edges));
                                                             });
                                    });
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

QString BookClient::imageResource(QPoint point) const
{
    for (const auto &image : displayed_.images)
        if (image.second.contains(point))
            return image.first;
    return {};
}

void BookClient::rangeRects(const QString &start, const QString &end,
                            std::function<void(QVector<QRect>)> finished)
{
    rangeGeometry(start, end, [finished](AnnotationGeometry geometry) {
        finished(std::move(geometry.rectangles));
    });
}

void BookClient::rangeGeometry(const QString &start, const QString &end,
                               std::function<void(AnnotationGeometry)> finished)
{
    const auto &digest = source_.resources->fingerprint();
    auto first = sourcePositionFromToken(start, digest);
    auto last = sourcePositionFromToken(end, digest);
    const int from = source_.hrefIndices.value(first.href, -1);
    const int to = source_.hrefIndices.value(last.href, -1);
    const int current = displayed_.spineIndex;
    if (!first.valid() || !last.valid() || from < 0 || to < from || current < from || current > to
        || first.offset < 0 || last.offset < 0) {
        finished({});
        return;
    }
    if (current > from) {
        first.path.clear();
        first.offset = -1;
    }
    if (current < to) {
        last.path.clear();
        last.offset = -1;
    }
    const auto encode = [](const Location &location, std::string &bytes) {
        spike::BookAnchor anchor;
        anchor.path.assign(location.path.begin(), location.path.end());
        anchor.offset = location.offset;
        anchor.after = location.after;
        anchor.append(bytes);
    };
    std::string data, firstBytes;
    encode(first, firstBytes);
    spike::put(data, firstBytes.size(), 2);
    data += firstBytes;
    encode(last, data);
    startQuery(spike::BookRangeRects, std::move(data),
               [finished](QueryReply reply) { finished(std::move(reply.range)); });
}

void BookClient::sourceBoundary(const QString &target, bool filtered,
                                std::function<void(Query<double>)> finished)
{
    QString fragment;
    const auto anchor = destination(target, source_.resources->fingerprint(), &fragment);
    const int index = source_.hrefIndices.value(anchor.href, -1);
    if (!anchor.valid() || index < 0) {
        finished(Query<double>::unsupported(QStringLiteral("The source boundary is unavailable")));
        return;
    }
    if (fragment.isEmpty() && anchor.offset == -1 && anchor.path.isEmpty()) {
        finished(source_.progress.boundary(index, 0, filtered));
        return;
    }
    QVector<int> rows;
    if (!fragment.isEmpty()) {
        for (const int row : source_.chapterRows.value(index)) {
            if (source_.chapterTargets[row].fragment != fragment)
                continue;
            const auto proof = chapterStarts_[row];
            if (proof.ready()) {
                const auto raw = source_.progress.at(proof.value(), false);
                finished(raw.valid()
                                 ? source_.progress.boundary(raw.spineIndex, raw.fraction, filtered)
                                 : Query<double>::unsupported(
                                           QStringLiteral("The source boundary is unavailable")));
                return;
            }
            if (proof.state() == QueryState::Unsupported) {
                finished(proof);
                return;
            }
            rows.append(row);
        }
    }
    sourceExtent(target, [this, index, rows, filtered, finished](auto source) {
        // Manual ToC boundaries and chapter selection own the same source proof.
        // A boundary learned between marker batches must survive their cancellation.
        if (source.ready() || source.state() == QueryState::Unsupported) {
            const auto proof = source.ready()
                    ? source_.progress.boundary(index, source.value().fraction(), false)
                    : Query<double>::unsupported(source.reason());
            for (const int row : rows)
                chapterStarts_[row] = proof;
        }
        if (source.ready())
            finished(source_.progress.boundary(index, source.value().fraction(), filtered));
        else if (source.state() == QueryState::Unsupported)
            finished(Query<double>::unsupported(source.reason()));
        else
            finished(Query<double>::pending({ source_.lease->generation(), 0 }));
    });
}

void BookClient::defaultMainBounds(bool filtered,
                                   std::function<void(Query<double>, Query<double>)> finished)
{
    if (closing_ || failed_ || source_.lease->revoked())
        return;
    if (defaultMainReady_ || !hasDefaultMainBounds()) {
        const auto project = [this, filtered](double fraction) {
            const auto target = source_.progress.at(fraction, false);
            return target.valid()
                    ? source_.progress.boundary(target.spineIndex, target.fraction, filtered)
                    : Query<double>::unsupported(
                              QStringLiteral("Main-text progress is unavailable"));
        };
        finished(project(defaultMainFirst_), project(defaultMainAfter_));
        return;
    }
    auto positions = source_.mainStarts;
    positions.append(source_.mainEnds);
    if (positions.size() > WebResources::maximumMainTextHints) {
        finished(Query<double>::unsupported(QStringLiteral("Too many main-text hints")),
                 Query<double>::unsupported(QStringLiteral("Too many main-text hints")));
        return;
    }
    if (!source_.progress.valid()) {
        const auto unavailable =
                Query<double>::unsupported(QStringLiteral("Main-text progress is unavailable"));
        finished(unavailable, unavailable);
        return;
    }
    if (defaultMainProofs_.size() != positions.size())
        defaultMainProofs_.resize(positions.size());
    const auto starts = source_.mainStarts.size();
    QPointer<BookClient> guard(this);
    using Unknown = QVector<QPair<bool, int>>;
    const auto next = [guard, positions, starts, filtered,
                       finished](auto self, int index, double first, double after, bool foundStart,
                                 Unknown unknown) -> void {
        if (!guard || guard->closing_ || guard->failed_ || guard->source_.lease->revoked())
            return;
        if (index == starts && !foundStart)
            first = 0;
        if (index == positions.size()) {
            if (guard->defaultMainReady_) {
                guard->defaultMainBounds(filtered, finished);
                return;
            }
            bool pending = false;
            for (const auto &candidate : unknown) {
                const int item = candidate.second;
                const auto low = guard->source_.progress.boundary(item, 0, false);
                const auto high = guard->source_.progress.boundary(item + 1, 0, false);
                // A later hint cannot displace an already proved earlier boundary.
                // An end wholly before the body cannot become its excluded passage.
                if (item < 0 || !low.ready() || !high.ready()
                    || (candidate.first ? !foundStart || low.value() < first
                                        : high.value() > first && low.value() < after)) {
                    pending = true;
                    break;
                }
            }
            if (pending) {
                const auto waiting =
                        Query<double>::pending({ guard->source_.lease->generation(), 0 });
                finished(waiting, waiting);
            } else {
                guard->defaultMainFirst_ = first < after ? first : 0;
                guard->defaultMainAfter_ = first < after ? after : 1;
                guard->defaultMainReady_ = true;
                guard->defaultMainBounds(filtered, finished);
            }
            return;
        }
        auto resolved = [guard, self, index, starts, positions, first, after, foundStart,
                         unknown](auto value) mutable {
            if (!guard)
                return;
            // Default metadata owns its learned proofs. General source-result
            // eviction must not make an already visited boundary unknown again.
            if (value.ready() || value.state() == QueryState::Unsupported)
                guard->defaultMainProofs_[index] = value;
            if (!value.ready()) {
                if (value.state() != QueryState::Unsupported)
                    unknown.append(
                            qMakePair(index < starts, guard->sourceItemIndex(positions[index])));
            } else if (index < starts) {
                if (value.value() < 1) {
                    first = qMin(first, value.value());
                    foundStart = true;
                }
            } else if (value.value() > first)
                after = qMin(after, value.value());
            qt::later(0, guard, [self, index, first, after, foundStart, unknown] {
                self(self, index + 1, first, after, foundStart, unknown);
            });
        };
        const auto cached = guard->defaultMainProofs_[index];
        if (cached.ready() || cached.state() == QueryState::Unsupported)
            resolved(cached);
        else
            guard->sourceBoundary(positions[index], false, resolved);
    };
    next(next, 0, starts ? 1.0 : 0.0, 1.0, false, {});
}

void BookClient::sourceExtent(const QString &target,
                              std::function<void(Query<retained::SourceExtent>)> finished)
{
    QString fragment;
    const auto anchor = destination(target, source_.resources->fingerprint(), &fragment);
    if (!anchor.valid()) {
        finished(Query<retained::SourceExtent>::unsupported(
                QStringLiteral("The source position is unavailable")));
        return;
    }
    const auto pending = Query<retained::SourceExtent>::pending({ source_.lease->generation(), 0 });
    if (complete_ || closing_ || failed_) {
        finished(pending);
        return;
    }
    const auto cached = sourceBoundaries_.constFind(target);
    if (cached != sourceBoundaries_.cend()) {
        sourceBoundaryOrder_.removeAll(target);
        sourceBoundaryOrder_.append(target);
        finished(*cached);
        return;
    }
    if (anchor.href != displayed_.anchor.href) {
        finished(pending);
        return;
    }
    if (fragment.isEmpty() && anchor.offset == -1 && anchor.path.isEmpty()
        && displayed_.source.valid()) {
        const auto source = Query<retained::SourceExtent>::exact(
                { true, 0, displayed_.source.total }, { source_.lease->generation(), 0 });
        rememberSourceExtent(target, source);
        finished(source);
        return;
    }
    const auto resolved = [this, target, pending, finished](auto markers) {
        if (markers.size() != 1) {
            finished(pending);
            return;
        }
        const auto source = markers[0].source.valid()
                ? Query<retained::SourceExtent>::exact(markers[0].source,
                                                       { source_.lease->generation(), 0 })
                : Query<retained::SourceExtent>::unsupported(
                          QStringLiteral("The source position is unavailable"));
        rememberSourceExtent(target, source);
        finished(source);
    };
    if (fragment.isEmpty())
        sourceAnchors({ anchor }, resolved);
    else
        sourceFragmentExtents({ fragment }, [this, target, pending, finished](auto values) {
            if (values.size() != 1) {
                finished(pending);
                return;
            }
            rememberSourceExtent(target, values[0]);
            finished(values[0]);
        });
}

void BookClient::sourceFragmentExtents(
        const QStringList &fragments,
        std::function<void(QVector<Query<retained::SourceExtent>>)> finished)
{
    if (fragments.isEmpty() || fragments.size() > int(spike::maxSourceMarkers) || complete_
        || closing_ || failed_ || !displayed_.source.valid()) {
        finished({});
        return;
    }
    QVector<Query<retained::SourceExtent>> values(fragments.size());
    QVector<int> missing;
    QStringList requested, keys;
    for (int i = 0; i < fragments.size(); ++i) {
        auto uri = QUrl::fromEncoded(source_.uris.value(displayed_.spineIndex));
        uri.setFragment(fragments[i].isEmpty() ? QString() : fragments[i]);
        const auto key = uri.toString(QUrl::FullyEncoded);
        keys.append(key);
        const auto cached = sourceBoundaries_.constFind(key);
        if (cached != sourceBoundaries_.cend())
            values[i] = *cached;
        else if (fragments[i].isEmpty())
            values[i] = Query<retained::SourceExtent>::exact({ true, 0, displayed_.source.total },
                                                             { source_.lease->generation(), 0 });
        else {
            missing.append(i);
            requested.append(fragments[i]);
        }
    }
    if (missing.isEmpty()) {
        finished(values);
        return;
    }
    sourceMarkers(requested, [this, values, keys, missing, finished](auto markers) mutable {
        if (markers.size() != missing.size()) {
            finished({});
            return;
        }
        for (int i = 0; i < markers.size(); ++i) {
            const auto source = markers[i].source;
            const auto value = source.valid()
                    ? Query<retained::SourceExtent>::exact(source,
                                                           { source_.lease->generation(), 0 })
                    : Query<retained::SourceExtent>::unsupported(
                              QStringLiteral("The source position is unavailable"));
            values[missing[i]] = value;
            rememberSourceExtent(keys[missing[i]], value);
        }
        finished(values);
    });
}

void BookClient::chapterSelection(std::function<void(ChapterSelection)> finished)
{
    if (!displayed_.source.valid() || complete_ || closing_ || failed_
        || source_.lease->revoked()) {
        finished({});
        return;
    }
    QVector<int> pending;
    for (const int row : source_.chapterRows.value(displayed_.spineIndex))
        if (!chapterStarts_[row].ready() && chapterStarts_[row].state() != QueryState::Unsupported)
            pending.append(row);
    QPointer<BookClient> guard(this);
    const auto revision = displayed_.revision;
    const auto next = [guard, revision, pending, finished](auto self, int offset) -> void {
        if (!guard || guard->complete_ || guard->closing_ || guard->failed_
            || guard->source_.lease->revoked() || !(guard->displayed_.revision == revision)) {
            finished({});
            return;
        }
        if (offset < pending.size()) {
            const int count = qMin(int(spike::maxSourceMarkers), int(pending.size()) - offset);
            QStringList fragments;
            for (int i = 0; i < count; ++i)
                fragments.append(guard->source_.chapterTargets[pending[offset + i]].fragment);
            guard->sourceFragmentExtents(
                    fragments,
                    [guard, revision, pending, offset, count, self, finished](auto values) {
                        if (!guard || values.size() != count || guard->complete_
                            || !(guard->displayed_.revision == revision)) {
                            finished({});
                            return;
                        }
                        for (int i = 0; i < count; ++i) {
                            const int row = pending[offset + i];
                            guard->chapterStarts_[row] = values[i].ready()
                                    ? guard->source_.progress.boundary(guard->displayed_.spineIndex,
                                                                       values[i].value().fraction(),
                                                                       false)
                                    : Query<double>::unsupported(values[i].reason());
                        }
                        qt::later(0, guard, [self, offset, count] { self(self, offset + count); });
                    });
            return;
        }
        const auto current = guard->source_.progress.boundary(
                guard->displayed_.spineIndex, guard->displayed_.source.fraction(), false);
        ChapterSelection result;
        double before = -1, after = 2;
        if (current.ready()) {
            for (int i = 0; i < guard->chapterStarts_.size(); ++i) {
                const auto start = guard->chapterStarts_[i];
                if (!start.ready())
                    continue;
                if (start.value() <= current.value() && start.value() >= before) {
                    result.current = i; // Equal positions retain the last row, as Blaze does.
                    before = start.value();
                } else if (start.value() > current.value() && start.value() < after) {
                    result.next = i;
                    after = start.value();
                }
            }
            const int firstItem =
                    result.current < 0 ? -1 : guard->source_.chapterTargets[result.current].item;
            const int nextItem = result.next < 0 ? guard->source_.spine.size()
                                                 : guard->source_.chapterTargets[result.next].item;
            for (int i = 0; i < guard->chapterStarts_.size(); ++i) {
                if (guard->chapterStarts_[i].ready()
                    || guard->chapterStarts_[i].state() == QueryState::Unsupported)
                    continue;
                const int item = guard->source_.chapterTargets[i].item;
                if (item >= firstItem && item <= guard->displayed_.spineIndex)
                    result.current = -1;
                if (item >= guard->displayed_.spineIndex && item <= nextItem)
                    result.next = -1;
            }
        }
        finished(result);
    };
    next(next, 0);
}

bool BookClient::chapterUsesSpinePages(ChapterSelection selection) const
{
    if (closing_ || failed_ || selection.current < 0
        || selection.current >= source_.chapterTargets.size())
        return false;
    const auto &first = source_.chapterTargets[selection.current];
    if (first.item != displayed_.spineIndex || !first.fragment.isEmpty())
        return false;
    // Even a fragment at source offset zero can follow leading blank pages.
    // Admission's body target is the only layout-free whole-spine start proof.
    for (const int row : source_.chapterRows.value(first.item))
        if (!source_.chapterTargets[row].fragment.isEmpty()
            && chapterStarts_[row].state() != QueryState::Unsupported)
            return false;
    if (selection.next >= 0) {
        if (selection.next >= source_.chapterTargets.size())
            return false;
        const auto &next = source_.chapterTargets[selection.next];
        return next.item == first.item + 1 && next.fragment.isEmpty();
    }
    for (int i = 0; i < chapterStarts_.size(); ++i) {
        const int item = source_.chapterTargets[i].item;
        if ((chapterStarts_[i].ready() && item > first.item)
            || (!chapterStarts_[i].ready() && chapterStarts_[i].state() != QueryState::Unsupported
                && item >= first.item))
            return false;
    }
    return true;
}

Query<double> BookClient::chapterProgress(ChapterSelection selection, bool hideNonlinear) const
{
    if (closing_ || failed_ || !source_.lease)
        return {};
    const LayoutGeneration generation{ source_.lease->generation(), 0 };
    const auto pending = Query<double>::pending(generation);
    if (source_.lease->revoked() || !displayed_.source.valid() || selection.current < 0
        || selection.current >= chapterStarts_.size() || !chapterStarts_[selection.current].ready())
        return pending;
    const auto first = chapterStarts_[selection.current];
    Query<double> after;
    if (selection.next >= 0) {
        if (selection.next >= chapterStarts_.size() || !chapterStarts_[selection.next].ready())
            return pending;
        after = chapterStarts_[selection.next];
    } else {
        int last = source_.chapterTargets[selection.current].item;
        for (int i = 0; i < chapterStarts_.size(); ++i) {
            if (chapterStarts_[i].ready())
                last = qMax(last, source_.chapterTargets[i].item);
            else if (chapterStarts_[i].state() != QueryState::Unsupported
                     && source_.chapterTargets[i].item >= displayed_.spineIndex)
                return pending;
        }
        // Match the final listed chapter's exclusive boundary, leaving an
        // unlisted trailing spine item outside its source range.
        after = source_.progress.boundary(last + 1, 0, false);
    }
    const auto project = [this, hideNonlinear](const Query<double> &value) {
        const auto raw =
                value.ready() ? source_.progress.at(value.value(), false) : SpineProgress::Target{};
        return raw.valid()
                ? source_.progress.boundary(raw.spineIndex, raw.fraction, hideNonlinear)
                : Query<double>::unsupported(QStringLiteral("Chapter progress is unavailable"));
    };
    const auto start = project(first), end = project(after);
    const auto current = source_.progress.progress(displayed_.spineIndex,
                                                   displayed_.source.fraction(), hideNonlinear);
    if (!start.ready() || !end.ready() || !current.ready() || start.value() >= end.value())
        return Query<double>::unsupported(QStringLiteral("Chapter progress is unavailable"));
    return Query<double>::estimated(
            qBound(0.0, (current.value() - start.value()) / (end.value() - start.value()), 1.0),
            QueryBasis::Bytes, generation);
}

Query<double> BookClient::sourceWords(double first, double after, bool filtered) const
{
    const LayoutGeneration generation{ source_.lease->generation(), 0 };
    if (!(first >= 0 && first <= after && after <= 1) || closing_ || failed_
        || source_.lease->revoked() || !source_.progress.valid()
        || sourceWords_.size() != source_.progress.spineCount())
        return Query<double>::unsupported({});
    if (first == after)
        return Query<double>::estimated(0, QueryBasis::Words, generation);
    const auto beginAt = source_.progress.at(first, filtered);
    const auto endAt = source_.progress.at(after, filtered);
    if (!beginAt.valid() || !endAt.valid())
        return Query<double>::unsupported({});
    double total = 0;
    for (int i = beginAt.spineIndex; i <= endAt.spineIndex; ++i) {
        const auto begin = source_.progress.boundary(i, 0, filtered);
        const auto end = source_.progress.boundary(i + 1, 0, filtered);
        if (!begin.ready() || !end.ready())
            return Query<double>::unsupported({});
        const double overlap = qMin(after, end.value()) - qMax(first, begin.value());
        if (overlap <= 0)
            continue;
        if (sourceWords_[i] == -1)
            return Query<double>::pending(generation);
        if (sourceWords_[i] < 0)
            return Query<double>::unsupported({});
        total += sourceWords_[i] * overlap / (end.value() - begin.value());
    }
    return Query<double>::estimated(total, QueryBasis::Words, generation);
}

void BookClient::pauseWords(bool paused)
{
    wordsPaused_ = paused;
    if (!paused)
        scheduleWords();
}

void BookClient::scheduleWords()
{
    if (closing_ || failed_ || wordsPaused_ || wordPending_ || wordRetry_ || complete_ || query_
        || readingPending_ || queuedRender_ || !queuedPreviews_.isEmpty()
        || !queuedQueries_.isEmpty() || !displayed_.anchor.valid() || source_.lease->revoked())
        return;
    const int current = displayed_.spineIndex;
    if (current >= 0 && sourceWords_.value(current, -2) == -1)
        wordItem_ = current;
    else if (wordItem_ < 0 || sourceWords_.value(wordItem_, -2) != -1) {
        wordItem_ = sourceWords_.indexOf(-1);
        if (wordItem_ < 0)
            return;
    }
    if (engineWorkQuietMilliseconds() < 20) {
        wordRetry_ = true;
        QPointer<BookClient> guard(this);
        qt::later(20, this, [guard] {
            if (!guard)
                return;
            guard->wordRetry_ = false;
            guard->scheduleWords();
        });
        return;
    }
    wordPending_ = true;
    const auto requests = engineWorkRequests();
    const auto item = wordItem_;
    QPointer<BookClient> guard(this);
    qt::invoke(
            engineWorkerForIdle(),
            [guard, source = source_.resources, lease = source_.lease, item, requests] {
                WebResources::WordStep result;
                if (!lease->revoked() && requests == engineWorkRequests())
                    result = source->measureWordsStep(item);
                qt::invoke(
                        qApp,
                        [guard, item, result] {
                            if (!guard)
                                return;
                            guard->wordPending_ = false;
                            if (guard->closing_)
                                return guard->settled();
                            if (result.complete) {
                                guard->sourceWords_[item] = result.words < 0 ? -2 : result.words;
                                if (guard->wordsChanged
                                    && (item == guard->displayed_.spineIndex
                                        || !guard->sourceWords_.contains(-1)))
                                    guard->wordsChanged();
                            }
                            guard->scheduleWords();
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

Query<ChapterSourceMap> BookClient::chapterSourceMap(bool hideNonlinear) const
{
    if (closing_ || failed_ || !source_.lease || source_.lease->revoked())
        return {};
    const LayoutGeneration generation{ source_.lease->generation(), 0 };
    ChapterSourceMap result;
    result.starts.fill(-1, source_.chapterTargets.size());
    int last = -1;
    for (int i = 0; i < source_.chapterTargets.size(); ++i) {
        const auto &target = source_.chapterTargets[i];
        if (target.item < 0 || (hideNonlinear && !source_.linearSpine.value(target.item, true)))
            continue;
        const auto start = chapterStarts_.value(i);
        if (!start.ready()) {
            if (start.state() != QueryState::Unsupported)
                return Query<ChapterSourceMap>::pending(generation);
            continue;
        }
        const auto raw = source_.progress.at(start.value(), false);
        const auto projected = raw.valid()
                ? source_.progress.boundary(raw.spineIndex, raw.fraction, hideNonlinear)
                : Query<double>{};
        if (!projected.ready())
            return Query<ChapterSourceMap>::pending(generation);
        result.starts[i] = projected.value();
        last = qMax(last, target.item);
    }
    const auto end =
            last < 0 ? Query<double>{} : source_.progress.boundary(last + 1, 0, hideNonlinear);
    if (!end.ready())
        return Query<ChapterSourceMap>::unsupported(
                QStringLiteral("Chapter lengths are unavailable"));
    result.after = end.value();
    return Query<ChapterSourceMap>::estimated(std::move(result), QueryBasis::Bytes, generation);
}

QVector<double> BookClient::chapterTicks(double first, double after, bool hideNonlinear,
                                         int maximum) const
{
    if (!(first >= 0 && first < after && after <= 1) || maximum <= 0)
        return {};

    struct Level
    {
        QVector<double> ticks;
        bool pending = false;
    };

    QMap<int, Level> levels;
    for (int i = 0; i < source_.chapterTargets.size(); ++i) {
        const auto &target = source_.chapterTargets[i];
        if (target.item < 0 || (hideNonlinear && !source_.linearSpine.value(target.item, true)))
            continue;
        const auto start = target.fragment.isEmpty()
                ? source_.progress.boundary(target.item, 0, false)
                : chapterStarts_.value(i);
        if (!start.ready()) {
            if (start.state() == QueryState::Unsupported)
                continue;
            const auto low = source_.progress.boundary(target.item, 0, hideNonlinear);
            const auto high = source_.progress.boundary(target.item + 1, 0, hideNonlinear);
            // Never draw a partial set that moves as another document is visited.
            if (!low.ready() || !high.ready() || (low.value() < after && high.value() > first))
                levels[source_.chapters[i].depth].pending = true;
            continue;
        }
        const auto raw = source_.progress.at(start.value(), false);
        const auto projected = raw.valid()
                ? source_.progress.boundary(raw.spineIndex, raw.fraction, hideNonlinear)
                : Query<double>{};
        if (!projected.ready()) {
            levels[source_.chapters[i].depth].pending = true;
            continue;
        }
        const auto fraction =
                std::round((projected.value() - first) / (after - first) * 1000000) / 1000000;
        if (fraction > 0 && fraction < 1)
            levels[source_.chapters[i].depth].ticks.append(fraction);
    }
    QVector<double> ticks;
    for (auto level : levels) {
        if (level.pending)
            return {};
        auto &starts = level.ticks;
        std::sort(starts.begin(), starts.end());
        starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
        // Use the shared bar's shallowest useful depth and density limit.
        if (starts.size() > maximum)
            break;
        if (starts.size() > ticks.size())
            ticks = starts;
        if (ticks.size() >= 3)
            break;
    }
    return ticks;
}

void BookClient::rememberSourceExtent(const QString &target, Query<retained::SourceExtent> source)
{
    sourceBoundaries_.insert(target, source);
    sourceBoundaryOrder_.removeAll(target);
    sourceBoundaryOrder_.append(target);
    while (sourceBoundaryOrder_.size() > 64)
        sourceBoundaries_.remove(sourceBoundaryOrder_.takeFirst());
}

void BookClient::printedPage(std::function<void(QString)> finished)
{
    printedPageAt(displayed_.anchor.href, displayed_.source, std::move(finished));
}

void BookClient::printedPage(const QString &position, std::function<void(QString)> finished)
{
    const auto anchor = destination(position, source_.resources->fingerprint());
    const auto revision = displayed_.revision;
    sourceExtent(position, [this, href = anchor.href, revision, finished](auto source) {
        if (complete_ || closing_ || failed_ || !(revision == displayed_.revision)) {
            finished({});
            return;
        }
        printedPageAt(href, source.ready() ? source.value() : retained::SourceExtent{}, finished);
    });
}

void BookClient::printedPageAt(const QString &href, retained::SourceExtent source,
                               std::function<void(QString)> finished)
{
    if (!source.valid()) {
        finished({});
        return;
    }
    if (!source_.printedPages.contains(href)) {
        finished(previousPrintedPage(href));
        return;
    }
    auto document = printedDocuments_.value(href);
    // An incomplete foreign cache cannot be resolved through the displayed DOM.
    if (href != displayed_.anchor.href
        && (!document || document->next < document->targets.size())) {
        finished({});
        return;
    }
    if (!document) {
        document = std::make_shared<PrintedDocument>();
        document->href = href;
        document->targets = source_.printedPages.value(href);
        if (document->targets.size() > 10000) {
            finished({});
            return;
        }
        document->extents.resize(document->targets.size());
        printedDocuments_.insert(href, document);
    }
    printedDocumentOrder_.removeAll(href);
    printedDocumentOrder_.append(href);
    while (printedDocumentOrder_.size() > 8)
        printedDocuments_.remove(printedDocumentOrder_.takeFirst());
    resolvePrintedPage(std::move(document), displayed_.revision, source, std::move(finished));
}

QString BookClient::previousPrintedPage(const QString &href) const
{
    const auto &items = source_.printedSpineItems;
    auto at = std::lower_bound(items.cbegin(), items.cend(), source_.hrefIndices.value(href, -1));
    while (at != items.cbegin()) {
        const auto document = printedDocuments_.value(source_.spine[*--at]);
        // An unknown intervening page list can change the label. Do not skip it.
        if (!document || document->next < document->targets.size())
            return {};
        if (!document->lastLabel.isEmpty())
            return document->lastLabel;
    }
    return {};
}

void BookClient::resolvePrintedPage(std::shared_ptr<PrintedDocument> document,
                                    spike::Revision revision, retained::SourceExtent current,
                                    std::function<void(QString)> finished)
{
    if (complete_ || closing_ || failed_ || !(revision == displayed_.revision)) {
        finished({});
        return;
    }
    if (document->next >= document->targets.size()) {
        QString label;
        QString lastLabel;
        uint32_t before = 0, last = 0;
        for (int i = 0; i < document->targets.size(); ++i) {
            const auto extent = document->extents[i];
            if (extent.valid() && (lastLabel.isEmpty() || extent.before >= last)) {
                last = extent.before;
                lastLabel = document->targets[i].label;
            }
            if (extent.valid() && extent.total == current.total && extent.before <= current.before
                && (label.isEmpty() || extent.before >= before)) {
                before = extent.before;
                label = document->targets[i].label;
            }
        }
        document->lastLabel = lastLabel;
        finished(label.isEmpty() ? previousPrintedPage(document->href) : label);
        return;
    }
    const int first = document->next;
    const int count = qMin(int(spike::maxSourceMarkers), int(document->targets.size()) - first);
    QStringList fragments;
    for (int i = 0; i < count; ++i)
        fragments.append(document->targets[first + i].fragment);
    sourceFragmentExtents(
            fragments, [this, document, revision, current, finished, first, count](auto values) {
                if (values.size() != count || complete_ || !(revision == displayed_.revision)) {
                    finished({});
                    return;
                }
                for (int i = 0; i < count; ++i)
                    document->extents[first + i] =
                            values[i].ready() ? values[i].value() : retained::SourceExtent{};
                document->next = qMax(document->next, first + count);
                resolvePrintedPage(document, revision, current, finished);
            });
}

void BookClient::sourceMarkers(const QStringList &fragments,
                               std::function<void(QVector<SourceMarker>)> finished)
{
    if (fragments.isEmpty() || fragments.size() > int(spike::maxSourceMarkers)) {
        finished({});
        return;
    }
    spike::BookMarkers request;
    for (const auto &fragment : fragments) {
        const auto bytes = fragment.toUtf8();
        if (bytes.size() > int(spike::maxFragmentBytes) || fragment.contains(QChar(0))) {
            finished({});
            return;
        }
        request.fragments.emplace_back(bytes.constData(), size_t(bytes.size()));
    }
    startQuery(spike::BookSourceMarkers, request.encode(),
               [finished, count = fragments.size()](QueryReply reply) {
                   finished(reply.markers.size() == count ? std::move(reply.markers)
                                                          : QVector<SourceMarker>{});
               });
}

void BookClient::sourceAnchors(const QVector<Location> &anchors,
                               std::function<void(QVector<SourceMarker>)> finished)
{
    if (anchors.isEmpty() || anchors.size() > int(spike::maxSourceMarkers)) {
        finished({});
        return;
    }
    spike::BookAnchors request;
    for (const auto &anchor : anchors) {
        if (anchor.href != displayed_.anchor.href || anchor.offset < -1
            || anchor.offset > 2 * 1024 * 1024 || anchor.path.size() > int(spike::maxBookPath)
            || std::any_of(anchor.path.begin(), anchor.path.end(),
                           [](int value) { return value < 0 || value > 2 * 1024 * 1024; })) {
            finished({});
            return;
        }
        spike::BookAnchor value;
        value.offset = anchor.offset;
        value.after = anchor.after;
        for (const auto index : anchor.path)
            value.path.push_back(unsigned(index));
        request.anchors.push_back(std::move(value));
    }
    startQuery(spike::BookSourceAnchors, request.encode(),
               [finished, count = anchors.size()](QueryReply reply) {
                   finished(reply.markers.size() == count ? std::move(reply.markers)
                                                          : QVector<SourceMarker>{});
               });
}

void BookClient::startQuery(spike::Type type, std::string payload,
                            std::function<void(QueryReply)> finished)
{
    if (!ready_ || failed_ || closing_ || complete_ || !displayed_.revision.frame
        || queuedQueries_.size() >= 8) {
        finished({});
        return;
    }
    if (query_) {
        const auto revision = displayed_.revision;
        queuedQueries_.append([this, revision, type, payload = std::move(payload), finished] {
            if (!(revision == displayed_.revision))
                finished({});
            else
                startQuery(type, std::move(payload), finished);
        });
        return;
    }
    query_ = std::move(finished);
    queryId_ = next_ + 1;
    queryReply_ = type == spike::BookSourceMarkers || type == spike::BookSourceAnchors
            ? spike::BookSourceMarkersReply
            : type == spike::BookWordAt ? spike::BookWordReply
                                        : spike::BookRangeReply;
    queryRevision_ = displayed_.revision;
    queryViewport_ = displayed_.viewport;
    querySize_ = queryViewport_.content.size();
    transport_->queryDeadline.start(3000);
    send(type, queryRevision_.encode() + payload);
}

void BookClient::finishQuery(QueryReply reply)
{
    // Validate the wire reply in WebKit coordinates, then translate exactly once.
    // Capture this request's placement before starting any queued query.
    for (auto &rect : reply.word.rectangles)
        rect = queryViewport_.toBody(rect);
    for (auto &rect : reply.range.rectangles)
        rect = queryViewport_.toBody(rect);
    for (auto *edge : { &reply.range.start, &reply.range.end }) {
        if (edge->visible) {
            edge->first = queryViewport_.toBody(edge->first);
            edge->last = queryViewport_.toBody(edge->last);
        }
    }
    transport_->queryDeadline.stop();
    auto finished = std::move(query_);
    query_ = {};
    auto queued = std::exchange(queuedQueries_, {});
    for (const auto &next : queued)
        next();
    if (finished)
        finished(std::move(reply));
    scheduleWords();
}

void BookClient::searchText(const QString &query, SearchCursor cursor, SearchScope scope,
                            bool first, std::shared_ptr<std::atomic_bool> cancelled,
                            std::function<void(SearchBatch)> finished)
{
    const bool pageScope = scope == SearchScope::Before || scope == SearchScope::After;
    const int currentItem = displayed_.spineIndex;
    const auto pageEnd = displayed_.pageEnd;
    const int last = scope == SearchScope::Chapter || scope == SearchScope::Before
            ? currentItem
            : source_.spine.size() - 1;
    if ((scope == SearchScope::Chapter || scope == SearchScope::After) && first)
        cursor.item = currentItem;
    qt::invoke(
            engineWorker(),
            [scope, pageScope, pageEnd, source = source_.resources, lease = source_.lease, query,
             cursor, last, cancelled, finished] {
                const auto current = [&] { return !lease->revoked() && !cancelled->load(); };
                if (!current())
                    return;
                SearchBatch result;
                if (!pageScope || pageEnd.valid())
                    result = source->searchText(query, cursor, last, scope, pageEnd, current);
                else
                    result.done = result.limited = true;
                if (current())
                    qt::invoke(
                            qApp, [finished, result] { finished(result); }, Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void BookClient::render(QSize size, retained::Appearance appearance, int direction, quint64 layout,
                        Completion done, const Location &target, const QString &fragment,
                        bool preview, QMargins margins, std::function<bool()> wanted,
                        bool hideNonlinear, SpineProgress::Target sourceTarget)
{
    if (wanted && !wanted()) {
        done(errorPage(QStringLiteral("WebKit preview was cancelled")));
        return;
    }
    if (!failed_ && !closing_
        && ((complete_ && (candidate_.preview || preview)) || (preview && queuedRender_))) {
        const auto queued = [this, size, appearance, direction, layout, done, target, fragment,
                             preview, margins, wanted, hideNonlinear, sourceTarget] {
            render(size, appearance, direction, layout, done, target, fragment, preview, margins,
                   wanted, hideNonlinear, sourceTarget);
        };
        if (!preview) {
            cancelPreview();
            queuedRender_ = queued;
        } else {
            if (!wanted)
                cancelPreview();
            if (queuedPreviews_.size() >= 8) {
                done(errorPage(QStringLiteral("WebKit preview queue is busy")));
                return;
            }
            queuedPreviews_.append({ queued, !wanted });
        }
        return;
    }
    if (failed_ || closing_ || complete_) {
        done(errorPage(QStringLiteral("WebKit renderer is unavailable")));
        return;
    }
    const auto viewport = Viewport::inset(size, margins);
    if (!viewport.valid()) {
        done(errorPage(QStringLiteral("Invalid WebKit content margins")));
        return;
    }
    if (!appearance.valid(unsigned(viewport.content.width()))) {
        done(errorPage(QStringLiteral("Invalid WebKit appearance")));
        return;
    }
    candidateViewport_ = viewport;
    size_ = viewport.content.size();
    layout_ = preview ? qMax<quint64>(layout, displayed_.revision.layout) : layout;
    index_ = displayed_.spineIndex;
    hideNonlinear_ = hideNonlinear;
    candidate_ = {};
    candidate_.appearance = appearance;
    const auto language = QString(source_.language).replace('_', '-').toStdString();
    candidate_.language = spike::validBookLanguage(language) ? language : "en-US";
    candidate_.preview = preview;
    if (sourceTarget.spineIndex >= 0) {
        if (!sourceTarget.valid() || sourceTarget.spineIndex >= source_.spine.size()
            || target.valid() || !fragment.isEmpty()) {
            done(errorPage(QStringLiteral("Invalid WebKit source percentage destination")));
            return;
        }
        index_ = sourceTarget.spineIndex;
        candidate_.seekFraction = true;
        candidate_.sourceFraction =
                uint32_t(qRound64(sourceTarget.fraction * spike::sourceFractionScale));
    } else if (target.valid()) {
        index_ = source_.hrefIndices.value(target.href, -1);
        if (index_ < 0) {
            done(errorPage(QStringLiteral("WebKit destination is outside the book spine")));
            return;
        }
        const auto fragmentBytes = fragment.toUtf8();
        candidate_.fragment.assign(fragmentBytes.constData(), fragmentBytes.size());
        candidate_.restore = fragmentBytes.isEmpty();
        candidate_.anchor.offset = target.offset;
        candidate_.anchor.after = target.after;
        for (const auto index : target.path)
            candidate_.anchor.path.push_back(unsigned(index));
    } else if (!displayed_.anchor.href.isEmpty()) {
        const int column = displayed_.pages.chapterPage.value();
        const int columns = displayed_.pages.chapterPages.value();
        if (!direction) {
            candidate_.restore = true;
            candidate_.anchor.offset = displayed_.anchor.offset;
            candidate_.anchor.after = displayed_.anchor.after;
            for (const auto index : displayed_.anchor.path)
                candidate_.anchor.path.push_back(unsigned(index));
        } else if (column + direction >= 0 && column + direction < columns) {
            candidate_.column = unsigned(column + direction);
        } else {
            index_ = nextSpineIndex(index_, direction, hideNonlinear);
            if (index_ < 0 || index_ >= source_.spine.size()) {
                Page boundary;
                boundary.boundary = true;
                done(std::move(boundary));
                return;
            }
            if (direction < 0)
                candidate_.column = spike::lastColumn;
        }
    } else if (hideNonlinear) {
        const int first = nextSpineIndex(-1, 1, true);
        if (first >= 0 && first < source_.spine.size())
            index_ = first;
    }
    complete_ = std::move(done);
    if (measure_)
        transport_->requestedUs = monotonicUs();
    transport_->deadline.start(15000);
    if (ready_)
        submit();
    else if (!greeting_)
        start();
}

void BookClient::cancelPreview()
{
    for (int i = queuedPreviews_.size() - 1; i >= 0; --i)
        if (queuedPreviews_[i].navigation)
            queuedPreviews_.removeAt(i);
}

int BookClient::nextSpineIndex(int from, int direction, bool hideNonlinear) const
{
    int index = from + direction;
    while (index >= 0 && index < source_.spine.size() && hideNonlinear
           && !source_.linearSpine.value(index, true))
        index += direction;
    return index;
}

void BookClient::submit()
{
    if (closing_ || failed_ || reserved_)
        return;
    if (!spike::validGeometry(size_.width(), size_.height(), pool_->capacity))
        return finish(errorPage(QStringLiteral("Viewport exceeds the WebKit frame pool")));
    if (!pool_->reserve(0, size_.width(), size_.height(), candidate_.frame)) {
        transport_->retry.start(20);
        return;
    }
    reserved_ = true;
    const auto uri = source_.uris.value(index_);
    const auto href = source_.spine.value(index_).toUtf8();
    candidate_.uri.assign(uri.constData(), uri.size());
    candidate_.href.assign(href.constData(), href.size());
    candidate_.revision = { source_.lease->generation(), layout_, next_ + 1 };
    renderId_ = next_ + 1;
    const auto data = candidate_.encode();
    if (data.size() > spike::maxPayload)
        return fail(QStringLiteral("WebKit spine item path is oversized"));
    if (measure_)
        transport_->submittedUs = monotonicUs();
    send(spike::RenderBookPage, data);
}

void BookClient::sendUserStyle()
{
    const auto &style = source_.userStyleSheet;
    if (style.size() > int(spike::UserStyle::maximumBytes) || style.contains('\0'))
        return fail(QStringLiteral("Invalid WebKit user stylesheet"));
    if (styleOffset_ == unsigned(style.size())) {
        styleId_ = 0;
        submit();
        return;
    }
    const auto length = qMin(spike::UserStyle::chunkBytes, unsigned(style.size()) - styleOffset_);
    std::string payload;
    spike::put(payload, styleOffset_, 4);
    spike::put(payload, unsigned(style.size()), 4);
    payload.append(style.constData() + styleOffset_, length);
    styleOffset_ += length;
    styleId_ = next_ + 1;
    send(spike::UserStyleChunk, payload);
}

void BookClient::send(spike::Type type, const std::string &data)
{
    auto &socket = transport_->socket;
    const auto wire = spike::encode(type, ++next_, data);
    if (socket.bytesToWrite() > 2 * spike::maxPayload
        || socket.write(wire.data(), wire.size()) != qint64(wire.size())) {
        if (closing_)
            stopProcess();
        else
            fail(QStringLiteral("WebKit control write failed"));
    }
}

void BookClient::receive()
{
    auto &io = *transport_;
    while (io.socket.bytesAvailable()) {
        const auto bytes = io.socket.read(4096);
        if (bytes.isEmpty())
            break;
        io.input.append(bytes.constData(), bytes.size());
        spike::Message message{};
        for (;;) {
            const auto parsed = spike::take(io.input, message);
            if (parsed == spike::Parse::Incomplete)
                break;
            if (parsed == spike::Parse::Invalid || !handle(message)) {
                if (closing_)
                    stopProcess();
                else
                    fail(QStringLiteral("Invalid WebKit renderer reply"));
                return;
            }
        }
    }
}

bool BookClient::handle(const spike::Message &message)
{
    if (closing_)
        return true;
    if (!ready_) {
        if (!greeting_ || message.type != spike::Ready || message.id != 1
            || message.payload.size() != 12
            || spike::read(message.payload.data(), 8) != pool_->generation
            || spike::read(message.payload.data() + 8, 4) != pool_->capacity)
            return false;
        ready_ = true;
        sendUserStyle();
        return true;
    }
    if (styleId_) {
        if (message.type != spike::UserStyleAck || message.id != styleId_
            || message.payload.size() != 4
            || spike::read(message.payload.data(), 4) != styleOffset_)
            return false;
        sendUserStyle();
        return true;
    }
    if (message.type == spike::ResourceRequest) {
        resource(message);
        return true;
    }
    if (message.type == spike::BookSourceMarkersReply) {
        if (!query_ || message.id != queryId_ || message.type != queryReply_)
            return false;
        QVector<SourceMarker> markers;
        if (!message.payload.empty()) {
            spike::BookMarkersReply result;
            if (!result.decode(message.payload))
                return false;
            if (!complete_ && queryRevision_ == displayed_.revision) {
                for (const auto &row : result.markers) {
                    SourceMarker marker;
                    if (row.source.valid()) {
                        marker.anchor.href = displayed_.anchor.href;
                        marker.anchor.offset = row.anchor.offset;
                        marker.anchor.after = row.anchor.after;
                        for (const auto index : row.anchor.path)
                            marker.anchor.path.append(int(index));
                        marker.source = row.source;
                    }
                    markers.append(std::move(marker));
                }
            }
        }
        finishQuery({ {}, {}, std::move(markers) });
        return true;
    }
    if (message.type == spike::BookWordReply) {
        if (!query_ || message.id != queryId_ || message.type != queryReply_)
            return false;
        spike::BookWord result;
        WordSelection word;
        if (!message.payload.empty()) {
            if (!result.decode(message.payload)
                || result.x + result.width > unsigned(querySize_.width())
                || result.y + result.height > unsigned(querySize_.height()))
                return false;
            if (!complete_ && queryRevision_ == displayed_.revision) {
                const auto position = [this](const spike::BookAnchor &anchor) {
                    Location location;
                    location.href = displayed_.anchor.href;
                    for (const auto index : anchor.path)
                        location.path.append(int(index));
                    location.offset = anchor.offset;
                    location.after = anchor.after;
                    return sourcePositionToken(location, source_.resources->fingerprint());
                };
                word = { QString::fromUtf8(result.text.data(), int(result.text.size())),
                         position(result.start),
                         position(result.end),
                         { QRect(result.x, result.y, result.width, result.height) } };
            }
        }
        finishQuery({ std::move(word), {}, {} });
        return true;
    }
    if (message.type == spike::BookRangeReply) {
        const auto size = message.payload.size();
        constexpr size_t header = 15;
        if (!query_ || message.id != queryId_ || message.type != queryReply_
            || (size && (size < header || size > header + 64 * 8 || (size - header) % 8)))
            return false;
        AnnotationGeometry result;
        const QRect viewport(QPoint(), querySize_);
        if (size) {
            const auto decodeEdge = [&](const char *p, SelectionEndpoint &edge) {
                const auto fixed = int(spike::read(p, 2)), first = int(spike::read(p + 2, 2)),
                           last = int(spike::read(p + 4, 2)),
                           direction = int(spike::read(p + 6, 1));
                if (!direction)
                    return !fixed && !first && !last;
                const bool vertical = direction > 2;
                if (direction > 4 || first >= last
                    || fixed > (vertical ? querySize_.height() : querySize_.width())
                    || last > (vertical ? querySize_.width() : querySize_.height()))
                    return false;
                const int outward = direction % 2 ? -1 : 1;
                edge = vertical ? SelectionEndpoint{ { first, fixed },
                                                     { last, fixed },
                                                     { 0, outward },
                                                     true }
                                : SelectionEndpoint{
                                      { fixed, first }, { fixed, last }, { outward, 0 }, true
                                  };
                result.vertical |= vertical;
                return true;
            };
            const auto *p = message.payload.data();
            if (spike::read(p + 14, 1) > 1)
                return false;
            result.vertical = spike::read(p + 14, 1) != 0;
            if (!decodeEdge(p, result.start) || !decodeEdge(p + 7, result.end))
                return false;
        }
        for (size_t i = header; i < size; i += 8) {
            const auto *p = message.payload.data() + i;
            const QRect rect(int(spike::read(p, 2)), int(spike::read(p + 2, 2)),
                             int(spike::read(p + 4, 2)), int(spike::read(p + 6, 2)));
            if (rect.isEmpty() || !viewport.contains(rect))
                return false;
            result.rectangles.append(rect);
        }
        if (complete_ || !(queryRevision_ == displayed_.revision))
            result = {};
        finishQuery({ {}, std::move(result), {} });
        return true;
    }
    if (!reserved_ || message.id != renderId_)
        return false;
    const auto receivedUs = measure_ ? monotonicUs() : 0;
    if (message.type == spike::ErrorReply && message.payload.size() == 4) {
        finish(errorPage(QStringLiteral("WebKit could not render the requested page")));
        return true;
    }
    spike::BookFrame packet;
    if (message.type != spike::BookFrameReady || !packet.decode(message.payload)
        || !(packet.revision == candidate_.revision))
        return false;
    Page page;
    page.viewport = candidateViewport_;
    page.appearance = candidate_.appearance;
    page.revision = packet.revision;
    page.image = pool_->publish(candidate_.frame, message.payload.substr(0, 36));
    if (page.image.isNull())
        return false;
    reserved_ = false;
    const LayoutGeneration generation{ packet.revision.document, packet.revision.layout };
    page.pages.chapterPage = Query<int>::exact(int(packet.column), generation);
    // The bridge measures navigable viewport extents. Positioned overflow,
    // nested columns and intentional blanks still need fragment evidence;
    // observing every spine item does not make these reading counts exact.
    page.pages.chapterPages =
            Query<int>::estimated(int(packet.columns), QueryBasis::Pages, generation);
    page.pages.bookPage = Query<int>::pending(generation);
    page.pages.bookPages = Query<int>::pending(generation);
    page.pages.bookProgress = Query<double>::pending(generation);
    page.spineIndex = index_;
    page.hideNonlinear = hideNonlinear_;
    page.pages.sourceProgress = packet.source.valid()
            ? source_.progress.progress(index_, packet.source.fraction(), hideNonlinear_)
            : Query<double>::unsupported(QStringLiteral("Source progress is unavailable"));
    page.source = packet.source;
    page.before = nextSpineIndex(index_, -1, hideNonlinear_) >= 0;
    page.after = nextSpineIndex(index_, 1, hideNonlinear_) < source_.spine.size();
    page.anchor.href = source_.spine.value(index_);
    for (const auto index : packet.anchor.path)
        page.anchor.path.push_back(int(index));
    page.anchor.offset = packet.anchor.offset;
    page.anchor.after = packet.anchor.after;
    if (packet.pageEnd.offset >= 0) {
        page.pageEnd.href = page.anchor.href;
        for (const auto index : packet.pageEnd.path)
            page.pageEnd.path.append(int(index));
        page.pageEnd.offset = packet.pageEnd.offset;
        page.pageEnd.after = packet.pageEnd.after;
    }
    page.restoration = Restoration(packet.restoration);
    for (const auto &link : packet.links) {
        const auto token = QString::fromUtf8(link.uri.data(), int(link.uri.size()));
        QString fragment;
        if (!destination(token, {}, &fragment).valid()
            || link.x + link.width > candidate_.frame.width
            || link.y + link.height > candidate_.frame.height)
            continue;
        const QRect rect = page.viewport.toBody(QRect(link.x, link.y, link.width, link.height));
        const auto kind = link.note && !fragment.isEmpty() ? LinkKind::Footnote : LinkKind::Passage;
        const auto existing =
                std::find_if(page.links.begin(), page.links.end(),
                             [&token](const PageLink &entry) { return entry.source == token; });
        if (existing == page.links.end()) {
            page.links.append({ token, { rect }, kind });
        } else {
            existing->rectangles.append(rect);
            if (kind == LinkKind::Footnote)
                existing->kind = kind;
        }
    }
    auto &content = page.content;
    content.images.known = true;
    for (const auto &image : packet.images) {
        if (image.x + image.width > candidate_.frame.width
            || image.y + image.height > candidate_.frame.height)
            return false;
        const auto uri = QByteArray(image.uri.data(), int(image.uri.size()));
        const auto parsed = QUrl::fromEncoded(uri, QUrl::StrictMode);
        if (!parsed.isValid() || parsed.hasQuery() || parsed.hasFragment()
            || parsed.scheme() != QLatin1String("kobalt-epub")
            || parsed.host() != QUrl::fromEncoded(source_.uris.value(index_)).host())
            continue;
        const QRect rect(image.x, image.y, image.width, image.height);
        content.images.rectangles.append(rect);
        page.images.append(qMakePair(QString::fromUtf8(uri), page.viewport.toBody(rect)));
    }
    content.textOnly = false;
    content.imageOnly = !page.images.isEmpty() && page.anchor.offset < 0 && page.pageEnd.offset < 0;
    page.rendererPid = transport_->group;
    if (measure_) {
        page.requestId = message.id;
        diagnostic("wpe-perf-host",
                   { { "renderer_pid", double(page.rendererPid) },
                     { "request", double(page.requestId) },
                     { "document", double(packet.revision.document) },
                     { "layout", double(packet.revision.layout) },
                     { "frame", double(packet.revision.frame) },
                     { "preview", candidate_.preview },
                     { "requested_us", double(transport_->requestedUs) },
                     { "submitted_us", double(transport_->submittedUs) },
                     { "received_us", double(receivedUs) },
                     { "published_us", double(monotonicUs()) } },
                   false);
    }
    finish(std::move(page));
    return true;
}

void BookClient::resource(const spike::Message &message)
{
    if (source_.lease->revoked() || message.payload.size() < 4
        || message.payload.size() > spike::maxBookHref + 4 || readingPending_)
        return fail(QStringLiteral("Invalid WebKit resource request"));
    const auto offset = unsigned(spike::read(message.payload.data(), 4));
    if (offset) {
        if (message.id != resourceId_ || offset != resourceOffset_ || message.payload.size() != 4
            || offset >= unsigned(reading_.bytes.size()))
            return fail(QStringLiteral("Invalid WebKit resource continuation"));
        resourceChunk(message.id, offset);
        return;
    }
    if (message.id <= resourceId_ || message.payload.size() == 4 || !reading_.bytes.isEmpty())
        return fail(QStringLiteral("Invalid WebKit resource sequence"));
    resourceId_ = message.id;
    resourceOffset_ = 0;
    readingPending_ = true;
    const auto scope = source_.resources;
    const auto uri = QByteArray(message.payload.data() + 4, int(message.payload.size() - 4));
    const auto queuedUs = measure_ ? monotonicUs() : 0;
    const auto request = renderId_;
    QPointer<BookClient> guard(this);
    qt::invoke(
            engineWorker(),
            [guard, scope, uri, id = resourceId_, queuedUs, request] {
                const auto startedUs = queuedUs ? monotonicUs() : 0;
                auto data = scope->read(uri);
                const auto finishedUs = queuedUs ? monotonicUs() : 0;
                qt::invoke(
                        qApp,
                        [guard, data = std::move(data), id, request, queuedUs, startedUs,
                         finishedUs]() mutable {
                            if (!guard)
                                return;
                            guard->readingPending_ = false;
                            if (guard->closing_)
                                return guard->settled();
                            if (guard->failed_ || guard->source_.lease->revoked())
                                return;
                            if (queuedUs)
                                diagnostic("wpe-perf-resource-host",
                                           { { "renderer_pid", double(guard->transport_->group) },
                                             { "request", double(request) },
                                             { "resource", double(id) },
                                             { "bytes", data.bytes.size() },
                                             { "queued_us", double(queuedUs) },
                                             { "started_us", double(startedUs) },
                                             { "finished_us", double(finishedUs) },
                                             { "delivered_us", double(monotonicUs()) } },
                                           false);
                            guard->reading_ = std::move(data);
                            guard->resourceChunk(id, 0);
                        },
                        Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
}

void BookClient::resourceChunk(quint64 id, unsigned offset)
{
    const auto size = unsigned(reading_.bytes.size());
    const auto media = offset ? QByteArray() : reading_.mediaType;
    if (size > spike::maxResourceBytes || media.size() > 64)
        return fail(QStringLiteral("Oversized WebKit resource"));
    const auto count = qMin(size - offset, spike::resourceChunk);
    std::string data;
    spike::put(data, id, 8);
    spike::put(data, offset, 4);
    spike::put(data, size, 4);
    spike::put(data, media.size(), 1);
    data.append(media.constData(), media.size());
    data.append(reading_.bytes.constData() + offset, count);
    resourceOffset_ = offset + count;
    if (resourceOffset_ == size)
        reading_ = {};
    send(spike::ResourceData, data);
}

void BookClient::accept(Page &page)
{
    const auto generation = page.pages.chapterPages.generation();
    // Request revisions also change for preferences whose effect is deferred
    // until another orientation. Counts belong to the confirmed layout inputs.
    if (observedLayout_.session != generation.session
        || !displayed_.appearance.sameLayout(page.appearance)
        || displayed_.viewport.content.size() != page.viewport.content.size()) {
        chapterPages_.fill(0, source_.spine.size());
    }
    observedLayout_ = generation;
    chapterPages_[page.spineIndex] = page.pages.chapterPages.value();
    qint64 prefix = page.pages.chapterPage.value();
    if (page.hideNonlinear && !source_.linearSpine.value(page.spineIndex, true))
        prefix = -1;
    for (int i = 0; prefix >= 0 && i < page.spineIndex; ++i) {
        if (page.hideNonlinear && !source_.linearSpine.value(i, true))
            continue;
        if (chapterPages_[i] == 0) {
            prefix = -1;
            break;
        }
        prefix += chapterPages_[i];
    }
    if (prefix >= 0 && prefix <= std::numeric_limits<int>::max())
        page.pages.bookPage = Query<int>::estimated(int(prefix), QueryBasis::Pages, generation);
    qint64 total = 0;
    for (int i = 0; i < chapterPages_.size(); ++i) {
        if (page.hideNonlinear && !source_.linearSpine.value(i, true))
            continue;
        const auto count = chapterPages_[i];
        if (count == 0) {
            total = 0;
            break;
        }
        total += count;
    }
    if (total > 0 && total <= std::numeric_limits<int>::max())
        page.pages.bookPages = Query<int>::estimated(int(total), QueryBasis::Pages, generation);
    displayed_ = page;
    displayed_.image = {};
    scheduleWords();
}

BookClient *BookClient::recover()
{
    if (!failed_)
        return this;
    // The failed child may still own writable mappings. The replacement
    // gets new slots and a new socket, even while the old child drains.
    auto *replacement = new BookClient(executable_, source_, capacity_);
    replacement->displayed_ = displayed_;
    replacement->chapterPages_ = chapterPages_;
    replacement->observedLayout_ = observedLayout_;
    replacement->sourceWords_ = sourceWords_;
    replacement->wordsPaused_ = wordsPaused_;
    replacement->wordsChanged = wordsChanged;
    close();
    return replacement;
}

void BookClient::finish(Page page)
{
    transport_->deadline.stop();
    transport_->retry.stop();
    if (reserved_) {
        pool_->discard(candidate_.frame);
        reserved_ = false;
    }
    auto callback = std::move(complete_);
    complete_ = {};
    if (callback)
        callback(std::move(page));
    if (!closing_ && !complete_) {
        auto next = std::exchange(queuedRender_, {});
        if (!next && !queuedPreviews_.isEmpty())
            next = queuedPreviews_.takeFirst().run;
        if (next)
            next();
    }
    scheduleWords();
}

void BookClient::stopProcess()
{
    auto &io = *transport_;
    if (io.group > 0) {
        ::kill(-io.group, SIGKILL);
        io.group = 0;
    }
    if (io.child.state() != QProcess::NotRunning)
        io.child.kill();
}

void BookClient::fail(QString message)
{
    if (failed_ || closing_)
        return;
    failed_ = true;
    // On a protocol failure a reserved slot stays unpublished until the
    // renderer has been stopped. The failed client cannot submit again.
    stopProcess();
    auto foreground = std::exchange(queuedRender_, {});
    auto previews = std::exchange(queuedPreviews_, {});
    finishQuery();
    finish(errorPage(message));
    // A completion may recover and close this client. Pending owners still
    // need their failure callback so their editor cannot remain busy forever.
    if (foreground)
        foreground();
    for (const auto &preview : previews)
        preview.run();
}

void BookClient::close()
{
    if (closing_)
        return;
    closing_ = true;
    complete_ = {};
    queuedRender_ = {};
    queuedPreviews_.clear();
    query_ = {};
    queuedQueries_.clear();
    transport_->queryDeadline.stop();
    ++closingBooks().active;
    transport_->retry.stop();
    if (transport_->child.state() != QProcess::NotRunning) {
        transport_->deadline.start(2000);
        if (transport_->socket.state() == QLocalSocket::ConnectedState)
            send(spike::Shutdown);
        else
            stopProcess();
    }
    settled();
}

void BookClient::settled()
{
    if (done_ || !closing_ || readingPending_ || wordPending_
        || transport_->child.state() != QProcess::NotRunning)
        return;
    done_ = true;
    stopProcess();
    transport_->deadline.stop();
    transport_->socket.abort();
    // Resources and temporary font configuration belong to the worker. Release
    // them after the renderer exits and before publishing the end of the drain.
    QPointer<BookClient> guard(this);
    releaseClosingSource(std::move(source_), [guard] {
        if (guard)
            guard->deleteLater();
    });
}

void BookClient::releaseSource(Source source)
{
    ++closingBooks().active;
    releaseClosingSource(std::move(source));
}

void BookClient::drain(Post callback)
{
    auto &queue = closingBooks();
    if (queue.active)
        queue.waiters.append(std::move(callback));
    else
        callback();
}
} // namespace webkit
} // namespace kobalt
#endif
