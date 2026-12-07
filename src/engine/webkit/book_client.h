#pragma once

#include <QtGlobal>

#ifdef KOBALT_WITH_WEBKIT

#  include "viewport.h"
#  include "render/page_content.h"
#  include "engine/query.h"
#  include "engine/links.h"
#  include "engine/types.h"
#  include "publication/location.h"
#  include "publication/web_resources.h"
#  include "platforms/webkit/socket-spike/book-wire.h"

#  include <QImage>
#  include <QObject>
#  include <QSize>
#  include <atomic>
#  include <functional>

class FramePool;

namespace kobalt {
class SourceLease;

namespace webkit {
class FontConfig;

struct Source
{
    struct PrintedPage
    {
        QString fragment, label;
    };

    std::shared_ptr<WebResources> resources;
    std::shared_ptr<SourceLease> lease;
    QStringList spine;
    QVector<QByteArray> uris;
    std::shared_ptr<FontConfig> fonts;
    QString language = "en-US";
    QVector<bool> linearSpine;
    QByteArray userStyleSheet;
    SpineProgress progress;
    QHash<QString, QVector<PrintedPage>> printedPages;
    QStringList mainStarts, mainEnds;
    QHash<QByteArray, int> uriIndices;
    QHash<QString, int> hrefIndices;
    QVector<int> printedSpineItems;
    QVector<ChapterLink> chapters;

    struct Chapter
    {
        int item = -1;
        QString fragment;
    };

    QVector<Chapter> chapterTargets;
    QHash<int, QVector<int>> chapterRows;

    // Prepare after navigation metadata on the admission worker. Duplicate spine
    // occurrences retain the first URL destination, as URI navigation always did.
    void indexSpine();
};

struct Page
{
    QImage image;
    Viewport viewport;
    PageInfo pages;
    Location anchor;
    Location pageEnd;
    QVector<PageLink> links;
    QVector<QPair<QString, QRect>> images;
    PageContent content;
    spike::Revision revision;
    Restoration restoration = Restoration::Unresolved;
    int spineIndex = 0;
    retained::Appearance appearance;
    qint64 rendererPid = 0;
    quint64 requestId = 0;
    bool before = false, after = false, boundary = false;
    bool hideNonlinear = false;
    QString error;
    retained::SourceExtent source;
};

struct SourceMarker
{
    Location anchor;
    retained::SourceExtent source;
};

class BookClient final : public QObject
{
public:
    using Completion = std::function<void(Page)>;
    using Post = std::function<void()>;

    BookClient(QString executable, Source source, QSize capacity);
    ~BookClient() override;
    void render(QSize size, retained::Appearance appearance, int direction, quint64 layout,
                Completion, const Location &target = {}, const QString &fragment = {},
                bool preview = false, QMargins margins = {}, std::function<bool()> wanted = {},
                bool hideNonlinear = false, SpineProgress::Target sourceTarget = {});

    SpineProgress::Target sourceTarget(double fraction, bool hideNonlinear) const
    {
        return source_.progress.at(fraction, hideNonlinear);
    }

    // Navigation previews coalesce here. Editor/sample requests carry their
    // own cancellation predicate and keep their completion until processed.
    void cancelPreview();

    void accept(Page &);
    // Source text measurements run on the existing worker in bounded idle steps.
    // Every returned count remains estimated until CSS visibility is known.
    Query<double> sourceWords(double first, double after, bool hideNonlinear) const;
    void pauseWords(bool paused);
    Post wordsChanged;
    BookClient *recover();

    bool contains(const Location &location) const
    {
        return source_.hrefIndices.contains(location.href);
    }

    int sourceItemIndex(const QString &target) const
    {
        return source_.hrefIndices.value(destination(target, source_.resources->fingerprint()).href,
                                         -1);
    }

    std::shared_ptr<WebResources> resources() const { return source_.resources; }

    bool hasPageSearchBoundary() const { return displayed_.pageEnd.valid(); }

    Location destination(const QString &token, const QByteArray &fingerprint,
                         QString *fragment = nullptr) const;
    void linkDetails(const PageLink &, std::function<void(LinkDetails)>);
    void wordAt(QPoint, std::function<void(WordSelection)>);
    void annotationPageEdges(std::function<void(AnnotationPageEdges)>);
    QString imageResource(QPoint point) const;
    void rangeRects(const QString &start, const QString &end, std::function<void(QVector<QRect>)>);
    void rangeGeometry(const QString &start, const QString &end,
                       std::function<void(AnnotationGeometry)>);
    // Resolves only the displayed spine document. Empty fragments name its body;
    // missing IDs remain unavailable in their corresponding result slot.
    void sourceMarkers(const QStringList &fragments, std::function<void(QVector<SourceMarker>)>);
    // The current label is independent of viewport counts. Resolving a new
    // document yields between bounded marker batches and never navigates it.
    void printedPage(std::function<void(QString)>);
    void printedPage(const QString &sourcePosition, std::function<void(QString)>);
    // Source ranges can use body boundaries before their documents are loaded.
    // Fragment and canonical element/text boundaries use that document's native
    // DOM or a prior result, independently of pagination.
    void sourceBoundary(const QString &target, bool hideNonlinear,
                        std::function<void(Query<double>)>);

