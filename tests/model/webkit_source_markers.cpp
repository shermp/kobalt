#include "check.h"
#include "engine/webkit/book_client.h"
#include "engine/engine_worker.h"
#include "publication/local_resources.h"
#include "publication/source_lease.h"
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
    files["nav.xhtml"] =
            "<html xmlns='http://www.w3.org/1999/xhtml' xmlns:epub='http://www.idpf.org/2007/ops'>"
            "<body><nav epub:type='toc'><ol><li><a href='one.xhtml#p0'>Part one</a>"
            "<ol><li><a href='one.xhtml#p90'>Inner</a></li></ol></li>"
            "<li><a href='one.xhtml#p120'>Later</a></li>"
            "<li><a href='two.xhtml'>Other</a></li></ol></nav>"
            "<nav epub:type='page-list'><ol><li><a href='one.xhtml#p0'>iv</a></li>"
            "<li><a href='one.xhtml#p90'>12</a></li></ol></nav></body></html>";
    require(test::writeBook(fixture.path(), "markers.epub", files), "Could not write source EPUB");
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
                source.indexSpine();
                require(source.printedSpineItems == QVector<int>({ 0, 1 }),
                        "Publication marker documents were not indexed in spine order");
                qt::invoke(&app, [&] { admitted.quit(); }, Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
    admitted.exec();
    auto *client = new webkit::BookClient(QString::fromLocal8Bit(argv[1]), std::move(source),
                                          QSize(640, 800));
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
    const auto boundary = [&](const Location &location) {
        QEventLoop loop;
        Query<double> result;
        bool complete = false;
        client->sourceBoundary(sourcePositionToken(location, fingerprint), false, [&](auto value) {
            result = value;
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return result;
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
    auto first = render(QSize(480, 640), 24);
    const auto original = first.image.copy();
    require(printedPage() == "iv", "Current publisher label did not resolve across marker batches");
    const QStringList fragments = { "",       "p0",     "p90", "tail", QString::fromUtf8("尾"),
                                    "absent", "outside" };
    const auto before = markers(fragments);
    const auto later = markers({ "p120" });
    require(later.size() == 1 && later[0].source.valid(), "Later chapter marker is unavailable");
    const double mainEnd = firstSpineEnd * later[0].source.fraction();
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
    require(!boundary(badAnchor).ready(), "An absent native element invented a source boundary");
    badAnchor = textAnchor;
    badAnchor.offset = 2000000;
    require(!boundary(badAnchor).ready(),
            "An absent native text offset invented a source boundary");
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
    auto uncached = textAnchor;
    uncached.offset += 2;
    require(historicalLabel(textAnchor) == "12" && historicalLabel(uncached).isEmpty(),
            "Foreign print labels lost a cached source or borrowed the displayed DOM");
    otherPage.image = {};
    other.href = client->resources()->spine().last();
    otherPage = render(QSize(480, 640), 24, other);
    require(printedPage() == "13",
            "A resolved missing marker prevented continuation through the spine");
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
        if (!session->busy() && session->currentPrintedPage() == "iv")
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
    qInfo("Native publisher source markers: bounded DOM resolution and reflow stability passed");
    QTimer::singleShot(0, &app, &QCoreApplication::quit);
    return app.exec();
}
