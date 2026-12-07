#include "check.h"
#include "engine/webkit/book_client.h"
#include "engine/engine_worker.h"
#include "publication/local_resources.h"
#include "publication/source_lease.h"
#include "publication/page_estimate.h"
#include "publication/source_position.h"
#include "support/qt_compat.h"
#include "reading/reader_session.h"
#include "reading/rendering_mode.h"
#include "book_fixtures.h"
#include "reader_inputs.h"

#include <QGuiApplication>
#include <QTemporaryDir>
#include <QTimer>
#include <cmath>

using namespace kobalt;

// Publisher source markers use the displayed DOM, independently of visibility
// and layout. This private-runtime check never joins the public fixture lane.
int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    require(argc == 2, "Pass the standalone WebKit renderer");
    QTimer::singleShot(90000, &app, [] { require(false, "Source-marker check timed out"); });
    QTemporaryDir fixture;
    auto files = test::lookupBook();
    files["book.opf"].replace("version='2.0'", "version='3.0'");
    QByteArray body = "<html xmlns='http://www.w3.org/1999/xhtml'><head>"
                      "<title id='outside'>Outside the reading source</title></head><body>";
    for (int i = 0; i < 180; ++i)
        body += "<p id='p" + QByteArray::number(i)
                + "'>Ordinary source text 𐐀 with whitespace and punctuation.</p>";
    body += "<p id='tail'><span id='尾' style='display:none'></span>Endmarker</p></body></html>";
    body.replace("id='p90'>Ordinary", "id='p90'><span>Ordinary</span>");
    files["one.xhtml"] = body;
    files["book.opf"].replace("</manifest>",
                              "<item id='nav' href='nav.xhtml' media-type='application/xhtml+xml' "
                              "properties='nav'/><item id='third' href='three.xhtml' "
                              "media-type='application/xhtml+xml'/></manifest>");
    files["book.opf"].replace("</spine>", "<itemref idref='third'/></spine>");
    files["three.xhtml"] =
            "<html xmlns='http://www.w3.org/1999/xhtml'><body><p>Third section.</p></body></html>";
    files["two.xhtml"].replace("</body>", "<span id='end'></span></body>");
    files["nav.xhtml"] =
            "<html xmlns='http://www.w3.org/1999/xhtml' xmlns:epub='http://www.idpf.org/2007/ops'>"
            "<body><nav epub:type='toc'><ol><li><a href='one.xhtml#p0'>Part one</a>"
            "<ol><li><a href='one.xhtml#p90'>Inner</a></li></ol></li>"
            "<li><a href='one.xhtml#p120'>Later</a></li>"
            "<li><a href='two.xhtml'>Other</a></li></ol></nav>"
            "<nav epub:type='page-list'><ol><li><a href='one.xhtml#p0'>iv</a></li>"
            "<li><a href='one.xhtml#p90'>12</a></li></ol></nav></body></html>";
    require(test::writeBook(fixture.path(), "markers.epub", files), "Could not write source EPUB");
    auto spanningFiles = files;
    const auto tocEnd = spanningFiles["nav.xhtml"].indexOf("</nav>") + 6;
    spanningFiles["nav.xhtml"].replace(
            spanningFiles["nav.xhtml"].indexOf("<nav"),
            tocEnd - spanningFiles["nav.xhtml"].indexOf("<nav"),
            "<nav epub:type='toc'><ol><li><a href='one.xhtml'>Spanning</a></li>"
            "<li><a href='three.xhtml'>Final</a></li></ol></nav>");
    require(test::writeBook(fixture.path(), "spanning-chapters.epub", spanningFiles),
            "Could not write spanning-chapter EPUB");
    auto defaultFiles = files;
    defaultFiles["book.opf"].replace("idref='two'", "idref='two' linear='no'");
    defaultFiles["nav.xhtml"].replace("<li><a href='two.xhtml'>Other</a></li>",
                                      "<li><a href='two.xhtml'>Other</a></li>"
                                      "<li><a href='three.xhtml'>Tail</a></li>");
    defaultFiles["nav.xhtml"].replace(
            "</body>",
            "<nav epub:type='landmarks'><ol>"
            "<li><a epub:type='backmatter' href='one.xhtml#p150'>Back</a></li>"
            "<li><a epub:type='bodymatter' href='one.xhtml#p15'>Body</a></li>"
            "<li><a epub:type='bodymatter' href='one.xhtml#absent'>Missing body</a></li>"
            "<li><a epub:type='index' href='one.xhtml#p0'>Front index</a></li>"
            "<li><a epub:type='bodymatter' href='three.xhtml#later-body'>Later body</a></li>"
            "<li><a epub:type='index' href='three.xhtml#later-index'>Later index</a></li>"
            "</ol></nav></body>");
    require(test::writeBook(fixture.path(), "default-ranges.epub", defaultFiles),
            "Could not write default-range EPUB");
    auto guideFiles = defaultFiles;
    guideFiles["book.opf"].replace("version='3.0'", "version='2.0'");
    guideFiles["book.opf"].replace(
            "</package>",
            "<guide><reference type='index' href='one.xhtml#p0'/>"
            "<reference type='bibliography' href='one.xhtml#p150'/>"
            "<reference type='text' href='one.xhtml#p15'/></guide></package>");
    require(test::writeBook(fixture.path(), "guide-ranges.epub", guideFiles),
            "Could not write EPUB 2 default-range EPUB");
    auto missingStartFiles = defaultFiles;
    missingStartFiles["nav.xhtml"].replace("href='one.xhtml#p15'", "href='one.xhtml#absent-start'");
    missingStartFiles["nav.xhtml"].replace(
            "<li><a epub:type='bodymatter' href='three.xhtml#later-body'>Later body</a></li>", "");
    require(test::writeBook(fixture.path(), "missing-start-ranges.epub", missingStartFiles),
            "Could not write unavailable-start EPUB");
    auto deferredFiles = defaultFiles;
    deferredFiles["nav.xhtml"].replace("one.xhtml#p150", "two.xhtml#end");
    deferredFiles["two.xhtml"].replace("<span id='end'></span>", "<p id='end'>Back matter.</p>");
    require(test::writeBook(fixture.path(), "deferred-ranges.epub", deferredFiles),
            "Could not write deferred-range EPUB");
    auto lease = std::make_shared<SourceLease>();
    webkit::Source source;
    source.lease = lease;
    double firstSpineEnd = 0;
    double secondSpineEnd = 0;
    QByteArray fingerprint;
    QEventLoop admitted;
    qt::invoke(
            engineWorker(),
            [&] {
                QString error;
                source.resources =
                        openLocalWebResources(fixture.filePath("markers.epub"), lease, &error);
                require(bool(source.resources), qPrintable(error));
                source.spine = source.resources->spine();
                source.progress = source.resources->progressMap();
                firstSpineEnd = source.progress.boundary(1, 0, false).value();
                secondSpineEnd = source.progress.boundary(2, 0, false).value();
                fingerprint = source.resources->fingerprint();
                for (const auto &href : source.spine)
                    source.uris.append(source.resources->url(href));
                source.indexSpine();
                auto repeated = source;
                repeated.spine.append(source.spine.first());
                repeated.uris.append(source.uris.first());
                repeated.indexSpine();
                require(repeated.uriIndices.value(source.uris.first(), -1) == 0
                                && repeated.hrefIndices.value(source.spine.first(), -1) == 0,
                        "Indexed URI navigation changed duplicate-spine destination semantics");
                auto &pages = source.printedPages[source.spine.first()];
                for (int i = 0; i < 20; ++i)
                    pages.append({ QStringLiteral("missing%1").arg(i), "invalid" });
                // Deliberately shuffled metadata must follow resolved DOM order.
                pages.append(webkit::Source::PrintedPage{ "p90", "12" });
                pages.append(webkit::Source::PrintedPage{ "p0", "iv" });
                pages.append(webkit::Source::PrintedPage{ "tail", "13" });
                source.printedPages[source.spine[1]].append(
                        webkit::Source::PrintedPage{ "missing-print-marker", "unproven" });
                source.mainStarts = { QString::fromUtf8(source.uris[0]) + "#p15",
                                      QString::fromUtf8(source.uris[0]) + "#absent" };
                source.mainEnds = { QString::fromUtf8(source.uris[1]) + "#end" };
                source.chapters = source.resources->navigationData().chapters;
                source.chapters.append(
                        { "Shared destination", QString::fromUtf8(source.uris[0]) + "#p90" });
                for (int i = 0; i < 20; ++i)
                    source.chapters.append(
                            { "Unavailable",
                              QString::fromUtf8(source.uris[0])
                                      + QStringLiteral("#missing-chapter-%1").arg(i) });
                source.chapters.append(
                        { "Outside", QString::fromUtf8(source.uris[0]) + "#outside" });
                source.chapters.append(
                        ChapterLink{ "Foreign", "kobalt-epub://other/one.xhtml#p0" });
                source.chapters.append(
                        { "Deferred",
                          QString::fromUtf8(source.uris[2]) + "#missing-late-chapter" });
                source.indexSpine();
                require(source.printedSpineItems == QVector<int>({ 0, 1 }),
                        "Publication marker documents were not indexed in spine order");
                qt::invoke(&app, [&] { admitted.quit(); }, Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
    admitted.exec();
    auto *client = new webkit::BookClient(QString::fromLocal8Bit(argv[1]), std::move(source),
                                          QSize(640, 800));
    client->pauseWords(true);
    quint64 layout = 0;
    const auto render = [&](QSize size, unsigned pixels, const Location &target = Location{}) {
        QEventLoop loop;
        webkit::Page page;
        bool complete = false;
        retained::Appearance appearance;
        appearance.fontPixels = pixels;
        client->render(
                size, appearance, 0, ++layout,
                [&](webkit::Page value) {
                    page = std::move(value);
                    complete = true;
                    loop.quit();
                },
                target);
        if (!complete)
            loop.exec();
        require(!page.image.isNull(), qPrintable(page.error));
        client->accept(page);
        return page;
    };
    const auto markers = [&](const QStringList &fragments) {
        QEventLoop loop;
        QVector<webkit::SourceMarker> result;
        bool complete = false;
        client->sourceMarkers(fragments, [&](QVector<webkit::SourceMarker> value) {
            result = std::move(value);
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return result;
    };
    const auto printedPage = [&] {
        QEventLoop loop;
        QString label;
        bool complete = false;
        client->printedPage([&](QString value) {
            label = value;
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return label;
    };
    const auto boundaryTarget = [&](const QString &target) {
        QEventLoop loop;
        Query<double> result;
        bool complete = false;
        client->sourceBoundary(target, false, [&](auto value) {
            result = value;
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return result;
    };
    const auto boundary = [&](const Location &location) {
        return boundaryTarget(sourcePositionToken(location, fingerprint));
    };
    const auto historicalLabel = [&](const Location &location) {
        QEventLoop loop;
        QString result;
        bool complete = false;
        client->printedPage(sourcePositionToken(location, fingerprint), [&](QString value) {
            result = std::move(value);
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return result;
    };
    const auto defaultBounds = [&] {
        QEventLoop loop;
        QPair<Query<double>, Query<double>> result;
        bool complete = false;
        client->defaultMainBounds(false, [&](auto first, auto after) {
            result = qMakePair(first, after);
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return result;
    };
    const auto chapterSelection = [&] {
        QEventLoop loop;
        ChapterSelection result;
        bool complete = false;
        client->chapterSelection([&](auto value) {
            result = value;
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return result;
    };
    auto first = render(QSize(480, 640), 24);
    require(!client->sourceWords(0, 1, false).ready(),
            "First frame waited for source counts despite the paused counter");
    AnnotationPageEdges pageEdges;
    QEventLoop edgesDone;
    bool edgesReady = false;
    client->annotationPageEdges([&](AnnotationPageEdges value) {
        pageEdges = std::move(value);
        edgesReady = true;
        edgesDone.quit();
    });
    if (!edgesReady)
        edgesDone.exec();
    require(pageEdges.first.text == "Ordinary" && !pageEdges.last.text.isEmpty()
                    && !pageEdges.first.rectangles.isEmpty() && !pageEdges.last.rectangles.isEmpty()
                    && pageEdges.continuesAfter && !pageEdges.continuesBefore,
            "WebKit page-edge selection did not expose current text geometry and continuation");
    Location crossEnd;
    crossEnd.href = "two.xhtml";
    crossEnd.path = { 0 };
    crossEnd.offset = 5;
    crossEnd.after = false;
    AnnotationGeometry crossGeometry;
    QEventLoop geometryDone;
    client->rangeGeometry(pageEdges.first.start, sourcePositionToken(crossEnd, fingerprint),
                          [&](AnnotationGeometry value) {
                              crossGeometry = std::move(value);
                              QTimer::singleShot(0, &geometryDone, &QEventLoop::quit);
                          });
    geometryDone.exec();
    require(!crossGeometry.rectangles.isEmpty() && crossGeometry.start.visible
                    && !crossGeometry.end.visible,
            "Cross-section highlight geometry did not clip to the displayed document");
    const auto firstImageKey = first.image.cacheKey();
    QEventLoop counted;
    client->wordsChanged = [&] {
        if (client->sourceWords(0, 1, false).ready())
            counted.quit();
    };
    client->pauseWords(false);
    if (!client->sourceWords(0, 1, false).ready())
        counted.exec();
    client->wordsChanged = {};
    const auto totalWords = client->sourceWords(0, 1, false);
    const auto firstWords = client->sourceWords(0, firstSpineEnd, false);
    qint64 expected = 0;
    for (const auto *href : { "one.xhtml", "two.xhtml", "three.xhtml" })
        expected += measurePageEstimate(files[href]).words;
    require(totalWords.ready() && !totalWords.exact() && totalWords.basis() == QueryBasis::Words
                    && qRound64(totalWords.value()) == expected && firstWords.ready()
                    && qRound64(firstWords.value()) == measurePageEstimate(body).words
                    && first.image.cacheKey() == firstImageKey,
            "Source counts lost confidence, altered the frame or disagreed with shared measurements");

    const auto original = first.image.copy();
    const auto earlyTarget =
            QString::fromUtf8(client->resources()->url(client->resources()->spine().first()))
            + "#p90";
    const auto earlyBoundary = boundaryTarget(earlyTarget);
    require(earlyBoundary.ready(), "Cannot learn a boundary before ToC batches complete");
    for (int i = 0; i < 80; ++i) {
        Location absent;
        absent.href = client->resources()->spine().first();
        absent.path = { 1800000 + i };
        require(boundary(absent).state() == QueryState::Unsupported,
                "Cannot evict an independently learned ToC boundary");
    }
    Location earlyOther;
    earlyOther.href = client->resources()->spine()[1];
    auto earlyPage = render(QSize(480, 640), 24, earlyOther);
    require(boundaryTarget(earlyTarget).ready()
                    && boundaryTarget(earlyTarget).value() == earlyBoundary.value(),
            "An independently learned manual boundary was not retained with ToC proofs");
    earlyPage.image = {};
    first.image = {};
    earlyOther.href = client->resources()->spine().first();
    first = render(QSize(480, 640), 24, earlyOther);
    bool staleChaptersDone = false;
    client->chapterSelection([&](auto selection) {
        require(selection.current == -1, "A superseded chapter query selected a stale passage");
        staleChaptersDone = true;
    });
    first = render(QSize(480, 640), 24);
    require(staleChaptersDone && first.image == original,
            "Chapter lookup delayed or changed a foreground render");
    require((chapterSelection() == ChapterSelection{ 0, 1, 0, 0 }),
            "Source chapter selection lost the first entry, next entry or count confidence");
    require(!client->chapterUsesSpinePages(chapterSelection()),
            "A nested fragment chapter claimed whole-spine page counts");
    const auto firstChapterProgress = client->chapterProgress(chapterSelection(), false);
    require(firstChapterProgress.ready() && !firstChapterProgress.exact()
                    && firstChapterProgress.basis() == QueryBasis::Bytes
                    && firstChapterProgress.value() == 0,
            "Source chapter progress used page counts at the chapter start");
    require(printedPage() == "iv", "Current publisher label did not resolve across marker batches");
    const QStringList fragments = { "",       "p0",     "p90", "tail", QString::fromUtf8("尾"),
                                    "absent", "outside" };
    const auto before = markers(fragments);
    const auto defaultMarkers = markers({ "p15", "p150" });
    require(defaultMarkers.size() == 2 && defaultMarkers[0].source.valid()
                    && defaultMarkers[1].source.valid(),
            "Default source-range markers are unavailable");
    const double defaultFirst = firstSpineEnd * defaultMarkers[0].source.fraction();
    const double defaultAfter = firstSpineEnd * defaultMarkers[1].source.fraction();
    const auto later = markers({ "p120" });
    require(later.size() == 1 && later[0].source.valid(), "Later chapter marker is unavailable");
    const double mainEnd = firstSpineEnd * later[0].source.fraction();
    const auto rounded = [](double value) { return std::round(value * 1000000) / 1000000; };
    require(client->chapterTicks(0, 1, false, 20).isEmpty(),
            "Unvisited fragment targets produced a partial set of whole-book ticks");
    require(client->chapterTicks(0, firstSpineEnd, false, 20)
                    == QVector<double>({ rounded(before[2].source.fraction()),
                                         rounded(later[0].source.fraction()) }),
            "An irrelevant unvisited document delayed scoped source ticks");
    require(before.size() == fragments.size() && before[0].source.valid()
                    && before[0].source.before == 0 && before[1].source.before == 0
                    && before[2].source.before > 0
                    && before[3].source.before > before[2].source.before && before[4].source.valid()
                    && before[4].anchor.valid()
                    && before[4].source.before == before[3].source.before && !before[5].source.ready
                    && !before[6].source.ready && before[4].source.total == before[0].source.total,
            "Publisher markers lost body, hidden, Unicode, outside-body or missing-ID semantics");
    const auto elementBoundary = boundary(before[2].anchor);
    require(elementBoundary.ready()
                    && std::abs(elementBoundary.value()
                                - firstSpineEnd * before[2].source.fraction())
                            < 1e-9,
            "Canonical element boundary disagreed with its native fragment marker");
    auto nestedAnchor = before[2].anchor;
    nestedAnchor.path.append(0);
    require(boundary(nestedAnchor).ready()
                    && boundary(nestedAnchor).value() == elementBoundary.value(),
            "Nested canonical element boundary lost its source order");
    auto textAnchor = before[2].anchor;
    textAnchor.offset = 17;
    const auto textBoundary = boundary(textAnchor);
    require(textBoundary.ready() && textBoundary.value() > elementBoundary.value(),
            "Canonical text offset did not advance its native source boundary");
    require(historicalLabel(textAnchor) == "12" && historicalLabel(before[3].anchor) == "13"
                    && historicalLabel(before[1].anchor) == "iv" && printedPage() == "iv",
            "Historical print labels used the displayed passage instead of the requested source");
    auto badAnchor = before[2].anchor;
    badAnchor.path.append(2000000);
    require(boundary(badAnchor).state() == QueryState::Unsupported,
            "An absent native element stayed pending after native confirmation");
    badAnchor = textAnchor;
    badAnchor.offset = 2000000;
    require(!boundary(badAnchor).ready(),
            "An absent native text offset invented a source boundary");
    auto unloaded = textAnchor;
    unloaded.href = client->resources()->spine().last();
    require(boundary(unloaded).state() == QueryState::PendingLayout,
            "An unloaded document was confused with a confirmed-invalid source target");
    QStringList oversized;
    for (int i = 0; i < 17; ++i)
        oversized.append(QStringLiteral("p0"));
    require(markers(oversized).isEmpty() && markers({ QString(513, 'x') }).isEmpty()
                    && markers({ QString(QChar(0)) }).isEmpty() && markers({}).isEmpty(),
            "Unbounded source-marker query was accepted");
    require(first.image == original, "Source query changed displayed pixels");
    first.image = {};
    auto reflow = render(QSize(620, 780), 32);
    require(printedPage() == "iv", "Current publisher label changed after reflow");
    AnnotationGeometry reflowedSelection;
    QEventLoop reflowGeometryDone;
    client->rangeGeometry(pageEdges.first.start, pageEdges.first.end,
                          [&](AnnotationGeometry value) {
                              reflowedSelection = std::move(value);
                              QTimer::singleShot(0, &reflowGeometryDone, &QEventLoop::quit);
                          });
    reflowGeometryDone.exec();
    require(!reflowedSelection.rectangles.isEmpty() && reflowedSelection.start.visible
                    && reflowedSelection.end.visible
                    && reflowedSelection.rectangles != pageEdges.first.rectangles,
            "Saved source selection did not obtain fresh geometry after reflow");
    const auto after = markers(fragments);
    textAnchor.after = false; // A fresh query after reflow, rather than a cached result.
    require(boundary(textAnchor).ready() && boundary(textAnchor).value() == textBoundary.value(),
            "Canonical source boundary changed after reflow");
    require(historicalLabel(textAnchor) == "12", "Historical print label changed after reflow");
    require(after.size() == before.size(), "Source markers lost after reflow");
    for (int i = 0; i < before.size(); ++i)
        require(after[i].source.ready == before[i].source.ready
                        && after[i].source.before == before[i].source.before
                        && after[i].source.total == before[i].source.total
                        && after[i].anchor == before[i].anchor,
                "Source markers depended on layout geometry");
    const auto partialDefaults = defaultBounds();
    require(!partialDefaults.first.ready() && !partialDefaults.second.ready(),
            "An unvisited default end was guessed");
    for (int i = 0; i < 80; ++i) {
        auto absent = textAnchor;
        absent.path.append(1900000 + i);
        require(boundary(absent).state() == QueryState::Unsupported,
                "Cannot exercise the bounded source-result cache");
    }
    require(historicalLabel(textAnchor) == "12", "Cannot restore the historical-label test point");
    reflow.image = {};
    bool staleCompleted = false;
    bool staleBoundaryCompleted = false;
    auto staleAnchor = textAnchor;
    ++staleAnchor.offset;
    client->sourceBoundary(sourcePositionToken(staleAnchor, fingerprint), false, [&](auto stale) {
        require(!stale.ready(), "Canonical source boundary escaped its displayed revision");
        staleBoundaryCompleted = true;
    });
    client->sourceMarkers({ "p90" }, [&](QVector<webkit::SourceMarker> stale) {
        require(stale.isEmpty(), "Source markers escaped their displayed revision");
        staleCompleted = true;
    });
    auto foreground = render(QSize(480, 640), 24);
    require(staleCompleted && staleBoundaryCompleted,
            "Foreground work did not complete the superseded source queries");
    require(foreground.image == original, "Marker query interfered with foreground reflow");
    foreground.image = {};
    Location other;
    other.href = client->resources()->spine().last();
    auto otherPage = render(QSize(480, 640), 24, other);
    require(printedPage().isEmpty(),
            "A continuing print label skipped an unloaded intervening page list");
    otherPage.image = {};
    other.href = client->resources()->spine()[1];
    otherPage = render(QSize(480, 640), 24, other);
    require(printedPage() == "13", "Print label did not continue into the next spine document");
    require(!client->chapterProgress(chapterSelection(), false).ready(),
            "An unknown next fragment supplied a guessed final chapter percentage");
    const auto learnedDefaults = defaultBounds();
    require(learnedDefaults.first.ready() && learnedDefaults.second.ready()
                    && std::abs(learnedDefaults.first.value() - defaultFirst) < 1e-9
                    && std::abs(learnedDefaults.second.value() - secondSpineEnd) < 1e-9,
            "Unrelated source lookups evicted an already proved default boundary");
    const auto chapterTarget =
            QString::fromUtf8(client->resources()->url(client->resources()->spine().first()))
            + "#p90";
    const auto chapterBoundary = boundaryTarget(chapterTarget);
    require(chapterBoundary.ready()
                    && std::abs(chapterBoundary.value() - elementBoundary.value()) < 1e-9,
            "A learned ToC boundary became pending after unrelated source-query eviction");
    auto uncached = textAnchor;
    uncached.offset += 2;
    require(historicalLabel(textAnchor) == "12" && historicalLabel(uncached).isEmpty(),
            "Foreign print labels lost a cached source or borrowed the displayed DOM");
    otherPage.image = {};
    other.href = client->resources()->spine().last();
    otherPage = render(QSize(480, 640), 24, other);
    require(printedPage() == "13",
            "A resolved missing marker prevented continuation through the spine");
    require(chapterSelection().current == 3,
            "An unlisted trailing file lost its preceding source chapter");
    const auto finalChapterProgress = client->chapterProgress(chapterSelection(), false);
    require(finalChapterProgress.ready() && finalChapterProgress.value() == 1,
            "Unlisted trailing content enlarged the final chapter's source range");
    require(!client->chapterUsesSpinePages(chapterSelection()),
            "An unlisted trailing file borrowed its preceding chapter's page count");
    const auto sourceTicks = client->chapterTicks(0, 1, false, 20);
    require(sourceTicks
                            == QVector<double>({ rounded(elementBoundary.value()), rounded(mainEnd),
                                                 rounded(firstSpineEnd) })
                    && client->chapterTicks(0, 1, false, 2).isEmpty(),
            "Source ticks lost ordering, scale or the bar's density limit");
    {
        webkit::Source tickSource;
        tickSource.resources = client->resources();
        tickSource.lease = std::make_shared<SourceLease>();
        tickSource.spine = { "a", "b", "c", "d" };
        tickSource.linearSpine = { true, false, true, true };
        tickSource.progress = SpineProgress({ 100, 100, 100, 100 }, tickSource.linearSpine);
        for (const auto &href : tickSource.spine) {
            const auto uri = QByteArray("kobalt-epub://book-tick-model/") + href.toUtf8();
            tickSource.uris.append(uri);
            tickSource.chapters.append({ href, QString::fromUtf8(uri) });
        }
        tickSource.chapters.append(
                { "Unvisited nested", QString::fromUtf8(tickSource.uris[1]) + "#unknown", -1, 1 });
        tickSource.indexSpine();
        auto *tickModel = new webkit::BookClient({}, std::move(tickSource), QSize(64, 64));
        require(tickModel->chapterTicks(0, 1, false, 20) == QVector<double>({ 0.25, 0.5, 0.75 })
                        && tickModel->chapterTicks(0, 1, true, 20)
                                == QVector<double>({ rounded(1.0 / 3), rounded(2.0 / 3) }),
                "Unneeded nested fragments delayed body ticks or non-linear flow changed their scale");
        require(!tickModel->chapterSourceMap(false).ready(),
                "Unvisited nested content produced an incomplete source length graph");
        const auto filteredMap = tickModel->chapterSourceMap(true);
        require(filteredMap.ready() && !filteredMap.exact()
                        && filteredMap.basis() == QueryBasis::Bytes
                        && filteredMap.value().starts
                                == QVector<double>({ 0, -1, 1.0 / 3, 2.0 / 3, -1 }),
                "Filtered source graph waited for excluded content or changed its scale");
        const QVector<ChapterLink> unordered = { { "Later", "later" },
                                                 { "First", "first" },
                                                 { "Duplicate", "duplicate" } };
        const auto lengths = chapterSourceLengths(unordered, { { 0.5, 0, 0 }, 0.75 });
        require(lengths.size() == 3 && lengths[0].title == "First" && lengths[0].words == 0
                        && lengths[1].words == 500000000 && lengths[2].words == 250000000
                        && lengths[1].page == -1,
                "Source graph lost source order, duplicate boundaries or its exclusive end");
        tickModel->close();
        require(!tickModel->chapterProgress({}, false).ready(),
                "A closing source client retained usable chapter progress");
    }
    otherPage.image = {};
    other.href = client->resources()->spine()[1];
    otherPage = render(QSize(480, 640), 24, other);
    require(client->chapterUsesSpinePages(chapterSelection()),
            "A proved body-to-exclusive-spine-end chapter lost its measured pages");
    otherPage.image = {};
    auto chapterPoint = before[2].anchor;
    chapterPoint.path = { 105 };
    otherPage = render(QSize(480, 640), 24, chapterPoint);
    require((chapterSelection() == ChapterSelection{ 4, 2, 0, 0 }),
            "Source chapter selection ignored nested entries or equal-source row order");
    const auto nestedProgress = client->chapterProgress(chapterSelection(), false);
    require(nestedProgress.ready()
                    && std::abs(nestedProgress.value()
                                - (firstSpineEnd * otherPage.source.fraction()
                                   - elementBoundary.value())
                                        / (mainEnd - elementBoundary.value()))
                            < 1e-9,
            "Nested chapter percentage used the whole spine instead of its own source range");
    otherPage.image = {};
    chapterPoint.path = { 140 };
    otherPage = render(QSize(480, 640), 32, chapterPoint);
    require((chapterSelection() == ChapterSelection{ 2, 3, 0, 0 }),
            "Source chapter selection depended on NAV order, layout or the general cache");
    require(client->chapterTicks(0, 1, false, 20) == sourceTicks,
            "Reflow or cache eviction moved learned source ticks");
    otherPage.image = {};
    client->close();
    QEventLoop drained;
    webkit::BookClient::drain([&] { drained.quit(); });
    drained.exec();
    auto session = std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
    session->setPublisherPageNumbers(true);
    const auto path = fixture.filePath("markers.epub");
    const auto sessionLease = std::make_shared<SourceLease>();
    OpenRequest request{
        path, path, QSize(480, 640), {}, {}, sessionLease, localResourceFactory(path, sessionLease)
    };
    request.backend = renderingEngine::Backend::WebKit;
    request.webKitRenderer = QString::fromLocal8Bit(argv[1]);
    QEventLoop reading;
    const auto ready = [&] {
        if (!session->busy() && session->currentPrintedPage() == "iv"
            && session->contentsSelection().current == 0)
            reading.quit();
    };
    session->updated = ready;
    session->open(std::move(request), [&](OpeningResult result) {
        require(result.ready(), "Publisher-label session could not open");
        ready();
    });
    reading.exec();
    const auto firstSessionImage = session->image().copy();
    const auto firstSessionLayout = session->layoutRevision();
    const auto sessionTicks = QVector<double>({ rounded(mainEnd), rounded(firstSpineEnd) });
    require(session->chapterTicks() == sessionTicks,
            "Shared progress did not publish source ticks after chapter resolution");
    require(session->chapterPage() == 0 && session->chapterPages() == 0
                    && !session->chapterPagesEstimated()
                    && session->chapterPageCount().pages == session->pages(),
            "A ToC chapter exposed the measured spine count as its own pages");
    const auto localThumbnail = [&](int page) {
        QEventLoop rendered;
        QImage image;
        bool complete = false;
        session->previewPage(page, QSize(120, 160), [&](QImage value) {
            image = std::move(value);
            complete = true;
            rendered.quit();
        });
        if (!complete)
            rendered.exec();
        return image;
    };
    require(session->page() == 0 && session->pages() > 4,
            "The local-preview fixture does not span enough observed pages");
    const auto firstThumbnail = localThumbnail(0);
    const auto distantThumbnail = localThumbnail(3);
    require(!distantThumbnail.isNull() && distantThumbnail != firstThumbnail
                    && session->image() == firstSessionImage && session->page() == 0
                    && session->layoutRevision() == firstSessionLayout
                    && session->chapterTicks() == sessionTicks,
            "A non-adjacent preview changed the reading frame, layout or source metadata");
    for (int i = 0; i < 3; ++i) {
        require(session->turn(1), "Cannot reach the non-adjacent preview by ordinary page turns");
        reading.exec();
    }
    require(session->page() == 3 && localThumbnail(3) == distantThumbnail
                    && localThumbnail(0) == firstThumbnail,
            "Non-adjacent forward/reverse previews did not match their actual reading pages");
    require(session->goToFraction(0), "Cannot restore the source after preview checks");
    reading.exec();
    bool cancelledPreviewEscaped = false;
    session->previewPage(4, QSize(120, 160), [&](QImage) { cancelledPreviewEscaped = true; });
    require(session->turn(1), "A non-adjacent preview blocked a foreground turn");
    reading.exec();
    require(!cancelledPreviewEscaped && session->page() == 1,
            "A cancelled non-adjacent preview escaped or discarded the foreground turn");
    require(session->goToFraction(0), "Cannot restore the initial passage after cancellation");
    reading.exec();
    require(!cancelledPreviewEscaped && session->image() == firstSessionImage,
            "Preview cancellation changed the restored reading page");
    require(session->currentPrintedPosition() == "iv", "Current passage lost its publisher label");
    const auto historicalPositions =
            QStringList{ sourcePositionToken(before[1].anchor, fingerprint),
                         sourcePositionToken(textAnchor, fingerprint),
                         sourcePositionToken(textAnchor, fingerprint),
                         sourcePositionToken(before[3].anchor, fingerprint), "invalid-position" };
    QHash<QString, QString> historyLabels;
    QEventLoop history;
    session->printedPageLabels(historicalPositions, [&](auto labels) {
        historyLabels = std::move(labels);
        history.quit();
    });
    history.exec();
    require(historyLabels.size() == 3 && historyLabels.value(historicalPositions[0]) == "iv"
                    && historyLabels.value(historicalPositions[1]) == "12"
                    && historyLabels.value(historicalPositions[3]) == "12"
                    && session->image() == firstSessionImage
                    && session->layoutRevision() == firstSessionLayout,
            "Session return-history labels lost source positions or changed the reading page");
    session->setPublisherPageNumbers(false);
    require(session->currentPrintedPage().isEmpty() && session->currentPrintedPosition().isEmpty()
                    && session->image() == firstSessionImage
                    && session->layoutRevision() == firstSessionLayout,
            "Turning publisher labels off retained stale labels or rendered the page");
    session->setPublisherPageNumbers(true);
    if (session->currentPrintedPage() != "iv")
        reading.exec();
    require(session->image() == firstSessionImage
                    && session->layoutRevision() == firstSessionLayout,
            "Turning publisher labels on rendered the page");
    session->editAppearance(appearance::Patch(qt::object({ { "font_pixels", 32 } })));
    reading.exec();
    require(session->currentPrintedPage() == "iv", "Session reflow lost its publisher label");
    require(session->chapterTicks() == sessionTicks, "Session reflow moved source progress ticks");
    session->updated = [&] {
        if (!session->busy() && session->contentsSelection().current == 1)
            reading.quit();
    };
    require(session->goToFraction((elementBoundary.value() + mainEnd) / 2),
            "Cannot inspect a nested source chapter");
    reading.exec();
    require(session->chapterTitle() == "Inner" && session->contentsSelection().next == 2
                    && session->contentsSelection().page == 0
                    && session->chapterPageCount().paging == ChapterProgress::Paging::SpineItem,
            "Session selected the first spine ToC entry or invented chapter pagination");
    const auto nestedSessionProgress = session->chapterSourceProgress();
    require(nestedSessionProgress.ready() && !nestedSessionProgress.exact()
                    && nestedSessionProgress.basis() == QueryBasis::Bytes
                    && std::abs(nestedSessionProgress.value()
                                - (session->progressFraction() - elementBoundary.value())
                                        / (mainEnd - elementBoundary.value()))
                            < 1e-9,
            "Shared chapter percentage did not preserve native source scope or confidence");
    {
        const auto selected = session->contentsSelection();
        const auto image = session->image().copy();
        ReaderSession preview(test::readerFonts(), test::readerPlaceholder());
        QEventLoop rendered;
        preview.openPreview(*session, QSize(480, 640), [&](QString error) {
            require(error.isEmpty(), qPrintable(error));
            rendered.quit();
        });
        rendered.exec();
        require(preview.contentsSelection() == selected && preview.chapterTitle() == "Inner"
                        && session->contentsSelection() == selected && session->image() == image
                        && preview.chapterSourceProgress().ready()
                        && preview.chapterSourceProgress().value() == nestedSessionProgress.value(),
                "Appearance preview lost or replaced the confirmed source chapter");
        require(preview.chapterPage() == 0 && preview.chapterPages() == 0,
                "Appearance preview exposed unscoped chapter pages");
    }
    session->updated = ready;
    require(session->goToFraction(0), "Cannot return from the source chapter check");
    reading.exec();
    const auto actions = [&](int chapter) {
        QEventLoop loop;
        bool complete = false;
        QVector<ReaderSession::ChapterBoundaryAction> result;
        session->chapterBoundaryActions(chapter, [&](auto value) {
            result = std::move(value);
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return result;
    };
    const auto mark = [&](int chapter, bool start, bool reset = false) {
        for (const auto &action : actions(chapter))
            if (action.start == start && action.reset == reset)
                return action.apply();
        return false;
    };
    require(mark(3, false), "Cannot mark the final listed chapter as the main-text end");
    require(session->goToFraction(secondSpineEnd / 10), "Cannot inspect the trailing boundary");
    reading.exec();
    require(std::abs(session->mainProgress() - session->progressFraction() / secondSpineEnd) < 1e-9,
            "The final listed chapter included an unlisted trailing spine file");
    require(mark(3, false, true) && session->goToFraction(0),
            "Cannot restore the source range after its trailing-boundary check");
    reading.exec();
    const auto unmarked = session->image().copy();
    const auto unmarkedLayout = session->layoutRevision();
    require(mark(0, false) && session->hasMainTextBoundary()
                    && session->mainSourceProgress().ready()
                    && session->mainSourceProgress().basis() == QueryBasis::Bytes
                    && !session->mainSourceProgress().exact() && session->mainPages() == 0
                    && session->mainPage() == -1,
            "Native main-text marks invented page counts or lost source confidence");
    require(session->image() == unmarked && session->layoutRevision() == unmarkedLayout,
            "Marking a source range rendered the page");
    require(session->chapterTicks()
                    == QVector<double>({ rounded(elementBoundary.value() / mainEnd) }),
            "Main-text ticks did not use the same source scale as main progress");
    require(mark(1, true) && session->mainTextMarks().contains("end"),
            "Setting the first manual start discarded a compatible end");
    require(mark(1, true, true) && mark(0, true) && session->mainTextMarks().contains("end")
                    && mark(1, true) && !session->mainTextMarks().contains("end"),
            "Moving an existing manual start forward did not restore the default end");
    require(mark(1, true, true) && mark(0, false), "Cannot restore the test source interval");
    require(session->goToFraction(mainEnd / 2), "Cannot navigate inside the source main text");
    reading.exec();
    require(session->mainSourceProgress().ready()
                    && std::abs(session->mainProgress() - session->progressFraction() / mainEnd)
                            < 1e-9,
            "Main-text end excluded a nested entry or used page-count progress");
    require(mark(2, true) && !session->mainTextMarks().contains("end")
                    && session->mainProgress() == 0,
            "Moving the source start forward did not restore the default end");
    require(mark(2, true, true) && !session->hasMainTextBoundary()
                    && session->mainTextMarks().isEmpty(),
            "Restoring source boundaries retained manual choices");
    require(mark(0, false), "Cannot recreate the main-text choice for reopening");
    auto saved = session->state();
    saved["fingerprint"] = QString::fromLatin1(fingerprint);
    const auto savedMarks = session->mainTextMarks();
    require(!savedMarks.value("end").toObject().contains("anchor"),
            "Native chapter choice stored a foreign Blaze anchor");
    session->updated = [&] {
        if (!session->busy() && session->sourceLocation().href == "two.xhtml"
            && session->currentPrintedPage() == "12")
            reading.quit();
    };
    require(session->goToChapter(3), "Cannot visit the next native spine document");
    reading.exec();
    require(session->currentPrintedPosition() == "12",
            "Session did not carry a resolved publisher label across its spine boundary");
    session.reset();
    ReaderSession::drain([&] { drained.quit(); });
    drained.exec();
    // Existing records can move between engines without storing a native URI
    // as Blaze's XPointer anchor. Each engine resolves the index/title choice.
    renderingMode::setOverride(0);
    session = std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
    const auto blazeLease = std::make_shared<SourceLease>();
    OpenRequest blaze{
        path, path, QSize(480, 640), saved, {}, blazeLease, localResourceFactory(path, blazeLease)
    };
    session->open(std::move(blaze), [&](OpeningResult result) {
        require(result.ready(), "Blaze could not open native main-text choices");
        reading.quit();
    });
    reading.exec();
    const auto blazeMarks = session->mainTextMarks();
    const auto blazeEnd = blazeMarks.value("end").toObject();
    require(blazeEnd.value("index").toInt(-1) == 0
                    && blazeEnd.value("title").toString() == "Part one"
                    && !blazeEnd.value("anchor").toString().isEmpty(),
            "Blaze did not reconstruct the compatible chapter choice");
    saved = session->state();
    saved["fingerprint"] = QString::fromLatin1(fingerprint);
    session.reset();
    ReaderSession::drain([&] { drained.quit(); });
    drained.exec();
    renderingMode::setOverride(-1);
    session = std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
    const auto nativeLease = std::make_shared<SourceLease>();
    OpenRequest native{
        path, path, QSize(480, 640), saved, {}, nativeLease, localResourceFactory(path, nativeLease)
    };
    native.backend = renderingEngine::Backend::WebKit;
    native.webKitRenderer = QString::fromLocal8Bit(argv[1]);
    session->updated = [&] {
        if (!session->busy() && session->mainSourceProgress().ready())
            reading.quit();
    };
    session->open(std::move(native), [&](OpeningResult result) {
        require(result.ready(), "Native reader could not reopen Blaze main-text choices");
    });
    reading.exec();
    require(session->mainTextMarks() == blazeMarks && session->hasMainTextBoundary(),
            "Native reader discarded Blaze's compatible source anchor");
    session.reset();
    ReaderSession::drain([&] { drained.quit(); });
    drained.exec();
    const auto openDefaults = [&](const QString &name, QJsonObject state = {},
                                  bool waitForRange = true) {
        session = std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
        const auto sourcePath = fixture.filePath(name);
        const auto access = std::make_shared<SourceLease>();
        OpenRequest input{ sourcePath,
                           sourcePath,
                           QSize(480, 640),
                           state,
                           {},
                           access,
                           localResourceFactory(sourcePath, access) };
        input.backend = renderingEngine::Backend::WebKit;
        input.webKitRenderer = QString::fromLocal8Bit(argv[1]);
        session->updated = [&] {
            if (!session->busy() && session->mainSourceProgress().ready()
                && session->chapterSourceProgress().ready())
                reading.quit();
        };
        session->open(std::move(input), [&](OpeningResult result) {
            require(result.ready(), "Cannot open native publication defaults");
            if (!waitForRange)
                reading.quit();
        });
        reading.exec();
    };
    const auto closeDefaults = [&] {
        session.reset();
        ReaderSession::drain([&] { drained.quit(); });
        drained.exec();
    };
    openDefaults("spanning-chapters.epub");
    require(session->chapterTitle() == "Spanning" && session->chapterPages() == 0
                    && session->chapterPageCount().pages == session->pages(),
            "A multi-spine ToC chapter exposed only its first spine's pages");
    require(session->goToFraction((firstSpineEnd + secondSpineEnd) / 2),
            "Cannot inspect the middle of a multi-spine chapter");
    reading.exec();
    require(session->chapterTitle() == "Spanning" && session->chapterPages() == 0
                    && session->chapterSourceProgress().ready(),
            "Cross-spine chapter progress lost source scope or adopted a local page count");
    require(session->goTo(session->chapters().last().position),
            "Cannot inspect the final body chapter");
    reading.exec();
    require(session->chapterPages() == session->pages()
                    && session->chapterPage() == session->page() + 1
                    && session->chapterPagesEstimated(),
            "A complete single-spine chapter lost its available estimated pages");
    closeDefaults();
    openDefaults("default-ranges.epub");
    require(session->hasMainTextBoundary() && session->mainTextMarks().isEmpty()
                    && session->mainProgress() == 0 && session->mainPages() == 0
                    && !session->webKitMainMarksChanged(),
            "Publication defaults became manual marks or invented main-text page counts");
    require(session->goToFraction((defaultFirst + defaultAfter) / 2),
            "Cannot navigate inside the publication's default range");
    reading.exec();
    const auto expectedDefault = [&] {
        return qBound(0.0,
                      (session->progressFraction() - defaultFirst) / (defaultAfter - defaultFirst),
                      1.0);
    };
    require(std::abs(session->mainProgress() - expectedDefault()) < 1e-9,
            "Default range used NAV order or retained a front-matter index as its end");
    const auto defaultImage = session->image().copy();
    const auto defaultLayout = session->layoutRevision();
    const auto defaultProgress = session->mainProgress();
    const auto defaultTicks = session->chapterTicks();
    const auto defaultChapterProgress = session->chapterSourceProgress().value();
    require(mark(1, true) && session->mainTextMarks().contains("start") && mark(1, true, true)
                    && session->mainTextMarks().isEmpty()
                    && std::abs(session->mainProgress() - defaultProgress) < 1e-9,
            "Restoring the default start used the whole-volume start");
    require(mark(0, false) && mark(0, false, true)
                    && std::abs(session->mainProgress() - defaultProgress) < 1e-9,
            "Restoring the default end used the whole-volume end");
    require(!mark(3, true), "An unmarked start after the default end was accepted");
    require(mark(4, false)
                    && std::abs(session->mainProgress()
                                - (session->progressFraction() - defaultFirst) / (1 - defaultFirst))
                            < 1e-9,
            "An explicit end-of-book mark was confused with the publication's default end");
    require(mark(3, true) && session->mainTextMarks().contains("end") && !mark(4, true),
            "Moving a manual start did not revalidate the restored default end");
    require(mark(3, true, true) && mark(4, false, true) && session->mainTextMarks().isEmpty()
                    && session->image() == defaultImage
                    && session->layoutRevision() == defaultLayout,
            "Manual/default boundary changes rendered or moved the reading page");
    session->editAppearance(
            appearance::Patch(qt::object({ { "hide_nonlinear_fragments", true } })));
    reading.exec();
    require(session->state().value("hide_nonlinear_fragments").toBool()
                    && std::abs(session->mainProgress() - defaultProgress) < 1e-9
                    && session->chapterTicks() == defaultTicks
                    && session->chapterSourceProgress().ready()
                    && std::abs(session->chapterSourceProgress().value() - defaultChapterProgress)
                            < 1e-9,
            "Filtering a non-linear section changed the cached default source range");
    closeDefaults();
    openDefaults("guide-ranges.epub");
    require(session->goToFraction((defaultFirst + defaultAfter) / 2),
            "Cannot inspect the EPUB 2 guide range");
    reading.exec();
    require(std::abs(session->mainProgress() - expectedDefault()) < 1e-9
                    && session->mainTextMarks().isEmpty(),
            "EPUB 2 guide defaults did not reach the native source range");
    closeDefaults();
    openDefaults("missing-start-ranges.epub");
    require(session->goToFraction(defaultAfter / 2), "Cannot inspect an unavailable default start");
    reading.exec();
    require(std::abs(session->mainProgress() - session->progressFraction() / defaultAfter) < 1e-9,
            "Confirmed-invalid start hints blocked the usable default end");
    closeDefaults();
    openDefaults("deferred-ranges.epub", {}, false);
    require(session->hasMainTextBoundary() && !session->mainSourceProgress().ready()
                    && session->mainTextMarks().isEmpty() && actions(0).isEmpty(),
            "An unloaded default fragment was guessed or stored as a manual choice");
    auto deferredState = session->state();
    deferredState["fingerprint"] = QString::fromLatin1(session->sourceHash());
    QJsonObject manual;
    const auto links = session->chapters();
    for (const auto &side : { qMakePair(QString("start"), 0), qMakePair(QString("end"), 2) }) {
        const auto &link = links[side.second];
        manual[side.first] = qt::object({ { "index", side.second },
                                          { "title", link.title },
                                          { "position", link.position } });
    }
    deferredState["main_text_marks"] = manual;
    require(session->goToChapter(3), "Cannot visit the deferred default fragment");
    reading.exec();
    require(session->mainSourceProgress().ready() && session->mainTextMarks().isEmpty(),
            "Visiting a default fragment did not resolve the publication range");
    closeDefaults();
    openDefaults("deferred-ranges.epub", deferredState);
    require(session->mainTextMarks() == manual && session->mainSourceProgress().ready(),
            "An unloaded default prevented two valid manual sides from reopening");
    closeDefaults();
    qInfo("Native publisher source markers, labels and source main-text ranges passed");
    QTimer::singleShot(0, &app, &QCoreApplication::quit);
    return app.exec();
}