    bool hasDefaultMainBounds() const
    {
        return !source_.mainStarts.isEmpty() || !source_.mainEnds.isEmpty();
    }

    void defaultMainBounds(bool hideNonlinear, std::function<void(Query<double>, Query<double>)>);
    // Select by source order, including multiple entries in one spine item.
    // Unvisited fragments remain unknown; spine counts stay separate.
    void chapterSelection(std::function<void(ChapterSelection)>);
    Query<double> chapterProgress(ChapterSelection, bool hideNonlinear) const;
    Query<ChapterSourceMap> chapterSourceMap(bool hideNonlinear) const;
    bool chapterUsesSpinePages(ChapterSelection) const;
    QVector<double> chapterTicks(double first, double after, bool hideNonlinear, int maximum) const;
    void searchText(const QString &, SearchCursor, SearchScope, bool first,
                    std::shared_ptr<std::atomic_bool>, std::function<void(SearchBatch)>);
    // Close detaches completions immediately. The object deletes itself after
    // the process and the outstanding worker resource request have drained.
    void close();
    // An opening that never starts a renderer still owes its source to the drain.
    static void releaseSource(Source);
    static void drain(Post);

private:
    int nextSpineIndex(int from, int direction, bool hideNonlinear) const;
    struct Transport;
    void start();
    void receive();
    bool handle(const spike::Message &);
    void send(spike::Type, const std::string & = {});
    void resource(const spike::Message &);
    void resourceChunk(quint64, unsigned);
    void submit();
    void scheduleWords();
    void sendUserStyle();
    void fail(QString);
    void settled();
    void finish(Page);
    void stopProcess();

    struct QueryReply
    {
        WordSelection word;
        AnnotationGeometry range;
        QVector<SourceMarker> markers;
    };

    void startQuery(spike::Type, std::string, std::function<void(QueryReply)>);
    void sourceAnchors(const QVector<Location> &, std::function<void(QVector<SourceMarker>)>);
    void sourceExtent(const QString &, std::function<void(Query<retained::SourceExtent>)>);
    void rememberSourceExtent(const QString &, Query<retained::SourceExtent>);
    void sourceFragmentExtents(const QStringList &,
                               std::function<void(QVector<Query<retained::SourceExtent>>)>);
    void printedPageAt(const QString &href, retained::SourceExtent, std::function<void(QString)>);
    QString previousPrintedPage(const QString &href) const;
    void finishQuery(QueryReply = {});

    struct PrintedDocument
    {
        QString href, lastLabel;
        QVector<Source::PrintedPage> targets;
        QVector<retained::SourceExtent> extents;
        int next = 0;
    };

    void resolvePrintedPage(std::shared_ptr<PrintedDocument>, spike::Revision,
                            retained::SourceExtent, std::function<void(QString)>);
    QHash<QString, std::shared_ptr<PrintedDocument>> printedDocuments_;
    QStringList printedDocumentOrder_;
    QHash<QString, Query<retained::SourceExtent>> sourceBoundaries_;
    QStringList sourceBoundaryOrder_;
    QVector<Query<double>> defaultMainProofs_;
    QVector<Query<double>> chapterStarts_;
    bool defaultMainReady_ = false;
    double defaultMainFirst_ = 0, defaultMainAfter_ = 1;

    std::unique_ptr<Transport> transport_;
    QString executable_;
    Source source_;
    QSize capacity_;
    const bool measure_;
    std::unique_ptr<FramePool> pool_;
    Completion complete_;
    Post queuedRender_;
    bool hideNonlinear_ = false;
    QVector<qint64> sourceWords_; // -1 pending, -2 unavailable
    int wordItem_ = -1;
    bool wordPending_ = false, wordsPaused_ = false, wordRetry_ = false;

    struct QueuedPreview
    {
        Post run;
        bool navigation;
    };

    QVector<QueuedPreview> queuedPreviews_;
    QVector<Post> queuedQueries_;
    std::function<void(QueryReply)> query_;
    spike::BookPage candidate_;
    Page displayed_;
    QVector<int> chapterPages_;
    LayoutGeneration observedLayout_;
    WebResources::Resource reading_;
    quint64 next_ = 0, renderId_ = 0, resourceId_ = 0;
    quint64 queryId_ = 0;
    quint64 styleId_ = 0;
    unsigned styleOffset_ = 0;
    spike::Type queryReply_ = spike::BookWordReply;
    spike::Revision queryRevision_{};
    Viewport candidateViewport_, queryViewport_;
    QSize querySize_;
    unsigned resourceOffset_ = 0;
    QSize size_;
    int index_ = 0;
    quint64 layout_ = 1;
    bool greeting_ = false, ready_ = false, reserved_ = false, failed_ = false;
    bool closing_ = false, readingPending_ = false, done_ = false;
};
} // namespace webkit
} // namespace kobalt
#endif
