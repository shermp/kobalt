#include "reader_inputs.h"
#include "platforms/kobo/common/engine_positions.h"
#include "book_fixtures.h"
#include "reading/reading_book.h"
#include "storage/activity_records.h"
#include "storage/profile_database.h"
#include <QSqlQuery>
#include "reading/bookmark_session.h"
#include "reading/highlight_session.h"
#include "publication/source_position.h"
#include "reading/reader_session.h"
#include "reading/rendering_mode.h"
#include "sync/kosync.h"
#include "app/messages/opening_message.h"
#include "publication/native_resources.h"
#include "publication/local_resources.h"
#include "plain_archive.h"
#include "publication/resource_server.h"
#include "support/diagnostics.h"
#include "support/main_thread.h"
#include "support/qt_compat.h"
#include "publication/zip_resource.h"
#include "support/strings.h"
#include "engine/engine_worker.h"
#include "engine/blaze/adapter/engine_document.h"
#include "engine/blaze/adapter/column_view.h"
#include <lvdocview.h>
#include "check.h"
#include <QGuiApplication>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QEventLoop>
#include <QFileInfo>
#include <QDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QFile>
#include <QUrl>
#include <functional>
#ifdef KOBALT_WITH_WEBKIT
#  include <signal.h>
#endif

using namespace kobalt;

// Access the engine only on its worker during the adoption checks.
static Engine *openedEngine = nullptr;
static std::function<void()> adoptingDocument;

namespace kobalt {
struct ReaderLocationProbe
{
    static quint64 revision(const ReaderSession &reader) { return reader.revision; }

    static void offer(ReaderSession &reader, quint64 job) { reader.showFullDocument(job); }

    static bool pending(const ReaderSession &reader) { return reader.fullDocumentPending_; }

    static void checkChapterProgress()
    {
        ReaderSession reader(test::readerFonts(), test::readerPlaceholder());
        auto &state = reader.frame.state;
        state["rough_page"] = 29;
        state["rough_pages"] = 50;
        state["book_fraction"] = 29.0 / 50;
        require(reader.progressPercent() == 58 && reader.mainPercent() == 58
                        && reader.statsPercent(true) == 58 && reader.statsPercent(false) == 58,
                "Chapter progress at page 29 of 50 must be 58 percent in every view");
        state["main_text_first"] = 11;
        state["main_text_last"] = 30;
        require(reader.statsPercent(false) == 95 && reader.statsPercent(true) == 58,
                "Main text and volume percentages must use their own page ranges");
        state.remove("main_text_first");
        state.remove("main_text_last");
        state["rough_pages"] = 0;
        state["book_fraction"] = 0.375;
        require(reader.progressPercent() == 37 && reader.statsPercent(true) == 37,
                "A chapter without a page estimate must use the available fraction");
    }

    static void refusePreparedDocument(Engine &engine)
    {
        auto &model = dynamic_cast<EngineDocument &>(engine);
        require(model.fullDocumentReady(), "The session must have a prepared document");
        auto *body = model.full_->engine_->getDocument()->nodeFromXPath(U"/body");
        require(body, "The prepared document must have a body");
        while (body->getChildCount())
            body->removeLastChild();
    }
};
} // namespace kobalt

// A single size edit opens at its final passage and pixels. A later edit or
// a reversal while the open is pending must still win.
static void coldFontPreview(ReaderSession &source, ReaderSession &reference, QSize viewport)
{
    const int original = source.fontSize();
    const int target = original < maximumFontPixels() ? original + 1 : original - 1;
    const auto sourceImage = source.image();
    const auto sourcePosition = source.state().value("position");
    const auto edit = [](ReaderSession &reader, int pixels) {
        reader.editAppearance(appearance::Patch({ { "font_pixels", pixels } }));
    };
    QEventLoop ready;
    reference.updated = [&] {
        if (!reference.busy())
            ready.quit();
    };
    edit(reference, target);
    ready.exec();
    require(reference.error().isEmpty(), "The reference preview must apply the size edit");
    const auto expectedImage = reference.image();
    const auto expectedPosition = reference.state().value("position");
    const auto expectedPage = reference.page();
    edit(reference, original);
    ready.exec();
    reference.updated = {};
    for (bool revert : { false, true }) {
        ReaderSession preview(test::readerFonts(), test::readerPlaceholder());
        preview.updated = [&] {
            if (!preview.busy())
                ready.quit();
        };
        preview.openPreview(
                source, viewport,
                [&](QString error) {
                    require(error.isEmpty(), qPrintable(error));
                    if (!preview.busy())
                        ready.quit();
                },
                [&](ReaderSession &draft) { edit(draft, target); });
        if (revert)
            edit(preview, original);
        ready.exec();
        require(preview.error().isEmpty()
                        && preview.image() == (revert ? reference.image() : expectedImage)
                        && preview.state().value("position") == expectedPosition
                        && preview.page() == (revert ? reference.page() : expectedPage)
                        && preview.state().value("font_pixels").toInt()
                                == (revert ? original : target),
                "The cold font preview lost the latest size, passage, or page pixels");
        require(revert || preview.layoutStarts() == 0,
                "Opening at the requested size queued a second layout");
    }
    for (bool invalid : { false, true }) {
        ReaderSession preview(test::readerFonts(), test::readerPlaceholder());
        const int spacing = source.spacing() == maximumLineSpacing ? source.spacing() - 1
                                                                   : source.spacing() + 1;
        preview.updated = [&] {
            if (!preview.busy())
                ready.quit();
        };
        preview.openPreview(
                source, viewport,
                [&](QString error) {
                    require(error.isEmpty(), qPrintable(error));
                    if (!preview.busy())
                        ready.quit();
                },
                [&](ReaderSession &draft) {
                    edit(draft, invalid ? maximumFontPixels() + 1 : target);
                    if (!invalid)
                        draft.editAppearance(appearance::Patch({ { "line_spacing", spacing } }));
                });
        ready.exec();
        require(preview.layoutStarts() == 1, "A combined or invalid edit must use normal reflow");
        if (invalid)
            require(!preview.error().isEmpty()
                            && preview.state().value("font_pixels").toInt() == original,
                    "Opening a preview must not clamp an invalid font-size edit");
        else
            require(preview.error().isEmpty() && preview.fontSize() == target
                            && preview.spacing() == spacing,
                    "A combined opening edit must retain its other typography settings");
    }
    const auto originalFace = source.fontFace();
    const QString targetFace = originalFace == "Noto Serif" ? "IBM Plex Sans" : "Noto Serif";
    require(source.fontFaces().contains(targetFace), "A registered preview font is required");
    const auto faceEdit = [&](const QString &face) {
        return appearance::Patch({ { "font_face", face } });
    };
    reference.updated = [&] {
        if (!reference.busy())
            ready.quit();
    };
    reference.editAppearance(faceEdit(targetFace));
    ready.exec();
    const auto faceImage = reference.image();
    const auto facePosition = reference.state().value("position");
    reference.editAppearance(faceEdit(originalFace));
    ready.exec();
    reference.updated = {};
    for (bool alsoResize : { false, true }) {
        ReaderSession preview(test::readerFonts(), test::readerPlaceholder());
        preview.updated = [&] {
            if (!preview.busy())
                ready.quit();
        };
        preview.openPreview(
                source, viewport,
                [&](QString error) {
                    require(error.isEmpty(), qPrintable(error));
                    if (!preview.busy())
                        ready.quit();
                },
                [&](ReaderSession &draft) {
                    draft.editAppearance(faceEdit(targetFace));
                    if (alsoResize)
                        edit(draft, target);
                });
        ready.exec();
        require(preview.error().isEmpty() && preview.fontFace() == targetFace
                        && preview.fontSize() == (alsoResize ? target : original),
                "The cold preview lost the selected font or size");
        if (alsoResize)
            require(preview.layoutStarts() == 1, "A family and size change must use normal reflow");
        else
            require(preview.layoutStarts() == 0 && preview.image() == faceImage
                            && preview.state().value("position") == facePosition,
                    "Opening with the selected family must preserve pixels and passage");
    }
    for (const auto &face : QStringList{ QString(), QStringLiteral("Unavailable test family") }) {
        ReaderSession preview(test::readerFonts(), test::readerPlaceholder());
        preview.updated = [&] {
            if (!preview.busy())
                ready.quit();
        };
        preview.openPreview(
                source, viewport,
                [&](QString error) {
                    require(error.isEmpty(), qPrintable(error));
                    if (!preview.busy())
                        ready.quit();
                },
                [&](ReaderSession &draft) { draft.editAppearance(faceEdit(face)); });
        ready.exec();
        if (face.isEmpty())
            require(preview.error().isEmpty() && preview.fontFace().isEmpty()
                            && preview.layoutStarts() == (originalFace.isEmpty() ? 0 : 1),
                    "Publisher fonts must use the ordinary preview");
        else
            require(!preview.error().isEmpty() && preview.layoutStarts() == 1
                            && preview.state().value("font_face").toString() == originalFace,
                    "Opening a preview must not substitute an unavailable family");
    }
    require(source.image() == sourceImage && source.state().value("position") == sourcePosition
                    && source.fontSize() == original,
            "The isolated size preview changed its source");
}

// Compare the chapter frames with a separate session that always lays out the whole book.
static void hybridFontEdits(const QString &path, quint16 port)
{
    QEventLoop frame;
    ReaderSession whole(test::readerFonts(), test::readerPlaceholder());
    ReaderSession hybrid(test::readerFonts(), test::readerPlaceholder());
    ReaderSession *waiting = nullptr;
    const auto rendered = [&](ReaderSession &reader) {
        waiting = &reader;
        if (reader.busy())
            frame.exec();
        waiting = nullptr;
        require(reader.error().isEmpty(), "The requested frame must finish");
    };
    const auto open = [&](ReaderSession &reader, bool chapters) {
        renderingMode::setOverride(chapters ? 2 : 0);
        auto lease = std::make_shared<SourceLease>();
        PositionCodec codec{ [](const Engine &, const QString &anchor, QString *) {
                                return anchor;
                            },
                             [](const Engine &engine, QString *) { return engine.position(); },
                             [](const QString &anchor) { return anchor; } };
        if (chapters)
            codec.encode = [](const Engine &engine, QString *) {
                openedEngine = const_cast<Engine *>(&engine);
                return engine.position();
            };
        reader.open({ path,
                      path,
                      QSize(758, 900),
                      qt::object({ { "column_spacing_percent", 150 } }),
                      {},
                      lease,
                      nativeResourceFactory(path, port, lease),
                      codec },
                    [&](OpeningResult result) {
                        require(result.ready(), qPrintable(openingMessage(result)));
                        frame.quit();
                    });
        frame.exec();
        require(reader.state().contains("book_fraction") == chapters,
                "Reference and Hybrid sessions must open in their selected modes");
        reader.updated = [&reader, &frame, &waiting] {
            if (waiting == &reader && !reader.busy())
                frame.quit();
        };
    };
    open(whole, false);
    open(hybrid, true);
    const auto turn = [&](ReaderSession &reader) {
        require(reader.turn(1), "The fixture must have a next page");
        rendered(reader);
    };
    const auto page = [](ReaderSession &reader) {
        QEventLoop summary;
        QPair<QString, QString> result;
        reader.pageSummary(reader.page(), [&](QString start, QString text) {
            result = { start, text };
            summary.quit();
        });
        summary.exec();
        require(!result.first.isEmpty() && !result.second.isEmpty(),
                "The page must have a source anchor and visible text");
        return result;
    };
    const auto compare = [&] {
        require(page(hybrid) == page(whole) && hybrid.image() == whole.image(),
                "Hybrid must display the same source passage and pixels as the whole book");
    };
    for (auto *reader : { &whole, &hybrid }) {
        require(reader->goToChapter(1), "Cannot start the reflows in a later chapter");
        rendered(*reader);
        turn(*reader);
    }
    compare();
    const int base = hybrid.fontSize();
    for (const int pixels : { base + 2, base + 4, base + 2 }) {
        QEventLoop parked;
        qt::invoke(
                engineWorker(),
                [&] {
                    int checks = 0;
                    require(openedEngine && !openedEngine->fullDocumentReady()
                                    && openedEngine->prepareFullDocument([&] {
                                           return ++checks <= 5;
                                       }) == Engine::FullDocument::Stopped
                                    && openedEngine->fullDocumentStarted(),
                            "Each edit must interrupt a parked whole-book build for the displayed size");
                    qt::invoke(qApp, [&] { parked.quit(); }, Qt::QueuedConnection);
                },
                Qt::QueuedConnection);
        parked.exec();
        const auto anchor = hybrid.state().value("position");
        const appearance::Patch change(qt::object({ { "font_pixels", pixels } }));
        hybrid.editAppearance(change);
        require(hybrid.busy() && !hybrid.turn(1),
                "A turn during a font edit must wait for the new frame");
        rendered(hybrid);
        whole.requestAppearance(whole.requestedAppearance().edited(change), {}, 0);
        rendered(whole);
        require(hybrid.state().contains("book_fraction") && hybrid.fontSize() == pixels
                        && whole.fontSize() == pixels && hybrid.error().isEmpty()
                        && hybrid.state().value("position") == anchor,
                "A font edit must preserve the source position in chapter mode");
        compare();
        turn(whole);
        turn(hybrid);
        compare();
    }
    const int quiet = renderingMode::buildQuietMilliseconds();
    renderingMode::setBuildQuietMilliseconds(0);
    for (int i = 0; i < 2; ++i) {
        turn(whole);
        turn(hybrid);
        compare();
    }
    QEventLoop ready;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &ready, [&] {
        if (ReaderLocationProbe::pending(hybrid))
            ready.quit();
    });
    poll.start(10);
    if (!ReaderLocationProbe::pending(hybrid))
        ready.exec();
    require(hybrid.state().contains("book_fraction"), "The chapter must stay visible until a turn");
    turn(whole);
    QStringList positions;
    for (const auto &chapter : whole.chapters())
        positions.append(chapter.position);
    const auto labels = [&](ReaderSession &reader) {
        QEventLoop lookup;
        QVector<int> result;
        reader.bookmarkPages(positions, [&](QVector<int> pages) {
            result = std::move(pages);
            lookup.quit();
        });
        lookup.exec();
        return result;
    };
    const auto exact = labels(whole), estimated = labels(hybrid);
    require(exact.size() == positions.size() && estimated.size() == exact.size(),
            "Cannot compare saved-word page numbers before the handoff");
    // A ready whole book gives chapter mode its exact pages, so the labels
    // already agree. A lookup during the handoff must still get the exact one.
    int word = 0;
    while (word < positions.size() && exact[word] < 0)
        ++word;
    require(word < positions.size(), "The fixture needs a saved position with a page");
    require(estimated == exact, "Chapter mode did not take the pages of the ready whole book");
    // The worker receives this lookup before the adopting turn. Its reply
    // cannot reach the UI until the turn has been requested.
    bool wordLookupFinished = false;
    QEventLoop lookup;
    hybrid.bookmarkPages({ positions[word] }, [&](QVector<int> pages) {
        require(pages == QVector<int>{ exact[word] },
                "My Words received a missing or stale page label during the handoff");
        wordLookupFinished = true;
        lookup.quit();
    });
    turn(hybrid);
    require(!hybrid.state().contains("book_fraction") && hybrid.page() == whole.page()
                    && hybrid.pages() == whole.pages(),
            "The final turn must adopt the whole book at the current font size");
    compare();
    if (!wordLookupFinished)
        lookup.exec();
    renderingMode::setBuildQuietMilliseconds(quiet);
    renderingMode::setOverride(-1);
}

// Trevelyan's cover is one column. The whole book pairs it with the title,
// the chapter shows it alone.
static void mixedSpreadHandoff(const QDir &fixtures)
{
    const QString path =
            QStringLiteral(KOBALT_TEST_FIXTURES) + "/trevelyans-type-tester.kepub.epub";
    const QSize landscape(1072, 758), portrait(758, 1072);
    const QJsonObject settings{ { "two_columns_landscape", true }, { "font_pixels", 28 } };
    QEventLoop frame;
    openedEngine = nullptr;
    const auto open = [&](ReaderSession &reader, bool hybrid, const QString &book) {
        renderingMode::setOverride(hybrid ? 2 : 0);
        auto lease = std::make_shared<SourceLease>();
        PositionCodec positions{ [](const Engine &, const QString &anchor, QString *) {
                                    return anchor;
                                },
                                 [](const Engine &engine, QString *) { return engine.position(); },
                                 [](const QString &anchor) { return anchor; } };
        if (hybrid)
            positions.encode = [](const Engine &engine, QString *) {
                openedEngine = const_cast<Engine *>(&engine);
                return engine.position();
            };
        OpenRequest request{
            book, book, landscape, {}, {}, lease, localResourceFactory(book, lease), positions
        };
        request.appearanceDefaults = settings;
        reader.open(std::move(request), [&](OpeningResult result) {
            require(result.ready(), qPrintable(openingMessage(result)));
            frame.quit();
        });
        frame.exec();
        reader.updated = [&reader, &frame] {
            if (!reader.busy())
                frame.quit();
        };
    };
    const auto prepare = [&](ReaderSession &hybrid) {
        qt::invoke(
                engineWorker(),
                [&] {
                    require(openedEngine
                                    && openedEngine->prepareFullDocument({})
                                            == Engine::FullDocument::Ready,
                            "Cannot prepare the complete two-column book");
                    qt::invoke(qApp, [&] { frame.quit(); }, Qt::QueuedConnection);
                },
                Qt::QueuedConnection);
        frame.exec();
        ReaderLocationProbe::offer(hybrid, ReaderLocationProbe::revision(hybrid));
    };
    ReaderSession whole(test::readerFonts(), test::readerPlaceholder());
    open(whole, false, path);
    const auto coverAndTitle = whole.image();
    const QString coverPosition = whole.state().value("position").toString();
    for (int direction : { 1, -1 }) {
        ReaderSession hybrid(test::readerFonts(), test::readerPlaceholder());
        open(hybrid, true, path);
        if (direction < 0) {
            require(hybrid.turn(1), "Cannot open the title before a reverse handoff");
            frame.exec();
        }
        prepare(hybrid);
        const QSize bounds(536, 379);
        QImage thumbnail;
        bool bookmarked = false;
        hybrid.previewAdjacentPage(direction, bounds, { coverPosition },
                                   [&](QImage image, bool marked) {
                                       thumbnail = std::move(image);
                                       bookmarked = marked;
                                       frame.quit();
                                   });
        frame.exec();
        // The chapter shows the cover alone, the whole book shows it with the
        // title. Switching on this turn would show the cover or the title a
        // second time, so the turn stays in the chapter. Navigate shows the
        // page of that turn.
        const auto shown = hybrid.image();
        const auto layout = hybrid.layoutRevision();
        require(hybrid.turn(direction), "Cannot turn across the prepared two-column handoff");
        frame.exec();
        require(hybrid.state().contains("book_fraction") && hybrid.image() != shown
                        && hybrid.turnDirection() == direction,
                "A turn with shifted column pairs must stay in the chapter");
        // The chapter layout stays, so bookmark and page lookups stay valid.
        require(hybrid.layoutRevision() == layout,
                "A refused switch to the whole book discarded the chapter's lookups");
        require(bookmarked == (direction < 0), "Navigate showed the wrong bookmark at the handoff");
        require(thumbnail
                        == hybrid.image().scaled(bounds, Qt::KeepAspectRatio,
                                                 Qt::SmoothTransformation),
                "Navigate showed another page than the turn at the handoff");
        if (direction < 0) {
            const auto cover = hybrid.image();
            ReaderLocationProbe::offer(hybrid, ReaderLocationProbe::revision(hybrid));
            require(hybrid.go(hybrid.page()), "Cannot select the chapter's cover by page number");
            frame.exec();
            require(hybrid.state().contains("book_fraction") && hybrid.image() == cover
                            && hybrid.layoutRevision() == layout,
                    "A numbered jump to a one-column cover must keep the title off screen");
        }
        // A passage jump can adopt the cover and title together. A lookup that
        // ran before it answers for the chapter still shown. A lookup queued
        // behind it can carry chapter page numbers into the whole book, so it
        // is dropped and its caller asks again.
        BookmarkLocations before, during;
        int answered = 0;
        QEventLoop lookups;
        QTimer::singleShot(10000, &lookups, &QEventLoop::quit);
        const auto answer = [&](BookmarkLocations *into) {
            return [&, into](BookmarkLocations locations) {
                *into = std::move(locations);
                if (++answered == 2)
                    lookups.quit();
            };
        };
        hybrid.bookmarkLocations({ coverPosition }, answer(&before));
        ReaderLocationProbe::offer(hybrid, ReaderLocationProbe::revision(hybrid));
        require(hybrid.goTo(coverPosition), "Cannot jump to the cover");
        hybrid.bookmarkLocations({ coverPosition }, answer(&during));
        frame.exec();
        if (answered < 2)
            lookups.exec();
        require(answered == 2, "A bookmark lookup across the adopting jump did not answer");
        require(before.pages.size() == 1,
                "A lookup that ran before the adopting jump lost its chapter answer");
        require(during.pages.isEmpty(), "A lookup queued behind the adopting jump was not dropped");
        require(!hybrid.state().contains("book_fraction") && hybrid.image() == coverAndTitle
                        && hybrid.chapterTitle() == whole.chapterTitle(),
                "A jump must adopt the whole book with the cover and title together");
        require(hybrid.layoutRevision() != layout,
                "Adopting the whole book kept lookups of the chapter layout");
        require(hybrid.turn(1) && whole.turn(1), "Cannot turn beyond the mixed cover spread");
        while (hybrid.busy() || whole.busy())
            frame.exec();
        require(hybrid.image() == whole.image(), "The turn after the handoff lost its next spread");
        // The rendering mode is global: each session resizes in its own.
        hybrid.resize(portrait);
        renderingMode::setOverride(0);
        whole.resize(portrait);
        renderingMode::setOverride(2);
        while (hybrid.busy() || whole.busy())
            frame.exec();
        require(hybrid.image() == whole.image(),
                "Rotating after adoption lost the visible passage");
        require(hybrid.state().contains("book_fraction"),
                "Rotating after adoption must go back to the chapter, not lay out the whole book");
        if (direction > 0) {
            renderingMode::setOverride(0);
            whole.resize(landscape);
            frame.exec();
            require(whole.go(0), "Cannot restore the reference cover");
            frame.exec();
        }
    }
    for (const auto &jump : { qMakePair(3, 2), qMakePair(4, 2), qMakePair(4, 3) }) {
        const int before = jump.first, page = jump.second;
        const auto book = fixtures.filePath(QString("column-pairs-%1.epub").arg(before));
        ReaderSession hybrid(test::readerFonts(), test::readerPlaceholder());
        open(hybrid, true, book);
        require(hybrid.goTo("/body/DocFragment[2]/body/p[1]/text().0"),
                "Cannot open the second chapter of the column-pairs book");
        frame.exec();
        require(hybrid.go(page), "Cannot select the requested spread of the chapter");
        frame.exec();
        const QImage requested = hybrid.image();
        const auto position = hybrid.state().value("position");
        if (page == 3) {
            ReaderSession reference(test::readerFonts(), test::readerPlaceholder());
            open(reference, false, book);
            require(reference.goTo(position.toString()),
                    "Cannot locate the spread in the whole book");
            frame.exec();
            const QRect first(0, 0, landscape.width() / 2, landscape.height());
            require(reference.image().copy(first) == requested.copy(first)
                            && reference.image() != requested,
                    "The whole-book stylesheet must change only the second column of this spread");
            renderingMode::setOverride(2);
        }
        require(hybrid.go(0), "Cannot return to the start of the chapter");
        frame.exec();
        prepare(hybrid);
        require(hybrid.go(page), "Cannot jump to the requested spread during handoff");
        frame.exec();
        require(hybrid.image() == requested, "A numbered jump changed the requested column pair");
        require(hybrid.state().value("position") == position,
                "A numbered jump changed the saved passage");
        require(hybrid.state().contains("book_fraction") == (before % 2 != 0 || page == 3),
                "A numbered jump must adopt the whole book when its column pairs match");
    }
    renderingMode::setOverride(-1);
}

static void chapterNavigation(const QString &path)
{
    const auto previous = qgetenv("KOBALT_CHAPTER_PAGES");
    qputenv("KOBALT_CHAPTER_PAGES", "1");
    renderingMode::setOverride(1);
    QEventLoop loop;
    ReaderSession hybrid(test::readerFonts(), test::readerPlaceholder());
    auto lease = std::make_shared<SourceLease>();
    hybrid.open({ path, path, QSize(758, 900), {}, {}, lease, localResourceFactory(path, lease) },
                [&](OpeningResult result) {
                    require(result.ready(), qPrintable(openingMessage(result)));
                    loop.quit();
                });
    loop.exec();
    hybrid.updated = [&] {
        if (!hybrid.busy())
            loop.quit();
    };
    const auto openingPage = hybrid.image();
    const auto openingAnchor = hybrid.state().value("position");
    require(hybrid.turn(1), "Cannot leave the opening page");
    loop.exec();
    const auto before = hybrid.image();
    const auto anchor = hybrid.state().value("position");
    const auto chapter = hybrid.chapterTitle();
    const QString missing = QStringLiteral("/body/DocFragment[3]/body/MissingParagraph/text().0");
    QString error;
    require(hybrid.goToSyncedPosition(missing,
                                      [&](QString result) {
                                          error = result;
                                          loop.quit();
                                      }),
            "Cannot submit a saved passage in another chapter");
    loop.exec();
    require(!error.isEmpty() && hybrid.state().value("position") == anchor
                    && hybrid.image() == before && hybrid.chapterTitle() == chapter,
            "An unavailable synced passage in another chapter must leave the reading page in place");
    require(hybrid.goToChapter(2), "Cannot jump into the chapter from the refused import");
    loop.exec();
    require(hybrid.error().isEmpty() && hybrid.chapterTitle() != chapter,
            "A refused import must leave a valid jump to the same chapter usable");
    auto finishedState = hybrid.state();
    finishedState["fingerprint"] = QString::fromLatin1(hybrid.sourceHash());
    finishedState["finished_position"] = finishedState.value("position");
    auto retained = hybrid.retained();
    require(bool(retained), "Cannot retain the finished chapter");
    ReaderSession cold(test::readerFonts(), test::readerPlaceholder());
    for (auto *reader : { &cold, retained.get() }) {
        auto access = std::make_shared<SourceLease>();
        reader->open({ path,
                       path,
                       QSize(758, 900),
                       finishedState,
                       {},
                       access,
                       localResourceFactory(path, access) },
                     [&](OpeningResult result) {
                         require(result.ready(), qPrintable(openingMessage(result)));
                         loop.quit();
                     });
        loop.exec();
        require(reader->savedStateMatched() && reader->state().contains("book_fraction"),
                "The finished state must match this chapter-mode book");
        require(reader->state().value("position") == openingAnchor
                        && reader->image() == openingPage,
                "Reopening a finished book must show the first page of the book");
    }
    auto *resumed = retained.get();
    resumed->updated = [&] {
        if (!resumed->busy())
            loop.quit();
    };
    require(resumed->goToChapter(2), "Cannot leave the opening chapter before native fallback");
    loop.exec();
    auto appearance = resumed->state();
    appearance.remove("position");
    appearance["fingerprint"] = QString::fromLatin1(resumed->sourceHash());
    auto fallback = resumed->retained();
    auto access = std::make_shared<SourceLease>();
    OpenRequest request{
        path, path, QSize(758, 900), appearance, {}, access, localResourceFactory(path, access)
    };
    request.positions = { [](const Engine &, const QString &position, QString *) {
                             return position;
                         },
                          [](const Engine &model, QString *) { return model.position(); },
                          [](const QString &) { return QString(); } };
    request.platformLocation = QStringLiteral("/unknown-chapter");
    require(bool(fallback), "Cannot retain the book before native fallback");
    bool reused = false;
    fallback->open(
            std::move(request),
            [&](OpeningResult result) {
                require(result.ready(), qPrintable(openingMessage(result)));
                loop.quit();
            },
            {}, {}, [&] { reused = true; });
    loop.exec();
    require(reused, "The fallback check must reuse the later chapter");
    require(fallback->state().value("position") == openingAnchor
                    && fallback->image() == openingPage,
            "A missing native chapter must fall back to the first page of the book");
    renderingMode::setOverride(-1);
    if (previous.isNull())
        qunsetenv("KOBALT_CHAPTER_PAGES");
    else
        qputenv("KOBALT_CHAPTER_PAGES", previous);
}

static void positionImportTransitions(const QString &path, const QString &replacement)
{
    ReaderSession reader(test::readerFonts(), test::readerPlaceholder());
    QEventLoop loop;
    const PositionCodec positions{
        [](const Engine &, const QString &anchor, QString *) { return anchor; },
        [](const Engine &engine, QString *) { return engine.position(); },
        [](const QString &anchor) { return anchor; }
    };
    const auto open = [&](const QString &file) {
        auto lease = std::make_shared<SourceLease>();
        reader.open({ file,
                      file,
                      QSize(758, 900),
                      {},
                      {},
                      lease,
                      localResourceFactory(file, lease),
                      positions },
                    [&](OpeningResult result) {
                        require(result.ready(), qPrintable(openingMessage(result)));
                        loop.quit();
                    });
        loop.exec();
    };
    // Queue the competing request in the same GUI turn as the import. Its worker result
    // can arrive only after the GUI has recorded the replacement request.
    for (const bool native : { false, true }) {
        open(path);
        QString target;
        reader.pageSummary(2, [&](QString start, QString text) {
            require(!text.isEmpty(), "The imported page must contain text");
            target = start;
            loop.quit();
        });
        loop.exec();
        require(!target.isEmpty() && target != reader.state().value("position"),
                "The import must move to another passage");
        const auto startImport = [&](std::function<void(QString)> finished) {
            require(native ? reader.goToNative(target, finished)
                           : reader.goToSyncedPosition(target, finished),
                    "The first position import must start");
        };
        bool stalePreview = false;
        const auto pageBeforeImport = reader.page();
        reader.previewPage(pageBeforeImport, QSize(180, 240), [&](QImage) { stalePreview = true; });
        startImport([&](QString error) {
            require(error.isEmpty() && reader.state().value("position") == target,
                    "Import must move the displayed position");
            loop.quit();
        });
        loop.exec();
        require(!stalePreview, "An import must cancel queued page previews just like a page turn");
        require(reader.go(pageBeforeImport), "Cannot return to the page before import");
        reader.updated = [&] {
            if (!reader.busy())
                loop.quit();
        };
        loop.exec();
        reader.updated = {};
        const int pixels = reader.fontSize() + 2;
        const auto originalImage = reader.image().cacheKey();
        int completions = 0;
        startImport([&](QString error) {
            ++completions;
            require(error.isEmpty() && reader.state().value("position") == target
                            && reader.state().value("font_pixels").toInt() == pixels
                            && !reader.busy(),
                    "Import completion must save the imported passage in the final layout");
            require(reader.turn(1), "The import callback must be able to turn the page");
        });
        reader.updated = [&] {
            if (reader.image().cacheKey() != originalImage)
                require(reader.state().value("font_pixels").toInt() == pixels,
                        "An import published a superseded layout");
            if (!reader.busy() && reader.turnDirection() == 1)
                loop.quit();
        };
        reader.editAppearance(appearance::Patch(qt::object({ { "font_pixels", pixels - 1 } })));
        reader.editAppearance(appearance::Patch(qt::object({ { "font_pixels", pixels } })));
        loop.exec();
        require(completions == 1 && reader.state().value("position") != target,
                "Reentrant navigation must finish without repeating import completion");
        reader.updated = {};
        int stale = 0;
        startImport([&](QString) { ++stale; });
        open(replacement);
        require(stale == 0 && reader.syncFilename() == QFileInfo(replacement).fileName(),
                "An old import must not complete on a replacement book");
        startImport([&](QString) { ++stale; });
        const auto before = reader.image().cacheKey();
        reader.revokeSource();
        ReaderSession::drain([&] { loop.quit(); });
        loop.exec();
        require(stale == 0 && !reader.busy() && reader.image().cacheKey() == before,
                "A revoked import must not publish or acknowledge a position");
        require(!reader.goToSyncedPosition(target, {}) && !reader.goToNative(target, {}),
                "A revoked reader must refuse new position imports");
    }
}

static ResourceFactory trackedResourceFactory(const QString &path,
                                              const std::shared_ptr<SourceLease> &lease,
                                              const std::shared_ptr<int> &owner,
                                              ResourceCache::Statistics statistics = {})
{
    return [path, lease, owner, statistics](const QMap<QString, qint64> &sizes, const QString &,
                                            std::shared_ptr<std::atomic_bool>) {
        return std::make_shared<ResourceCache>(
                sizes.keys(),
                ResourceCache::Access{ [path, owner](const QString &name,
                                                     const ResourceCache::Sink &sink, QString *) {
                                          ZipResource resource;
                                          if (!resource.open(path, name))
                                              return false;
                                          while (resource.valid() && !resource.finished()) {
                                              const auto bytes = resource.next();
                                              if (!sink(bytes.constData(), bytes.size()))
                                                  return false;
                                          }
                                          return resource.valid();
                                      },
                                       [lease] { return lease->revoked(); }, statistics,
                                       [](const QString &name) {
                                           return name.endsWith(".png") ? QSize(128, 64) : QSize();
                                       } });
    };
}

// Close during neighbour work and check that the estimate queued after drain
// cannot retain the book's resources past the drain callback.
static void hybridDrainReleasesResources(const QString &path)
{
    renderingMode::setOverride(2);
    auto reader = std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
    auto lease = std::make_shared<SourceLease>();
    auto owner = std::make_shared<int>(0);
    const std::weak_ptr<int> lifetime = owner;
    std::atomic_bool neighbourStarted{ false };
    QSemaphore drainQueued;
    const auto drainObserved = std::make_shared<QSemaphore>();
    QEventLoop finished;
    bool released = false;
    auto source = trackedResourceFactory(path, lease, owner, [&] {
        if (neighbourStarted.exchange(false)) {
            // The worker has prepared the neighbour pages and is collecting
            // their statistics, before it can post the next estimate job.
            qt::invoke(
                    qApp,
                    [&] {
                        reader.reset();
                        ReaderSession::drain([&] {
                            released = lifetime.expired();
                            drainObserved->release();
                            finished.quit();
                        });
                        // Keep the worker from running the later estimate
                        // until the GUI has observed the drain callback.
                        qt::invoke(
                                engineWorker(),
                                [drainObserved] {
                                    mainthread::blocking("test-hybrid-drain-observed");
                                    require(drainObserved->tryAcquire(1, 10000),
                                            "GUI did not observe the drain");
                                },
                                Qt::QueuedConnection);
                        drainQueued.release();
                    },
                    Qt::QueuedConnection);
            mainthread::blocking("test-hybrid-drain-queued");
            require(drainQueued.tryAcquire(1, 10000), "GUI did not queue the drain");
        }
        return QJsonObject{};
    });
    owner.reset();
    reader->open({ path, path, QSize(758, 900), {}, {}, lease, std::move(source) },
                 [&](OpeningResult result) {
                     require(result.ready(), qPrintable(openingMessage(result)));
                     require(reader->state().contains("book_fraction") && !lifetime.expired(),
                             "The Hybrid session must own resources before closing");
                     neighbourStarted.store(true);
                 });
    finished.exec();
    require(released, "An estimate queued after the drain kept Hybrid resources alive");
    ReaderSession::drain([&] { finished.quit(); });
    finished.exec();
    renderingMode::setOverride(-1);
}

int run(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    require(argc == 3, "Expected text and non-linear synthetic EPUBs");
    ReaderLocationProbe::checkChapterProgress();
    const auto path = QFileInfo(QString::fromLocal8Bit(argv[1])).absoluteFilePath();
    const auto publisherPath = QFileInfo(QString::fromLocal8Bit(argv[2])).absoluteFilePath();
    QString servedPath = path;
    // Serve the synthetic archive with the same framing as the resource
    // adapter, so the GUI facade and engine worker both run in this check.
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "Could not start fixture server");
    QObject::connect(&server, &QTcpServer::newConnection, &app, [&] {
        while (server.hasPendingConnections()) {
            auto *socket = server.nextPendingConnection();
            auto request = std::make_shared<QByteArray>();
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(
                    socket, &QTcpSocket::readyRead, socket, [socket, request, &servedPath] {
                        *request += socket->readAll();
                        if (!request->contains("\r\n\r\n"))
                            return;
                        QString name;
                        for (const auto &line : request->split('\n'))
                            if (line.startsWith("filename: "))
                                name = QUrl::fromPercentEncoding(line.mid(10).trimmed());
                        ZipResource resource;
                        require(resource.open(servedPath, name), "Fixture resource was not found");
                        QByteArray bytes;
                        while (resource.valid() && !resource.finished())
                            bytes += resource.next();
                        require(resource.valid(), "Fixture resource was damaged");
                        socket->write("HTTP/1.1 206 Partial Content\r\nContent-Length: "
                                      + QByteArray::number(bytes.size())
                                      + "\r\nConnection: close\r\n\r\n" + bytes);
                        socket->disconnectFromHost();
                    });
        }
    });
    kobalt::qt::later(0, &app, [&] {
        readingPpi.store(212);
        auto session =
                std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
        auto lease = std::make_shared<SourceLease>();
        PositionCodec firstPositions{
            [](const Engine &model, const QString &, QString *) { return model.position(); },
            [](const Engine &model, QString *) { return "first:" + model.position(); },
            [](const QString &location) { return location; }
        };
        auto secondPositions = firstPositions;
        secondPositions.encode = [](const Engine &model, QString *) {
            return "second:" + model.position();
        };

        QEventLoop opened;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &opened,
                         [] { require(false, "Session check timed out"); });
        timeout.start(60000);
        hybridDrainReleasesResources(path);
        QTemporaryDir malformed;
        require(malformed.isValid(), "Cannot create opening fixtures");
        const auto reject = [&](OpenRequest request, OpeningFailureKind kind, const char *reason,
                                bool remembered = false) {
            bool finished = false;
            session->open(std::move(request), [&](OpeningResult result) {
                require(!result.ready() && result.failure(), "Failed opening reported ready");
                const auto mismatch =
                        QString("Opening failure: expected kind %1, reason %2; got kind %3, reason %4")
                                .arg(int(kind))
                                .arg(QString::fromLatin1(reason))
                                .arg(int(result.failure()->kind))
                                .arg(QString::fromLatin1(result.failure()->reason));
                require(result.failure()->kind == kind && result.failure()->reason == reason,
                        qPrintable(mismatch));
                require(result.rememberRejection() == remembered,
                        "Opening failure changed fallback caching");
                require(!openingMessage(result).isEmpty(), "Opening failure lost its presentation");
                finished = true;
                opened.quit();
            });
            opened.exec();
            require(finished && session->image().isNull() && !session->retained(),
                    "Failed opening retained a readable session");
        };
        int factoryCalls = 0;
        ResourceFactory unavailable = [&](const QMap<QString, qint64> &, const QString &,
                                          std::shared_ptr<std::atomic_bool>) {
            ++factoryCalls;
            return std::shared_ptr<ResourceCache>{};
        };
        const auto request = [&](const QString &file, std::shared_ptr<SourceLease> access,
                                 ResourceFactory factory) {
            return OpenRequest{
                file, file, QSize(758, 900), {}, {}, std::move(access), std::move(factory)
            };
        };
        for (bool keyMode : { false, true }) {
            strings::showKeys(keyMode);
            auto missingRenderer = request(path, std::make_shared<SourceLease>(), unavailable);
            missingRenderer.backend = renderingEngine::Backend::WebKit;
            reject(std::move(missingRenderer), OpeningFailureKind::HostUnavailable,
                   "error.webkit_unavailable");
            require(factoryCalls == 0,
                    "A missing renderer read publication resources or rejected the book");
            auto cancelled = std::make_shared<SourceLease>();
            cancelled->cancel();
            cancelled->revoke();
            reject(request(path, cancelled, unavailable), OpeningFailureKind::Cancelled,
                   "error.opening_interrupted");
            auto revoked = std::make_shared<SourceLease>();
            revoked->revoke();
            revoked->cancel();
            reject(request(path, revoked, unavailable), OpeningFailureKind::Revoked,
                   "error.opening_interrupted");
            reject(request(path, std::make_shared<SourceLease>(), {}),
                   OpeningFailureKind::HostUnavailable, "error.opening_interrupted");
            reject(request(malformed.path() + QStringLiteral("/missing.epub"),
                           std::make_shared<SourceLease>(), unavailable),
                   OpeningFailureKind::Io, "error.cannot_read_the_publication");
            require(factoryCalls == 0, "Invalid source invoked a resource factory");
        }
        strings::showKeys(false);
        QFile fixtureFile(path);
        require(fixtureFile.open(QIODevice::ReadOnly), "Cannot read synthetic archive");
        const auto archiveBytes = fixtureFile.readAll();
        const int directory = archiveBytes.indexOf(QByteArray("PK\1\2", 4));
        require(directory >= 0, "Synthetic archive has no directory");
        const auto damaged = [&](QByteArray bytes, OpeningFailureKind kind, const char *reason) {
            const auto file = malformed.path() + QStringLiteral("/damaged.epub");
            {
                QFile output(file);
                require(output.open(QIODevice::WriteOnly) && output.write(bytes) == bytes.size(),
                        "Cannot write synthetic opening fixture");
            }
            reject(request(file, std::make_shared<SourceLease>(), unavailable), kind, reason);
            require(factoryCalls == 0, "Rejected archive invoked a resource factory");
        };
        auto encrypted = archiveBytes;
        encrypted[directory + 8] = char(uchar(encrypted[directory + 8]) | 1);
        damaged(encrypted, OpeningFailureKind::Protected, "error.unsupported_publication_member");
        auto invalid = archiveBytes;
        invalid[directory] = 'X';
        damaged(invalid, OpeningFailureKind::InvalidContent, "error.invalid_publication_directory");
        damaged(QByteArray(21, 'x'), OpeningFailureKind::Unsupported,
                "error.unsupported_publication_size");
        reject(request(path, std::make_shared<SourceLease>(), unavailable),
               OpeningFailureKind::HostUnavailable, "error.cannot_read_the_publication");
        require(factoryCalls == 1, "Unavailable resource factory was not called once");
        for (bool rejected : { false, true }) {
            auto access = std::make_shared<SourceLease>();
            ResourceFactory broken = [access,
                                      rejected](const QMap<QString, qint64> &sizes, const QString &,
                                                std::shared_ptr<std::atomic_bool> contentRejected) {
                return std::make_shared<ResourceCache>(
                        sizes.keys(),
                        ResourceCache::Access{
                                [contentRejected, rejected](const QString &,
                                                            const ResourceCache::Sink &,
                                                            QString *error) {
                                    contentRejected->store(rejected);
                                    *error =
                                            strings::get("error.this_publication_is_lcp_protected");
                                    return false;
                                },
                                [access] { return access->revoked(); },
                                {},
                                {} });
            };
            // Even protection wording cannot establish protection. Only the
            // validation flag distinguishes a content rejection from failed I/O.
            reject(request(path, access, broken),
                   rejected ? OpeningFailureKind::InvalidContent : OpeningFailureKind::Io,
                   "opening.resource-read", rejected);
        }
        OpeningResult ready;
        ready.rememberContentRejection();
        require(ready.ready() && !ready.failure() && !ready.rememberRejection(),
                "Ready result acquired a failure disposition");
        for (auto kind : { OpeningFailureKind::Cancelled, OpeningFailureKind::Protected,
                           OpeningFailureKind::Unsupported, OpeningFailureKind::InvalidContent,
                           OpeningFailureKind::Io, OpeningFailureKind::Revoked,
                           OpeningFailureKind::HostUnavailable }) {
            QByteArray reason("owned-opening-reason");
            const auto original =
                    OpeningResult::failed(kind, reason.constData(), "original detail");
            reason.fill('x');
            auto copy = original;
            copy.rememberContentRejection();
            require(!original.ready() && original.failure()->kind == kind
                            && !original.rememberRejection()
                            && original.failure()->reason == "owned-opening-reason"
                            && original.failure()->detail == "original detail",
                    "Mutating an opening result copy changed the original failure");
            require(copy.rememberRejection()
                            && copy.failure()->kind
                                    == (kind == OpeningFailureKind::Io
                                                ? OpeningFailureKind::InvalidContent
                                                : kind),
                    "Remembering a copied rejection changed its failure category");
            ready = copy;
            require(!ready.ready() && ready.rememberRejection()
                            && ready.failure()->kind == copy.failure()->kind,
                    "Failure assignment lost the opening result");
            copy = OpeningResult{};
            copy.rememberContentRejection();
            require(copy.ready() && !copy.failure() && !copy.rememberRejection()
                            && ready.rememberRejection(),
                    "Ready assignment retained a failure or changed another result");
        }
        {
            QTemporaryDir diagnostics;
            require(diagnostics.isValid(), "Cannot create warning diagnostics directory");
            initializeDiagnostics(diagnostics.path());
            const auto warningPath =
                    QFileInfo(path).dir().filePath("formatting-unsupported-writing.epub");
            servedPath = warningPath;
            auto warning =
                    std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
            const auto openWarning = [&](ReaderSession &reader) {
                auto access = std::make_shared<SourceLease>();
                bool finished = false;
                auto opening =
                        request(warningPath, access,
                                nativeResourceFactory(warningPath, server.serverPort(), access));
                opening.dictionariesPath = diagnostics.path() + "/dictionaries";
                require(QDir().mkpath(opening.dictionariesPath), "Create dictionary folder");
                const auto metadata = opening.dictionariesPath + "/invalid.ifo";
                const auto marker = metadata + ".kobalt-ready";
                for (const auto &file : { metadata, marker }) {
                    QFile fixture(file);
                    require(fixture.open(QIODevice::WriteOnly) && fixture.write("invalid") == 7,
                            "Write invalid dictionary fixture");
                }
                if (!reader.sourceHash().isEmpty()) {
                    opening.saved = reader.state();
                    opening.saved["fingerprint"] = QString::fromLatin1(reader.sourceHash());
                }
                reader.open(std::move(opening), [&](OpeningResult outcome) {
                    require(outcome.ready(), qPrintable(openingMessage(outcome)));
                    require(!outcome.rememberRejection(),
                            "Readable imperfect book was remembered as rejected");
                    finished = true;
                    opened.quit();
                });
                opened.exec();
                require(finished && reader.formattingWarning() && !reader.image().isNull(),
                        "Readable imperfect book lost its warning or frame");
                require(QFile::exists(metadata) && !QFile::exists(marker),
                        "Opening did not reject the stale dictionary on the worker");
            };
            openWarning(*warning);
            auto retainedWarning = warning->retained();
            require(bool(retainedWarning) && retainedWarning->formattingWarning(),
                    "Retention lost the formatting warning");
            warning->cancelSource();
            ReaderSession::drain([&] { opened.quit(); });
            opened.exec();
            warning.reset();
            openWarning(*retainedWarning);
            flushDiagnostics();
            QFile log(diagnostics.path() + "/events.jsonl");
            require(log.open(QIODevice::ReadOnly), "Cannot read formatting diagnostics");
            int warnings = 0;
            for (const auto &line : log.readAll().split('\n')) {
                const auto entry = QJsonDocument::fromJson(line).object();
                if (entry.value("event").toString() != QStringLiteral("page-formatting-warning")) {
                    continue;
                }
                require(entry.value("page").toInt(-1) >= 0
                                && !entry.value("position").toString().isEmpty(),
                        "Page warning log lost its displayed position");
                ++warnings;
            }
            require(warnings >= 2,
                    "Expected current-page diagnostics on initial and retained opening");
            retainedWarning->cancelSource();
            ReaderSession::drain([&] { opened.quit(); });
            opened.exec();
            servedPath = path;
        }
        mixedSpreadHandoff(QFileInfo(path).dir());
        chapterNavigation(path);
        positionImportTransitions(path, publisherPath);
        hybridFontEdits(path, server.serverPort());
        ReaderSession::drain([&] { opened.quit(); });
        opened.exec();
        // A stale ready notification must not turn into a synchronous whole
        // book load when its first frame is superseded by another request.
        for (const int scenario : { 0, 1, 2, 3, 4, 5, 6, 7 }) {
            const bool prepared = scenario != 0;
            const bool refuse = scenario == 2;
            auto fast =
                    std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
            auto probePositions = firstPositions;
            probePositions.encode = [](const Engine &engine, QString *) {
                openedEngine = const_cast<Engine *>(&engine);
                if (engine.bookFraction() < 0 && adoptingDocument) {
                    const auto notify = std::exchange(adoptingDocument, {});
                    notify();
                }
                return "first:" + engine.position();
            };
            auto access = std::make_shared<SourceLease>();
            const int quiet = renderingMode::buildQuietMilliseconds();
            renderingMode::setBuildQuietMilliseconds(0);
            renderingMode::setOverride(prepared ? 2 : 1);
            fast->open({ path,
                         path,
                         QSize(758, 900),
                         {},
                         {},
                         access,
                         nativeResourceFactory(path, server.serverPort(), access),
                         probePositions },
                       [&](OpeningResult result) {
                           require(result.ready(), qPrintable(openingMessage(result)));
                           opened.quit();
                       });
            opened.exec();
            require(fast->state().contains("book_fraction"),
                    "The stale-ready fixture must open as a chapter");
            QEventLoop rendered;
            fast->updated = [&] {
                if (!fast->busy())
                    rendered.quit();
            };
            if (prepared) {
                // A completed appearance edit must not leave chapter mode as
                // pending intent when a later full-document frame is superseded.
                fast->requestAppearance(
                        fast->requestedAppearance().edited(appearance::Patch(
                                QJsonObject{ { "font_pixels",
                                               fast->state().value("font_pixels").toInt() + 2 } })),
                        {}, ReaderSession::hybridChapterMode);
                rendered.exec();
                if (scenario == 4 || scenario == 5 || scenario == 7) {
                    require(fast->goToChapter(1), "Cannot open a later chapter for the page jump");
                    rendered.exec();
                }
                const auto nextChapter = fast->chapterTitle();
                const auto nextChapterImage = fast->image();
                // Leave the last page of chapter one visible when the count finishes.
                const QVector<int> directions =
                        scenario == 5 ? QVector<int>{ -1, 1, -1 } : QVector<int>{ 1, 1, 1, 1 };
                for (int direction : directions) {
                    require(fast->turn(direction), "Cannot read on before the full build");
                    rendered.exec();
                }
                QEventLoop ready;
                QTimer poll;
                QObject::connect(&poll, &QTimer::timeout, &ready, [&] {
                    if (ReaderLocationProbe::pending(*fast))
                        ready.quit();
                });
                poll.start(10);
                if (!ReaderLocationProbe::pending(*fast))
                    ready.exec();
                poll.stop();
                if (refuse) {
                    QEventLoop damaged;
                    kobalt::qt::invoke(
                            engineWorker(),
                            [&] {
                                require(openedEngine, "The session must expose its position codec");
                                ReaderLocationProbe::refusePreparedDocument(*openedEngine);
                                kobalt::qt::invoke(
                                        qApp, [&] { damaged.quit(); }, Qt::QueuedConnection);
                            },
                            Qt::QueuedConnection);
                    damaged.exec();
                    for (int turn = 0; turn < 3; ++turn) {
                        const auto before = fast->state().value("position");
                        require(fast->turn(1), "Cannot turn after refusing the prepared document");
                        rendered.exec();
                        require(fast->error().isEmpty() && fast->state().contains("book_fraction")
                                        && fast->state().value("position") != before
                                        && fast->turnDirection() == 1,
                                "Refusing the whole book must preserve the requested page turn");
                    }
                } else if (scenario == 6) {
                    const auto anchor = fast->state().value("position");
                    const QSize landscape(900, 758);
                    fast->resize(landscape);
                    rendered.exec();
                    require(fast->error().isEmpty() && fast->image().size() == landscape
                                    && fast->state().value("position") == anchor
                                    && fast->state().contains("book_fraction"),
                            "Rotating with a prepared count must keep the chapter at the new viewport");
                } else if (scenario == 5) {
                    const auto previousChapter = fast->chapterTitle();
                    const auto previousImage = fast->image();
                    require(previousChapter != nextChapter && previousImage != nextChapterImage,
                            "The handoff must start on the preceding chapter's last page");
                    QStringList titles;
                    QVector<QImage> images;
                    QVector<int> turns;
                    fast->updated = [&] {
                        if (fast->busy())
                            return;
                        require(!fast->state().contains("book_fraction") && fast->error().isEmpty(),
                                "Both buffered frames must use the adopted whole book");
                        titles.append(fast->chapterTitle());
                        images.append(fast->image());
                        turns.append(fast->turnDirection());
                        if (titles.size() == 2)
                            rendered.quit();
                    };
                    require(fast->turn(1) && fast->turn(-1),
                            "Cannot buffer a reverse turn while the whole book is being adopted");
                    rendered.exec();
                    require((titles == QStringList{ nextChapter, previousChapter }
                             && images == QVector<QImage>{ nextChapterImage, previousImage }
                             && turns == QVector<int>{ 1, -1 }),
                            "A buffered reversal must cross the chapter boundary and return to the same page");
                    fast->updated = {};
                } else if (scenario == 7) {
                    const int localPage = fast->page() - 1;
                    const auto expected = fast->state().value("position");
                    require(fast->go(fast->page()) && !fast->go(localPage),
                            "A second chapter-local number must wait for the adopting frame");
                    rendered.exec();
                    require(!fast->state().contains("book_fraction")
                                    && fast->state().value("position") == expected,
                            "Refusing a second jump must preserve the requested passage");
                    const int wholePage = fast->page() - 1;
                    require(wholePage >= 0 && fast->go(wholePage),
                            "Cannot jump using the newly displayed book pagination");
                    rendered.exec();
                    require(fast->page() == wholePage,
                            "The retried page jump must reach its target");
                } else if (scenario == 4) {
                    const int target = fast->page() - 1;
                    QImage expectedImage;
                    QString expected;
                    fast->pageSummary(target, [&](QString start, QString) {
                        expected = start;
                        opened.quit();
                    });
                    opened.exec();
                    fast->previewPage(target, fast->image().size(), [&](QImage image) {
                        expectedImage = image;
                        opened.quit();
                    });
                    opened.exec();
                    require(!expected.isEmpty() && !expectedImage.isNull() && fast->go(target),
                            "Cannot request the previous chapter-local page");
                    rendered.exec();
                    QString actual;
                    fast->pageSummary(fast->page(), [&](QString start, QString) {
                        actual = start;
                        opened.quit();
                    });
                    opened.exec();
                    require(!fast->state().contains("book_fraction") && actual == expected
                                    && fast->image() == expectedImage,
                            "A page jump during adoption must resolve the chapter-local page");
                } else if (scenario == 3) {
                    const int pixels = fast->state().value("font_pixels").toInt() + 2;
                    const auto preparedRevision = ReaderLocationProbe::revision(*fast);
                    adoptingDocument = [&] {
                        kobalt::qt::invoke(
                                qApp,
                                [&] {
                                    require(fast->busy() && fast->state().contains("book_fraction"),
                                            "The appearance edit must race the unpublished whole-book frame");
                                    const auto fontEdit = [&](int size) {
                                        fast->editAppearance(appearance::Patch(
                                                QJsonObject{ { "font_pixels", size } }));
                                    };
                                    fontEdit(pixels - 1);
                                    fontEdit(pixels);
                                    // Deliver the earlier count after both edits but before
                                    // the worker finishes publishing its previous frame.
                                    ReaderLocationProbe::offer(*fast, preparedRevision);
                                },
                                Qt::BlockingQueuedConnection);
                    };
                    require(fast->go(0), "Cannot start adoption before the appearance edit");
                    rendered.exec();
                    require(!adoptingDocument && fast->error().isEmpty()
                                    && fast->state().value("font_pixels").toInt() == pixels
                                    && fast->state().contains("book_fraction"),
                            "An appearance edit during adoption must reflow a chapter, not the whole book");
                } else {
                    QTemporaryDir logs;
                    initializeDiagnostics(logs.path());
                    pauseDiagnostics(false);
                    auto armed = std::make_shared<std::atomic_bool>(true);
                    auto opens = std::make_shared<std::atomic_int>(0);
                    setDiagnosticObserver([&, armed, opens](const QJsonObject &event) {
                        if (event.value("event") == "operation-start"
                            && event.value("operation") == "engine-open")
                            ++*opens;
                        if (event.value("event") == "render-end"
                            && event.value("book_fraction").toDouble() < 0
                            && armed->exchange(false))
                            kobalt::qt::invoke(
                                    qApp,
                                    [&] {
                                        require(fast->goTo(fast->chapters().first().position),
                                                "Cannot supersede the adopted full frame");
                                    },
                                    Qt::QueuedConnection);
                    });
                    require(fast->go(0), "Cannot adopt the prepared full document");
                    rendered.exec();
                    setDiagnosticObserver({});
                    require(!armed->load() && !fast->state().contains("book_fraction")
                                    && opens->load() == 0,
                            "A superseded full frame reopened a chapter after an appearance edit");
                }
            } else {
                ReaderLocationProbe::offer(*fast, ReaderLocationProbe::revision(*fast));
                require(fast->go(0) && fast->goTo(fast->chapters().first().position),
                        "Cannot supersede the stale-ready frame");
                rendered.exec();
                require(fast->state().contains("book_fraction"),
                        "A superseded stale-ready frame loaded the whole book");
            }
            fast.reset();
            renderingMode::setOverride(-1);
            renderingMode::setBuildQuietMilliseconds(quiet);
            QEventLoop drained;
            ReaderSession::drain([&] { drained.quit(); });
            drained.exec();
        }
        lease = std::make_shared<SourceLease>();
        session->open({ path,
                        path,
                        QSize(758, 900),
                        {},
                        {},
                        lease,
                        nativeResourceFactory(path, server.serverPort(), lease),
                        firstPositions },
                      [&](OpeningResult result) {
                          require(result.ready(), qPrintable(openingMessage(result)));
                          opened.quit();
                      });
        require(!session->canTurn() && !session->turn(1), "An opening accepted a page turn");
        opened.exec();
        require(!session->image().isNull() && session->pages() > 0,
                "Session did not open a readable frame");
        require(session->syncFilenameDigest() == kosync::filenameDigest(path),
                "Opened session exposes the original filename digest");
        require(session->syncDigest().size() == 32,
                "Opened session exposes KOReader's document digest");
        {
            const auto anchor = session->state().value("position").toString();
            const auto originalFrame = session->image().cacheKey();
            session->describeSyncedPosition(anchor, [&](SyncedPositionDescription value) {
                require(value.comparison.status == PositionComparison::Status::Compared
                                && value.comparison.direction == 0,
                        "Sync preview compares the current position exactly without navigating");
                require(value.chapter == session->chapterTitle(),
                        "Sync preview resolves the same chapter as the reading header");
                opened.quit();
            });
            opened.exec();
            session->describeSyncedPosition(
                    "/not/a/real/position", [&](SyncedPositionDescription value) {
                        require(value.comparison.status == PositionComparison::Status::Failed
                                        && value.chapter.isEmpty(),
                                "An invalid remote position has no guessed chapter or direction");
                        opened.quit();
                    });
            opened.exec();
            QString later;
            session->pageSummary(session->pages() - 1, [&](QString value, QString) {
                later = value;
                opened.quit();
            });
            opened.exec();
            session->describeSyncedPosition(later, [&](SyncedPositionDescription value) {
                require(value.comparison.status == PositionComparison::Status::Compared
                                && value.comparison.direction > 0,
                        "A later source position is identified as forward");
                opened.quit();
            });
            opened.exec();
            require(session->state().value("position").toString() == anchor
                            && session->image().cacheKey() == originalFrame,
                    "Sync previews preserve the local anchor and rendered image");
            require(session->goToSyncedPosition(later,
                                                [&](QString error) {
                                                    require(error.isEmpty(), "Open later position");
                                                    opened.quit();
                                                }),
                    "Start later position import");
            opened.exec();
            session->describeSyncedPosition(anchor, [&](SyncedPositionDescription value) {
                require(value.comparison.status == PositionComparison::Status::Compared
                                && value.comparison.direction < 0,
                        "An earlier source position is identified as backward");
                opened.quit();
            });
            opened.exec();
            require(session->goToSyncedPosition(anchor,
                                                [&](QString error) {
                                                    require(error.isEmpty(),
                                                            "Restore local anchor");
                                                    opened.quit();
                                                }),
                    "Restore after direction checks");
            opened.exec();
            bool completed = false;
            require(session->goToSyncedPosition(
                            "/not/a/real/position",
                            [&](QString error) {
                                require(!error.isEmpty()
                                                && session->state().value("position").toString()
                                                        == anchor
                                                && session->error().isEmpty(),
                                        "Invalid sync position preserves the readable frame");
                                completed = true;
                                opened.quit();
                            }),
                    "Sync import starts on the engine worker");
            opened.exec();
            require(completed, "Invalid sync position completes");
            require(session->goToSyncedPosition(anchor,
                                                [&](QString error) {
                                                    require(error.isEmpty(),
                                                            "Valid sync position imports");
                                                    opened.quit();
                                                }),
                    "Valid sync import starts");
            opened.exec();
        }
        {
            const auto displayed = session->displayedAppearance();
            for (const auto *key : appearance::keys)
                require(displayed.settings.fields().contains(key),
                        "An opened frame must expose a complete appearance snapshot");
            const auto imageKey = session->image().cacheKey();
            const int pixels = displayed.settings.fields().value("font_pixels").toInt() + 1;
            const int spacing = displayed.settings.fields().value("line_spacing").toInt() + 10;
            session->updated = [&] {
                if (!session->busy())
                    opened.quit();
            };
            session->editAppearance(appearance::Patch(qt::object({ { "font_pixels", pixels } })));
            session->editAppearance(appearance::Patch(qt::object({ { "line_spacing", spacing } })));
            require(session->requestedAppearance().fields().value("font_pixels").toInt() == pixels
                            && session->requestedAppearance().fields().value("line_spacing").toInt()
                                    == spacing,
                    "A queued partial edit lost an earlier pending request");
            QJsonObject persisted;
            session->persistentAppearance().restoreIn(persisted);
            require(session->displayedAppearance().renderId == displayed.renderId
                            && session->displayedAppearance().settings == displayed.settings
                            && session->image().cacheKey() == imageKey
                            && appearance::same(persisted, displayed.settings.fields()),
                    "An unfinished request changed displayed or checkpoint appearance");
            opened.exec();
            require(session->displayedAppearance().renderId != displayed.renderId
                            && session->displayedAppearance().settings
                                    == session->requestedAppearance()
                            && session->fontSize() == pixels && session->spacing() == spacing,
                    "A completed frame did not publish its requested appearance");
            session->requestAppearance(displayed.settings);
            opened.exec();
            require(session->displayedAppearance().settings == displayed.settings,
                    "Replacing the complete appearance did not restore the captured snapshot");
            session->updated = {};
        }
        ReaderMarkupRequest previewMarkup;
        {
            const auto rawImage = session->image();
            const auto emptyGeneration = session->markupGeneration();
            require(session->setMarkup({}) == emptyGeneration,
                    "Unchanged empty markup changed generation");
            bool completed = false, accepted = false;
            session->captureMarkup([&](bool ready) {
                completed = true;
                accepted = ready;
            });
            require(completed && accepted && session->markup().resolvedRanges == 0,
                    "Empty markup must complete without a worker job");
            require(session->image().cacheKey() == rawImage.cacheKey(),
                    "Markup capture rerendered raw pixels");
            QVector<SearchHit> hits;
            completed = false;
            session->search("reader", [&](SearchBatch batch) {
                hits += batch.hits;
                if (batch.done) {
                    completed = true;
                    opened.quit();
                }
            });
            if (!completed) {
                opened.exec();
            }
            require(hits.size() > 1, "Markup fixture needs source ranges on several pages");
            ReaderMarkupRequest request;
            request.saved.append({ hits.first().start, hits.last().end, "blue" });
            request.draftStart = hits.first().start;
            request.draftEnd = hits.last().end;
            previewMarkup = request;
            const auto generation = session->setMarkup(request);
            require(generation > emptyGeneration && session->setMarkup(request) == generation,
                    "Markup snapshot must change generation only when its content changes");
            auto invalid = request;
            invalid.draftStart = QString(4097, 'x');
            require(session->setMarkup(invalid) == generation,
                    "Oversized source anchor changed markup");
            invalid = request;
            invalid.saved.first().end.clear();
            require(session->setMarkup(invalid) == generation,
                    "A changed range with a missing endpoint replaced the saved markup");
            invalid = request;
            invalid.saved.resize(2001);
            require(session->setMarkup(invalid) == generation,
                    "Oversized saved range set changed markup");
            auto capture = [&] {
                completed = false;
                accepted = false;
                session->captureMarkup([&](bool ready) {
                    completed = true;
                    accepted = ready;
                    opened.quit();
                });
                if (!completed) {
                    opened.exec();
                }
                return accepted;
            };
            require(capture(), "Could not capture current-page markup");
            require(session->markup().request == request
                            && session->markup().generation == generation
                            && session->markup().imageKey == rawImage.cacheKey()
                            && session->markup().resolvedRanges == 2,
                    "Markup did not belong to the exact image/request or resolved ranges twice");
            require(!session->markup().saved.first().rectangles.isEmpty()
                            && !session->markup().draft.rectangles.isEmpty(),
                    "Current visible saved and draft markup must both be captured");
            const auto savedRanges = session->markup().request.saved;
            request.draftEnd = hits.first().end;
            require(session->setMarkup(request) != generation && capture()
                            && session->markup().request.draftEnd == request.draftEnd
                            && session->markup().request.saved.constData()
                                    == savedRanges.constData(),
                    "Moving a draft replaced the unchanged saved ranges");
            int callbacks = 0;
            bool staleAccepted = true, latestAccepted = false;
            session->captureMarkup([&](bool ready) {
                staleAccepted = ready;
                if (++callbacks == 2)
                    opened.quit();
            });
            request.draftEnd = previewMarkup.draftEnd;
            request.saved.first().color = "pink";
            session->setMarkup(request);
            session->captureMarkup([&](bool ready) {
                latestAccepted = ready;
                if (++callbacks == 2)
                    opened.quit();
            });
            if (callbacks != 2) {
                opened.exec();
            }
            require(!staleAccepted && latestAccepted && session->markup().request == request,
                    "An obsolete markup capture replaced the latest request or lost its completion");
            session->updated = [&] {
                if (!session->busy())
                    opened.quit();
            };
            require(session->turn(1), "Could not turn an atomically marked page");
            opened.exec();
            require(session->markup().request == request
                            && session->markup().imageKey == session->image().cacheKey()
                            && session->markup().generation == session->markupGeneration()
                            && session->markup().resolvedRanges == 2,
                    "Page-turn frame published without matching complete markup");
            require(session->go(0), "Could not restore first page after markup turn");
            opened.exec();
            ReaderMarkupRequest elsewhere;
            elsewhere.saved.append({ hits.last().start, hits.last().end, "gray" });
            session->setMarkup(elsewhere);
            require(capture() && session->markup().resolvedRanges == 0,
                    "An unmarked destination resolved off-page geometry");
            require(session->markup().saved.isEmpty(),
                    "Off-page source range fabricated visible geometry");
            auto appearance = session->state();
            session->setMarkup(request);
            auto changed = appearance;
            changed["font_pixels"] = appearance.value("font_pixels").toInt() + 4;
            session->editAppearance(kobalt::appearance::Patch(changed));
            opened.exec();
            require(session->markup().request == request
                            && session->markup().imageKey == session->image().cacheKey(),
                    "Reflow published geometry from an earlier image");
            session->setMarkup({});
            session->editAppearance(kobalt::appearance::Patch(appearance));
            opened.exec();
            require(session->markup().resolvedRanges == 0,
                    "Cleared markup queued visible geometry after reflow");
            session->updated = {};
        }
        {
            const auto image = session->image();
            const int page = session->page(), pages = session->pages();
            bool searchFinished = false;
            bool searchContinued = false, metadataDuringSearch = false;
            int searchHits = 0;
            QEventLoop searched;
            session->updated = [&] {
                if (!searchFinished && session->chapters().size() == 1
                    && session->chapters().first().title == "Search contents") {
                    metadataDuringSearch = true;
                }
            };
            session->search("passage", [&](SearchBatch batch) {
                searchHits += batch.hits.size();
                searchContinued |= !batch.done;
                if (batch.done) {
                    searchFinished = true;
                    searched.quit();
                }
            });
            // Both requests are queued in the same GUI turn. The search must
            // continue after the chapter metadata reaches the facade.
            session->setChapters({ { "Search contents", "chapter", 0, 12 } },
                                 { { "Search graph", "chapter", 1, 12 } });
            searched.exec();
            QEventLoop metadata;
            ReaderSession::drain([&] { metadata.quit(); });
            metadata.exec();
            require(searchFinished && searchHits > 0, "Chapter metadata cancelled a valid search");
            require(searchContinued && metadataDuringSearch,
                    "Chapter metadata did not arrive during a multi-batch search");
            require(session->image() == image && session->page() == page
                            && session->pages() == pages,
                    "Chapter metadata replaced the readable frame");
            require(session->chapters().size() == 1
                            && session->chapters().first().title == "Search contents"
                            && session->chapterGraph().size() == 1
                            && session->chapterGraph().first().title == "Search graph",
                    "Chapter metadata did not update both navigation lists");

            QVector<int> publishedPages;
            session->updated = [&] { publishedPages.append(session->page()); };
            session->setChapters({ { "Before navigation", "chapter", 0, 18 } }, {});
            require(session->go(1), "Cannot supersede a queued chapter update with navigation");
            ReaderSession::drain([&] { metadata.quit(); });
            metadata.exec();
            require(!publishedPages.isEmpty(), "Navigation did not publish its frame");
            for (const int published : publishedPages) {
                require(published == 1, "Stale chapter metadata published the previous page");
            }
            require(!session->busy() && session->page() == 1 && session->chapters().size() == 1
                            && session->chapters().first().title == "Before navigation",
                    "Navigation lost the chapters resolved by an earlier worker job");

            publishedPages.clear();
            require(session->go(2), "Cannot start navigation before a chapter update");
            session->setChapters({ { "During navigation", "chapter", 0, 24 } }, {});
            ReaderSession::drain([&] { metadata.quit(); });
            metadata.exec();
            require(!publishedPages.isEmpty(), "Pending navigation did not publish its frame");
            for (const int published : publishedPages) {
                require(published == 2, "Chapter metadata replaced a newer navigation frame");
            }
            require(!session->busy() && !session->image().isNull()
                            && session->chapters().size() == 1
                            && session->chapters().first().title == "During navigation",
                    "Chapter metadata queued during navigation was lost");
            session->updated = {};
        }
        // The comparison status must not depend on how strings are displayed.
        for (const bool keys : { false, true }) {
            strings::showKeys(keys);
            PositionComparison located;
            session->compareNativePosition("any", [&](PositionComparison result) {
                located = result;
                opened.quit();
            });
            opened.exec();
            require(located.status == PositionComparison::Status::Compared && located.direction == 0
                            && located.error.isEmpty(),
                    "A position the codec places was not compared");
            // A layout change accepted in the same GUI turn makes the reply stale.
            PositionComparison stale;
            bool staleFinished = false;
            session->compareNativePosition("any", [&](PositionComparison result) {
                stale = result;
                staleFinished = true;
                opened.quit();
            });
            require(session->style(session->fontSize() + 1, session->spacing()),
                    "Could not change the layout during a comparison");
            opened.exec();
            require(staleFinished && stale.status == PositionComparison::Status::Stale,
                    "A comparison across a layout change was not reported as stale");
            QEventLoop settled;
            session->updated = [&] {
                if (!session->busy())
                    settled.quit();
            };
            if (session->busy())
                settled.exec();
            session->updated = {};
        }
        strings::showKeys(false);
        const int smallest = halfPointPixels(minimumHalfPoints);
        QEventLoop rendered;
        session->updated = [&] {
            if (!session->busy())
                rendered.quit();
        };
        require(session->style(smallest, 120, QString(), 0),
                "A valid 5pt size on a 212ppi display was refused");
        rendered.exec();
        require(session->error().isEmpty() && session->fontSize() == smallest
                        && !session->image().isNull(),
                "The session did not render the selected small font");
        QVector<RenderProgress> renderReports;
        session->renderProgressChanged = [&] { renderReports.append(session->renderProgress()); };
        require(session->style(smallest + 1, 120, QString(), 0), "Cannot start progress relayout");
        const auto firstRender = session->renderProgress();
        require(firstRender.active && firstRender.reason == RenderReason::Appearance
                        && firstRender.elapsedMilliseconds >= 0,
                "Appearance request did not start its progress clock");
        require(session->style(smallest + 2, 120, QString(), 0),
                "Cannot replace progress relayout");
        const auto latestRender = session->renderProgress();
        require(latestRender.active && latestRender.revision > firstRender.revision
                        && latestRender.percent == 0,
                "A newer appearance request reused progress from the old request");
        renderReports.clear();
        rendered.exec();
        bool formatted = false;
        int overall = 0;
        for (const auto &report : renderReports) {
            if (!report.active)
                continue;
            require(report.revision == latestRender.revision && report.percent >= 0
                            && report.percent <= 100,
                    "Stale relayout progress reached the replacement job");
            require(report.overallPercent() >= overall && report.overallPercent() < 100,
                    "Relayout progress moved backwards at a phase boundary");
            overall = report.overallPercent();
            formatted |= report.stage == OpeningStage::Pages;
        }
        require(formatted && !session->renderProgress().active,
                "Completed relayout lost formatting progress or kept its progress active");
        RenderProgress pagination;
        pagination.stage = OpeningStage::Styles;
        pagination.percent = 100;
        require(pagination.overallPercent() == 10, "Styles used the pagination share");
        pagination.stage = OpeningStage::Pages;
        pagination.percent = 50;
        require(pagination.overallPercent() == 54, "Pagination has the wrong share of progress");
        auto bionicSettings = session->state();
        const auto applyBionic = [&](const QString &mode) {
            bionicSettings["bold_reading"] = mode;
            session->editAppearance(kobalt::appearance::Patch(bionicSettings));
        };
        applyBionic("bold");
        require(session->renderProgress().reason == RenderReason::EnableBionic,
                "Bionic enabling lost its relayout reason");
        applyBionic("off");
        require(session->renderProgress().reason == RenderReason::DisableBionic,
                "Disabling bionic before enabling completes reused the enabling reason");
        rendered.exec();
        applyBionic("bold");
        rendered.exec();
        applyBionic("off");
        require(session->renderProgress().reason == RenderReason::DisableBionic,
                "Bionic disabling lost its relayout reason");
        rendered.exec();
        require(session->style(smallest, 120, QString(), 0),
                "Cannot restore text after progress relayout");
        rendered.exec();
        require(!session->style(minimumFontPixels() - 1, 120, QString(), 0)
                        && !session->style(maximumFontPixels() + 1, 120, QString(), 0)
                        && !session->style(smallest, 120, QString(), maximumMarginPixels() + 1),
                "Session accepted settings outside this display's limits");
        require(session->style(smallest, 140, QString(), maximumMarginPixels()),
                "Small text prevented later spacing and margin changes");
        rendered.exec();
        require(session->error().isEmpty() && session->spacing() == 140
                        && session->margin() == maximumMarginPixels(),
                "The session lost the later typography changes");
        // Turns must keep applied appearance, but a viewport or pending
        // settings change must still reach the worker without a menu.
        const auto appearanceBeforeTurn = session->state();
        require(session->go(1), "Could not turn after changing typography");
        require(!session->renderProgress().active,
                "An ordinary page jump started appearance progress");
        rendered.exec();
        require(session->page() == 1 && appearance::same(appearanceBeforeTurn, session->state()),
                "An ordinary turn changed appearance");
        const auto rotationAnchor = session->state().value("position");
        const auto portraitImage = session->image();
        session->resize(QSize(900, 758));
        require(session->renderProgress().active
                        && session->renderProgress().reason == RenderReason::PageLayout,
                "Viewport resize did not start layout progress");
        rendered.exec();
        require(session->error().isEmpty() && session->image().size() == QSize(900, 758),
                "A viewport change without a menu reused the old layout");
        const auto landscapeImage = session->image();
        const bool expectChapter = renderingMode::effective(renderingMode::Mode::Hybrid)
                != renderingMode::Mode::Accurate;
        for (const auto size : { QSize(758, 900), QSize(900, 758) }) {
            renderReports.clear();
            session->resize(size);
            rendered.exec();
            require(session->error().isEmpty() && session->state()["position"] == rotationAnchor,
                    "A cached session rotation lost its source position");
            // On rotation Hybrid returns to the chapter. Rebuilding its slice can
            // report Pages. Accurate reuses the whole book's alternate layout.
            const bool chapter = !session->state()["slice_start"].toString().isEmpty();
            require(chapter == expectChapter,
                    "Rotation used the wrong layout for the selected rendering mode");
            if (chapter) {
                require(session->state()["continues_after"].toBool(),
                        "Rotating the first chapter paginated to the end of the book");
            } else {
                for (const auto &report : renderReports)
                    require(!report.active || report.stage != OpeningStage::Pages,
                            "A cached Accurate rotation paginated the whole book");
            }
            require(session->image()
                            == (size.width() < size.height() ? portraitImage : landscapeImage),
                    "A cached session rotation changed page pixels");
        }
        session->editAppearance(kobalt::appearance::Patch(
                kobalt::qt::object({ { "font_face", "missing-performance-test-font" } })));
        rendered.exec();
        require(!session->error().isEmpty() && !session->renderProgress().active,
                "Rejected appearance bypassed validation or kept its progress active");
        session->renderProgressChanged = {};
        require(session->go(2), "Could not turn after rejected appearance");
        rendered.exec();
        require(session->error().isEmpty() && session->page() == 2
                        && appearance::same(appearanceBeforeTurn, session->state()),
                "Rejected settings leaked into the next turn");
        // Submit the burst before delivering any GUI completions, so the
        // active turn and its one pending slot are exercised deterministically.
        require(session->pages() > 5, "Burst fixture has too few pages");
        require(session->go(2), "Cannot reach burst starting page");
        rendered.exec();
        const auto burstStart = session->state()["position"].toString();
        QVector<int> turnFrames;
        std::function<void()> checkBurstCompletion;
        const auto recordTurn = [&] {
            if (!session->busy()) {
                turnFrames.append(session->page());
                // Check the deliberate idle gap before buffered dispatch is queued.
                if (checkBurstCompletion)
                    checkBurstCompletion();
            }
        };
        session->updated = recordTurn;
        const auto finishBurst = [&](const std::function<bool()> &completed) {
            if (!session->busy() && completed())
                return;
            QEventLoop idle;
            QTimer poll, deadline;
            poll.setInterval(10);
            deadline.setSingleShot(true);
            bool expired = false;
            checkBurstCompletion = [&] {
                if (!session->busy() && completed())
                    idle.quit();
            };
            QObject::connect(&poll, &QTimer::timeout, &idle, [&] { checkBurstCompletion(); });
            QObject::connect(&deadline, &QTimer::timeout, &idle, [&] {
                expired = true;
                idle.quit();
            });
            poll.start();
            deadline.start(10000);
            idle.exec();
            checkBurstCompletion = {};
            require(!expired,
                    "Buffered turn did not reach its expected completion within ten seconds");
        };
        require(!session->turn(0) && !session->turn(2),
                "Session accepted an invalid turn direction");
        require(session->turn(1), "First burst turn was refused");
        for (int i = 0; i < 1000; ++i)
            require(session->turn(1), "A buffered burst turn was refused");
        require(session->page() == 2 && session->busy(),
                "Burst changed the GUI frame before its completion");
        finishBurst([&] { return turnFrames.size() >= 2; });
        require(session->page() == 4 && turnFrames == QVector<int>({ 3, 4 }),
                "A burst skipped the first frame or kept more than one pending turn");
        turnFrames.clear();
        require(session->turn(1) && session->turn(1) && session->turn(-1),
                "Cannot reverse a pending turn");
        finishBurst([&] { return turnFrames.size() >= 2; });
        require(session->page() == 4 && turnFrames == QVector<int>({ 5, 4 }),
                "The latest pending direction did not replace the earlier direction");
        turnFrames.clear();
        bool cancelledFromFrame = false;
        session->updated = [&] {
            if (!session->busy()) {
                turnFrames.append(session->page());
                if (!cancelledFromFrame) {
                    cancelledFromFrame = true;
                    session->cancelPendingTurn();
                }
            }
        };
        require(session->turn(1) && session->turn(1), "Cannot queue callback cancellation turn");
        finishBurst([&] { return cancelledFromFrame && turnFrames.size() >= 1; });
        require(cancelledFromFrame && session->page() == 5 && turnFrames == QVector<int>({ 5 }),
                "A frame callback could not cancel the pending turn before dispatch");
        session->updated = [&] {
            if (!session->busy())
                rendered.quit();
        };
        require(session->go(1), "Cannot reach first-page boundary");
        rendered.exec();
        int boundary = 0, boundaryCalls = 0;
        session->turnBoundary = [&](int direction) {
            boundary = direction;
            ++boundaryCalls;
        };
        session->updated = {};
        require(session->turn(-1) && session->turn(-1), "Cannot buffer a first-page turn");
        finishBurst([&] { return boundaryCalls > 0; });
        require(session->page() == 0 && boundary == -1 && boundaryCalls == 1 && !session->turn(-1),
                "A buffered backward boundary moved past the first page or reported twice");
        session->updated = [&] {
            if (!session->busy())
                rendered.quit();
        };
        {
            // Hybrid can adopt the whole book between turns. Use source positions
            // from two separate turns across the same boundary in a whole book.
            ReaderSession reference(test::readerFonts(), test::readerPlaceholder());
            auto access = std::make_shared<SourceLease>();
            auto settings = session->state();
            settings["fingerprint"] = QString::fromLatin1(session->sourceHash());
            settings["koblaze_first_spine_item"] = -1;
            reference.open({ path,
                             path,
                             session->image().size(),
                             settings,
                             {},
                             access,
                             localResourceFactory(path, access) },
                           [&](OpeningResult result) {
                               require(result.ready(), qPrintable(openingMessage(result)));
                               opened.quit();
                           });
            opened.exec();
            QEventLoop frame;
            reference.updated = [&] {
                if (!reference.busy())
                    frame.quit();
            };
            require(!reference.state().contains("book_fraction") && reference.goToChapter(1),
                    "Cannot open the second chapter in the whole-book reference");
            frame.exec();
            const int nextChapterPage = reference.page();
            const auto step = [&](int direction) {
                require(reference.turn(direction), "Cannot turn across the reference boundary");
                frame.exec();
                return reference.state().value("position").toString();
            };
            step(-1);
            const auto before = step(-1);
            const QStringList expected{ step(1), step(1) };
            require(!before.isEmpty() && before != expected.first()
                            && expected.first() != expected.last()
                            && reference.page() == nextChapterPage,
                    "Separate turns did not reach the first page of the second chapter");
            require(session->goTo(before), "Cannot position the buffered-turn fixture");
            rendered.exec();
            require(session->state().value("position") == before,
                    "Buffered and separate turns must start at the same passage");
            QStringList shown;
            boundaryCalls = 0;
            session->updated = [&] {
                if (!session->busy())
                    shown.append(session->state().value("position").toString());
            };
            require(session->turn(1) && session->turn(1), "Cannot buffer a cross-chapter turn");
            finishBurst([&] { return shown.size() >= 2; });
            require(shown == expected && boundaryCalls == 0,
                    "Buffered turns did not display both passages across the chapter boundary");
            session->updated = [&] {
                if (!session->busy())
                    rendered.quit();
            };
            reference.updated = {};
        }
        require(session->goToFraction(1), "Cannot reach the end of the book");
        rendered.exec();
        require(!session->continuesAfter() && session->nextPage() == session->page(),
                "End-of-book fixture has another page");
        require(session->turn(-1), "Cannot reach the book's penultimate page");
        rendered.exec();
        session->updated = {};
        boundary = 0;
        boundaryCalls = 0;
        require(session->turn(1) && session->turn(1), "Cannot buffer a final-page turn");
        finishBurst([&] { return boundaryCalls > 0; });
        require(session->nextPage() == session->page() && boundary == 1 && boundaryCalls == 1,
                "A buffered forward boundary did not report the explicit finish request once");
        session->turnBoundary = {};
        session->updated = [&] {
            if (!session->busy())
                rendered.quit();
        };
        require(session->goTo(burstStart), "Cannot restore page after boundary tests");
        require(!session->canTurn() && !session->turn(1), "A jump accepted a pending page turn");
        rendered.exec();
        require(session->turn(1) && session->turn(1),
                "Cannot queue before settings supersede a turn");
        session->setDarkMode(!session->state().value("dark_mode").toBool());
        require(!session->canTurn() && !session->turn(1),
                "A layout change accepted a pending page turn");
        rendered.exec();
        finishBurst([&] { return session->page() == 3; });
        require(session->page() == 3, "A pending turn survived a settings request");
        session->updated = {};
        auto saved = session->state();
        saved["fingerprint"] = QString::fromLatin1(session->sourceHash());
        int retiredMetadataUpdates = 0;
        session->updated = [&] { ++retiredMetadataUpdates; };
        session->setChapters({ { "Retired contents", "chapter", 0, 30 } }, {});
        auto retained = session->retained();
        require(bool(retained), "Readable session did not retain its layout");
        require(retained->syncFilenameDigest() == session->syncFilenameDigest(),
                "Retaining a session preserves filename identity");
        QEventLoop drained;
        ReaderSession::drain([&] { drained.quit(); });
        drained.exec();
        require(retiredMetadataUpdates == 0 && session->image().isNull(),
                "Queued chapter metadata reached a retired facade");
        session.reset();
        ReaderSession::drain([&] { drained.quit(); });
        drained.exec();
        require(lease->revoked(), "Retiring a session kept its old source active");
        const auto previousPort = server.serverPort();
        server.close();
        require(server.listen(QHostAddress::LocalHost), "Could not create fresh endpoint");
        Q_UNUSED(previousPort);
        lease = std::make_shared<SourceLease>();
        session = std::move(retained);
        OpenRequest renamedRequest{ path,
                                    path,
                                    QSize(758, 900),
                                    saved,
                                    {},
                                    lease,
                                    nativeResourceFactory(path, server.serverPort(), lease),
                                    secondPositions };
        renamedRequest.syncFilename = "Original book.epub";
        session->open(std::move(renamedRequest), [&](OpeningResult result) {
            require(result.ready(), qPrintable(openingMessage(result)));
            opened.quit();
        });
        opened.exec();
        require(session->syncFilenameDigest() == kosync::filenameDigest("Original book.epub"),
                "A materialized archive uses its supplied original filename");
        require(!session->image().isNull() && session->spacing() == 140
                        && session->margin() == maximumMarginPixels(),
                "Retained reopen through fresh access lost the readable layout");
        auto preview =
                std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
        const auto previewGeneration = session->setMarkup(previewMarkup);
        preview->openPreview(*session, QSize(758, 900), [&](QString error) {
            require(error.isEmpty(), qPrintable(error));
            opened.quit();
        });
        opened.exec();
        require(!preview->image().isNull(),
                "Reopened preview could not read through the new lease");
        require(preview->markup().request == previewMarkup
                        && preview->markup().generation == previewGeneration
                        && preview->markup().imageKey == preview->image().cacheKey(),
                "The first appearance preview frame lost the reopened book's markup");
        require(preview->cachedPages() == 1, "A settings preview rendered unused neighbour pages");
        coldFontPreview(*session, *preview, QSize(758, 900));
        preview->updated = [&] {
            if (!preview->busy())
                rendered.quit();
        };
        require(preview->setWeight(preview->weight() == 0 ? 1 : 0),
                "Could not change preview weight");
        rendered.exec();
        QEventLoop previewDrained;
        ReaderSession::drain([&] { previewDrained.quit(); });
        previewDrained.exec();
        require(preview->cachedPages() == 1,
                "Updating a settings preview rendered unused neighbours");
        preview->updated = {};
        preview->nativePosition([&](QString location, QString error) {
            require(error.isEmpty() && location.startsWith("second:"),
                    "Retained/preview facade kept its old host codec");
            opened.quit();
        });
        opened.exec();

        // A preview can outlive its window while the next opening is queued.
        // Its source must stay separate from the newly authorized reader.
        const int previousBookPages = session->bookPages();
        const auto previousImage = session->image();
        require(previousBookPages > 0 && !previousImage.isNull(),
                "Live preview has no readable book");
        auto previewSaved = session->state();
        previewSaved["fingerprint"] = QString::fromLatin1(session->sourceHash());
        const auto previewLease = lease;
        retained = session->retained();
        require(bool(retained), "A live preview prevented retaining its reader");
        session.reset();
        ReaderSession::drain([&] { drained.quit(); });
        drained.exec();
        require(previewLease->revoked(), "Retiring the preview's reader left old access active");
        lease = std::make_shared<SourceLease>();
        session = std::move(retained);
        OpenRequest unnamedRequest{ path,
                                    path,
                                    QSize(758, 900),
                                    previewSaved,
                                    {},
                                    lease,
                                    nativeResourceFactory(path, server.serverPort(), lease),
                                    secondPositions };
        unnamedRequest.syncFilename = QStringLiteral("");
        session->open(std::move(unnamedRequest), [&](OpeningResult result) {
            require(result.ready(), qPrintable(openingMessage(result)));
            opened.quit();
        });
        opened.exec();
        require(session->syncFilenameDigest().isEmpty() && session->syncDigest().size() == 32,
                "A missing source name disables filename matching without affecting binary identity");
        require(session->bookPages() == previousBookPages
                        && session->state()["position"] == previewSaved["position"]
                        && session->image() == previousImage && session->error().isEmpty(),
                "Reopening with a live old preview lost the readable document");
        preview.reset();
        ReaderSession::drain([&] { drained.quit(); });
        drained.exec();
        require(!lease->revoked(), "Closing a preview revoked its parent's source");

        {
            const auto colorPath = QFileInfo(path).absolutePath() + "/later-images.epub";
            auto imageLease = std::make_shared<SourceLease>();
            auto resourceOwner = std::make_shared<int>(0);
            std::weak_ptr<int> resourceLifetime = resourceOwner;
            // Resolve the pages before the image in another session so seeking
            // the image does not warm the cache of the reader under test.
            QStringList beforeImage;
            {
                ReaderSession reference(test::readerFonts(), test::readerPlaceholder());
                auto access = std::make_shared<SourceLease>();
                reference.open({ colorPath,
                                 colorPath,
                                 QSize(758, 900),
                                 {},
                                 {},
                                 access,
                                 trackedResourceFactory(colorPath, access, resourceOwner) },
                               [&](OpeningResult result) {
                                   require(result.ready(), qPrintable(openingMessage(result)));
                                   opened.quit();
                               });
                opened.exec();
                reference.updated = [&] {
                    if (!reference.busy())
                        rendered.quit();
                };
                require(reference.chapters().size() == 3
                                && reference.goTo(reference.chapters()[1].position),
                        "Cannot find the chapter containing the deferred image");
                rendered.exec();
                beforeImage.append(reference.state()["position"].toString());
                for (int step = 1; step <= 3; ++step) {
                    require(reference.turn(-1), "The deferred image has too few preceding pages");
                    rendered.exec();
                    beforeImage.append(reference.state()["position"].toString());
                }
            }
            for (const bool image : { false, true }) {
                ReaderSession idle(test::readerFonts(), test::readerPlaceholder());
                auto access = std::make_shared<SourceLease>();
                idle.open({ colorPath,
                            colorPath,
                            QSize(758, 900),
                            {},
                            {},
                            access,
                            trackedResourceFactory(colorPath, access, resourceOwner) },
                          [&](OpeningResult result) {
                              require(result.ready(), qPrintable(openingMessage(result)));
                              opened.quit();
                          });
                opened.exec();
                idle.updated = [&] {
                    if (!idle.busy())
                        rendered.quit();
                };
                require(idle.goTo(beforeImage[image ? 0 : 3]),
                        "Cannot show the idle work test page");
                rendered.exec();
                const auto key = idle.image().cacheKey();
                const auto stats = idle.resourceStats();
                const int cached = idle.cachedPages();
                require((stats.value("pending_images").toInt() > 0) == image,
                        "The idle work test has unexpected deferred images");
                // Finish the worker job while its GUI delivery is still queued.
                QSemaphore done;
                qt::invoke(engineWorker(), [&] { done.release(); }, Qt::QueuedConnection);
                require(done.tryAcquire(1, 5000), "Idle work did not finish");
                access->revoke();
                bool delivered = false;
                idle.updated = idle.idle = [&] { delivered = true; };
                ReaderSession::drain([&] { drained.quit(); });
                drained.exec();
                require(!delivered && idle.image().cacheKey() == key
                                && idle.resourceStats() == stats && idle.cachedPages() == cached,
                        "An ended source published an idle image or neighbouring pages");
            }
            auto images = trackedResourceFactory(colorPath, imageLease, resourceOwner);
            auto illustrated =
                    std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
            illustrated->open({ colorPath, colorPath, QSize(758, 900), {}, {}, imageLease, images },
                              [&](OpeningResult result) {
                                  require(result.ready(), qPrintable(openingMessage(result)));
                                  opened.quit();
                              });
            opened.exec();
            require(illustrated->resourceStats().value("ready_images").toInt() == 0,
                    "Neighbour image regression loaded the future image during opening");
            illustrated->updated = [&] {
                if (!illustrated->busy())
                    rendered.quit();
            };
            require(illustrated->goTo(beforeImage[2]),
                    "Cannot jump before the illustrated chapter");
            rendered.exec();
            ReaderSession::drain([&] { drained.quit(); });
            drained.exec();
            require(illustrated->resourceStats().value("ready_images").toInt() == 0,
                    "Neighbour image regression reached the image too early");
            illustrated->updated = [&] {
                if (illustrated->busy())
                    return;
                // Cancel after the frame callback returns, with the pending
                // dispatch already scheduled and idle image work postponed.
                QTimer::singleShot(0, illustrated.get(), [&] { illustrated->cancelPendingTurn(); });
                rendered.quit();
            };
            require(illustrated->turn(1) && illustrated->turn(1),
                    "Cannot buffer a turn beside the future image");
            rendered.exec();
            illustrated->updated = {};
            QEventLoop loaded;
            QTimer poll;
            QObject::connect(&poll, &QTimer::timeout, &loaded, [&] {
                const auto stats = illustrated->resourceStats();
                if (!illustrated->busy() && stats.value("pending_images").toInt() == 0
                    && stats.value("ready_images").toInt() > 0 && illustrated->cachedPages() > 1)
                    loaded.quit();
            });
            poll.start(10);
            loaded.exec();
            poll.stop();
            require(illustrated->state()["position"].toString() == beforeImage[1],
                    "Cancelled image-page turn still ran");
            require(illustrated->cachedPages() > 1,
                    "Cancelling a scheduled turn did not resume deferred images and neighbours");
            images = {};
            resourceOwner.reset();
            require(illustrated->turn(1) && illustrated->turn(1),
                    "Could not queue a burst before closing");
            illustrated.reset();
            ReaderSession::drain([&] {
                require(resourceLifetime.expired(),
                        "A queued GUI frame kept resources alive after draining the worker");
                drained.quit();
            });
            drained.exec();
        }

        saved = session->state();
        saved["fingerprint"] = QString::fromLatin1(session->sourceHash());
        retained = session->retained();
        session.reset();
        ReaderSession::drain([&] { drained.quit(); });
        drained.exec();
        require(bool(retained), "Second retained candidate missing");
        session = std::move(retained);
        lease = std::make_shared<SourceLease>();
        ResourceFactory denied = [lease](const QMap<QString, qint64> &sizes, const QString &,
                                         std::shared_ptr<std::atomic_bool>) {
            return std::make_shared<ResourceCache>(
                    sizes.keys(),
                    ResourceCache::Access{ [](const QString &, const ResourceCache::Sink &,
                                              QString *) { return false; },
                                           [lease] { return lease->revoked(); },
                                           {},
                                           {} });
        };
        bool deniedFinished = false;
        session->open({ path, path, QSize(758, 900), saved, {}, lease, denied },
                      [&](OpeningResult result) {
                          require(!result.ready(), "Denied fresh access reused retained text");
                          deniedFinished = true;
                          opened.quit();
                      });
        opened.exec();
        require(deniedFinished && session->image().isNull(),
                "Failed fresh probe published an old frame");

        // Ready progress is queued immediately before the opening completion.
        // Start another opening there, then deliver the old queued completion.
        bool replacementStarted = false, staleFinished = false, replacementFinished = false;
        lease = std::make_shared<SourceLease>();
        session->open(
                { path,
                  path,
                  QSize(758, 900),
                  {},
                  {},
                  lease,
                  nativeResourceFactory(path, server.serverPort(), lease) },
                [&](OpeningResult) { staleFinished = true; },
                [&](OpeningStage stage, int percent) {
                    if (replacementStarted || stage != OpeningStage::Ready || percent != 100)
                        return;
                    replacementStarted = true;
                    lease = std::make_shared<SourceLease>();
                    session->open({ path,
                                    path,
                                    QSize(758, 900),
                                    {},
                                    {},
                                    lease,
                                    nativeResourceFactory(path, server.serverPort(), lease) },
                                  [&](OpeningResult result) {
                                      require(result.ready(), qPrintable(openingMessage(result)));
                                      replacementFinished = true;
                                      opened.quit();
                                  });
                });
        opened.exec();
        require(replacementStarted && replacementFinished && !staleFinished
                        && !session->image().isNull(),
                "Old queued opening completion reached a newer source generation");
        for (const bool hostRevokes : { false, true }) {
            ReaderSession metadata(test::readerFonts(), test::readerPlaceholder());
            auto access = std::make_shared<SourceLease>();
            metadata.open({ path,
                            path,
                            QSize(758, 900),
                            {},
                            {},
                            access,
                            localResourceFactory(path, access),
                            firstPositions },
                          [&](OpeningResult result) {
                              require(result.ready(), qPrintable(openingMessage(result)));
                              opened.quit();
                          });
            opened.exec();
            require(metadata.go(2), "Cannot open the text for a pending selection");
            metadata.updated = [&] {
                if (!metadata.busy())
                    opened.quit();
            };
            opened.exec();
            AnnotationPageEdges live;
            metadata.annotationPageEdges([&](AnnotationPageEdges edges) {
                live = edges;
                opened.quit();
            });
            opened.exec();
            require(!live.first.rectangles.isEmpty() && !live.last.end.isEmpty(),
                    "Expected selectable text on the displayed page");
            bool comparisonStale = false;
            metadata.compareNativePosition(live.last.end, [&](PositionComparison comparison) {
                comparisonStale = comparison.status == PositionComparison::Status::Stale;
            });
            int emptyReplies = 0;
            metadata.annotationPageEdges(
                    [&](AnnotationPageEdges edges) { emptyReplies += edges.first.text.isEmpty(); });
            metadata.annotationRange(live.first.start, live.last.end, [&](TextRange range) {
                emptyReplies += range.text.isEmpty();
            });
            metadata.annotationTokenAt(
                    live.first.rectangles.first().center(),
                    [&](AnnotationToken token) { emptyReplies += token.text.isEmpty(); });
            bool published = false;
            metadata.updated = [&] { published = true; };
            metadata.setChapters({ { "Ended source", "chapter", 0, 42 } }, {});
            if (hostRevokes)
                access->revoke();
            else
                metadata.cancelSource();
            ReaderSession::drain([&] { drained.quit(); });
            drained.exec();
            require(comparisonStale, "An ended source compared a native reading position");
            require(emptyReplies == 3, "An ended source returned a pending text selection");
            require(!published
                            && (metadata.chapters().isEmpty()
                                || metadata.chapters().first().title != "Ended source"),
                    "Chapter metadata reached the reader after its source ended");
        }
        // A source can end while the worker draws its next frame. A host may revoke
        // the lease directly, without notifying the facade first.
        enum class Pending { Font, Rotation, Turn };
        for (const bool hostRevokes : { false, true }) {
            for (const auto request : { Pending::Font, Pending::Rotation, Pending::Turn }) {
                ReaderSession cancelled(test::readerFonts(), test::readerPlaceholder());
                auto access = std::make_shared<SourceLease>();
                cancelled.open({ path,
                                 path,
                                 QSize(758, 900),
                                 {},
                                 {},
                                 access,
                                 localResourceFactory(path, access) },
                               [&](OpeningResult result) {
                                   require(result.ready(), qPrintable(openingMessage(result)));
                                   opened.quit();
                               });
                opened.exec();
                const auto shown = cancelled.image().cacheKey();
                bool published = false;
                cancelled.updated = [&] { published = true; };
                if (request == Pending::Font)
                    cancelled.editAppearance(appearance::Patch(
                            qt::object({ { "font_pixels", cancelled.fontSize() + 2 } })));
                else if (request == Pending::Rotation)
                    cancelled.resize(QSize(900, 758));
                else
                    require(cancelled.turn(1), "Cannot start the pending turn");
                require(cancelled.busy()
                                && cancelled.renderProgress().active == (request != Pending::Turn),
                        "The requested render must be in progress");
                if (hostRevokes)
                    access->revoke();
                else {
                    cancelled.cancelSource();
                    require(!cancelled.renderProgress().active,
                            "Source cancellation kept relayout progress active");
                }
                ReaderSession::drain([&] { drained.quit(); });
                drained.exec();
                require(!published && !cancelled.busy() && !cancelled.renderProgress().active
                                && cancelled.image().cacheKey() == shown,
                        "An ended source published its pending layout or left progress active");
            }
        }
        {
            QTemporaryDir logs;
            require(logs.isValid(), "Cannot create native export diagnostics");
            initializeDiagnostics(logs.path());
            QJsonObject event;
            setDiagnosticObserver([&](const QJsonObject &entry) {
                if (entry.value("event") == "native-export-end")
                    event = entry;
            });
            session->nativePosition([&](QString location, QString error) {
                require(location.isEmpty() && !error.isEmpty(),
                        "A later codec-free opening inherited platform mapping");
                opened.quit();
            });
            opened.exec();
            setDiagnosticObserver({});
            require(event.value("failed").toBool()
                            && event.value("error_code")
                                    == "error.no_supported_native_reading_position",
                    "Native export omitted its failure code");
            require(flushDiagnostics(), "Cannot flush native export diagnostics");
        }
        for (const bool keys : { false, true }) {
            strings::showKeys(keys);
            PositionComparison unplaced;
            session->compareNativePosition("any", [&](PositionComparison result) {
                unplaced = result;
                opened.quit();
            });
            opened.exec();
            require(unplaced.status == PositionComparison::Status::Failed
                            && !unplaced.error.isEmpty(),
                    "A position without a codec was not reported as failed");
        }
        strings::showKeys(false);
        {
            native::ResourceServer publisherServer;
            require(publisherServer.open(
                            publisherPath,
                            [publisherPath] { return native::openPlainArchive(publisherPath); }),
                    "Cannot serve the non-linear fixture");
            auto absolute =
                    std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
            auto absoluteLease = std::make_shared<SourceLease>();
            absolute->open(
                    { publisherPath,
                      publisherPath,
                      QSize(758, 900),
                      {},
                      {},
                      absoluteLease,
                      nativeResourceFactory(publisherPath, publisherServer.port(), absoluteLease) },
                    [&](OpeningResult result) {
                        require(result.ready(), qPrintable(openingMessage(result)));
                        opened.quit();
                    });
            opened.exec();
            SearchHit hit;
            QEventLoop found;
            absolute->search("Nonlinearspine", [&](SearchBatch batch) {
                if (!batch.hits.isEmpty()) {
                    hit = batch.hits.first();
                    found.quit();
                } else if (batch.done)
                    found.quit();
            });
            found.exec();
            require(!hit.start.isEmpty(), "Non-linear fixture has no searchable passage");
            absolute->updated = [&] {
                if (!absolute->busy())
                    opened.quit();
            };
            const bool wholeBook = !absolute->continuesAfter();
            if (wholeBook)
                require(hit.page > 0 && hit.page < absolute->pages(),
                        "Non-linear page is outside the book");
            require(absolute->goTo(hit.start), "Cannot locate the non-linear passage");
            opened.exec();
            const auto nonLinearImage = absolute->image();
            const auto chapters = absolute->chapters();
            require(!nonLinearImage.isNull() && chapters.size() == 3
                            && !chapters.last().title.isEmpty(),
                    "Cannot identify the non-linear page and its following chapter");
            require(absolute->turn(-1), "Cannot reach the page before the non-linear section");
            opened.exec();
            const QString preceding = absolute->state()["position"].toString();
            if (wholeBook)
                require(absolute->nextPage() == hit.page,
                        "Default paging skipped a non-linear section");
            require(absolute->turn(1), "Cannot turn into the non-linear section");
            opened.exec();
            require(absolute->image() == nonLinearImage,
                    "Default turn skipped a non-linear section");
            absolute->editAppearance(kobalt::appearance::Patch(
                    kobalt::qt::object({ { "hide_nonlinear_fragments", true } })));
            opened.exec();
            require(absolute->goTo(preceding),
                    "Cannot return to the page before the non-linear section");
            opened.exec();
            if (wholeBook)
                require(absolute->page() < hit.page && absolute->nextPage() > hit.page,
                        "Page turns did not expose the non-linear skip");
            require(absolute->turn(1), "Cannot turn across the non-linear section");
            opened.exec();
            require(absolute->chapterTitle() == chapters.last().title,
                    "Page turn did not skip to the next linear section");
            // Numbered jumps address the current layout. An unloaded chapter
            // has a source anchor even when its book page is still an estimate.
            require(wholeBook ? absolute->go(hit.page) : absolute->goTo(hit.start),
                    "Cannot navigate explicitly to the non-linear page");
            opened.exec();
            require(absolute->image() == nonLinearImage
                            && (!wholeBook || absolute->page() == hit.page),
                    "Absolute navigation skipped the non-linear page");
            absolute.reset();
            ReaderSession::drain([&] { drained.quit(); });
            drained.exec();
        }
        // A closed book can stay cached until the application destroys its
        // children, after aboutToQuit has stopped the engine worker.
        auto shutdownSession = session->retained();
        require(bool(shutdownSession), "Shutdown candidate did not retain its model");
        shutdownSession->setParent(&app);
        shutdownSession.release();
        lease->revoke();
        session.reset();
        ReaderSession::drain([&] { app.quit(); });
    });
    const auto result = app.exec();
    return result;
}

// Runs explicitly with --webkit and a controlled EPUB fixture.
static int webKitReader(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QTimer::singleShot(65000, &app, [] { require(false, "WPE reader test timed out"); });
    require(!qgetenv("KOBALT_WPE_RENDERER").isEmpty(), "Missing WPE renderer launcher");
    const auto path = QFileInfo(QString::fromLocal8Bit(argv[2])).absoluteFilePath();
    const auto identity = QUrl::fromLocalFile(path).toString();
    QTimer::singleShot(0, &app, [&] {
        const auto launcher = qgetenv("KOBALT_WPE_RENDERER");
#ifdef KOBALT_WITH_WEBKIT
        QTemporaryDir child;
        QFile recorder(child.filePath("run"));
        require(child.isValid() && recorder.open(QIODevice::WriteOnly),
                "Could not write the renderer test launcher");
        const QByteArray launchScript = "#!/bin/sh\n"
                                        "printf '%s\\n' \"$$\" > \"$KOBALT_TEST_WPE_PID\"\n"
                                        "exec \"$KOBALT_TEST_WPE_COMMAND\" \"$@\"\n";
        require(recorder.write(launchScript) == launchScript.size()
                        && recorder.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                                   | QFileDevice::ExeOwner),
                "Could not prepare the renderer test launcher");
        recorder.close();
        QFile pidFile(child.filePath("pid"));
        qputenv("KOBALT_TEST_WPE_PID", QFile::encodeName(pidFile.fileName()));
        qputenv("KOBALT_TEST_WPE_COMMAND", launcher);
        qputenv("KOBALT_WPE_RENDERER", QFile::encodeName(recorder.fileName()));
        const auto rendererPid = [&] {
            require(pidFile.open(QIODevice::ReadOnly), "Could not read the renderer PID");
            const auto pid = pidFile.readAll().trimmed().toInt();
            pidFile.close();
            require(pid > 1, "Invalid test renderer PID");
            return pid;
        };
#endif
        auto reader =
                std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
        auto lease = std::make_shared<SourceLease>();
        QEventLoop finished;
        OpeningResult outcome;
        const QSize firstSize(320, 260);
        {
            ReaderSession interrupted(test::readerFonts(), test::readerPlaceholder());
            const auto source = std::make_shared<SourceLease>();
            auto owner = std::make_shared<int>(0);
            const std::weak_ptr<int> lifetime = owner;
            auto resources = trackedResourceFactory(path, source, owner);
            owner.reset();
            bool cancelled = false;
            interrupted.open({ identity, path, firstSize, {}, {}, source, std::move(resources) },
                             [&](OpeningResult result) {
                                 cancelled = result.failure()
                                         && result.failure()->kind == OpeningFailureKind::Cancelled;
                             });
            // Let admission finish while its GUI delivery is still queued.
            QSemaphore admitted;
            qt::invoke(engineWorker(), [&] { admitted.release(); }, Qt::QueuedConnection);
            require(admitted.tryAcquire(1, 5000) && !lifetime.expired(),
                    "The pending WebKit opening did not retain its admitted source");
            interrupted.cancelSource();
            ReaderSession::drain([&] { finished.quit(); });
            finished.exec();
            require(cancelled && lifetime.expired() && !interrupted.busy(),
                    "The cancelled WebKit admission outlived the reader drain");
        }
        for (const auto kind : { OpeningFailureKind::Cancelled, OpeningFailureKind::Revoked }) {
            ReaderSession interrupted(test::readerFonts(), test::readerPlaceholder());
            const auto source = std::make_shared<SourceLease>();
            int completions = 0;
            interrupted.open(
                    { identity,
                      path,
                      firstSize,
                      {},
                      {},
                      source,
                      localResourceFactory(path, source) },
                    [&](OpeningResult result) {
                        ++completions;
                        require(result.failure() && result.failure()->kind == kind
                                        && !interrupted.busy() && interrupted.image().isNull(),
                                "Interrupted first WebKit render published a frame or wrong outcome");
                        finished.quit();
                    },
                    [&](OpeningStage stage, int percent) {
                        if (stage != OpeningStage::Ready || percent != 0)
                            return;
                        if (kind == OpeningFailureKind::Revoked)
                            interrupted.revokeSource();
                        else
                            interrupted.cancelSource();
                    });
            finished.exec();
            ReaderSession::drain([&] { finished.quit(); });
            finished.exec();
            require(completions == 1, "Interrupted WebKit opening completed more than once");
        }
        QVector<int> readyProgress;
        reader->open(
                { identity, path, firstSize, {}, {}, lease, localResourceFactory(path, lease) },
                [&](OpeningResult result) {
                    outcome = result;
                    finished.quit();
                },
                [&](OpeningStage stage, int percent) {
                    if (stage == OpeningStage::Ready)
                        readyProgress.append(percent);
                });
        finished.exec();
        require(outcome.ready(), qPrintable(openingMessage(outcome)));
        require(readyProgress == QVector<int>({ 0, 100 }), "Missing WebKit first-frame progress");
        require(reader->syncDigest().size() == 32 && reader->syncFilenameDigest().size() == 32,
                "WebKit opening did not retain both KOReader document matching digests");
        require(reader->usesWebKit() && reader->image().size() == firstSize && reader->pages() > 0
                        && reader->bookPages() == 0 && !reader->bookPagesEstimated()
                        && (reader->chapterPages() == 0 || reader->chapterPagesEstimated())
                        && reader->hasBookProgress() && reader->sourceProgressEstimated(),
                "WPE did not publish a first frame or reported an unknown total as a number");
        const auto spineCount = reader->chapterPageCount();
        require(spineCount.paging == ChapterProgress::Paging::SpineItem
                        && spineCount.page == reader->page() + 1
                        && spineCount.pages == reader->pages(),
                "WebKit chapter progress did not describe the measured spine item");
        const auto sharedPixels = reader->image().constBits();
        const auto illustration = reader->singleImage();
        require(!illustration.isEmpty() && reader->canPreviewImage(illustration.center())
                        && reader->imageContent().images.known,
                "WebKit did not expose eligible illustration geometry without page metadata writes");
        QImage extracted;
        QEventLoop imageDone;
        reader->imageAt(illustration.center(), [&](QImage value) {
            extracted = std::move(value);
            QTimer::singleShot(0, &imageDone, &QEventLoop::quit);
        });
        imageDone.exec();
        require(!extracted.isNull() && extracted.size() == QSize(600, 851)
                        && reader->image().constBits() == sharedPixels,
                "Image extraction changed the leased page buffer or lost the admitted illustration");
        const auto first = reader->image().copy();
        const auto layout = reader->layoutRevision();
        reader->setPublisherPageNumbers(true);
        require(!reader->busy() && reader->layoutRevision() == layout
                        && reader->displayBookPosition({}).contains('~'),
                "Publisher numbering changed the layout or hid estimated source progress");
        bool labelsReturned = false, boundariesReturned = false;
        const auto settled = [&] {
            if (labelsReturned && boundariesReturned)
                finished.quit();
        };
        const auto historyPosition = reader->state().value("position").toString();
        reader->printedPageLabels({ historyPosition, "invalid-position" }, [&](const auto &labels) {
            require(!labels.contains("invalid-position")
                            && (labels.isEmpty()
                                || (labels.size() == 1
                                    && !labels.value(historyPosition).isEmpty())),
                    "Native historical labels included an unresolved source");
            labelsReturned = true;
            settled();
        });
        reader->chapterBoundaryActions(0, [&](const auto &) {
            boundariesReturned = true;
            settled();
        });
        if (!boundariesReturned || !labelsReturned)
            finished.exec();
        require(labelsReturned && boundariesReturned,
                "WPE historical labels or main-text action completion violated their contract");
        {
            ReaderSession appearancePreview(test::readerFonts(), test::readerPlaceholder());
            QString previewError;
            appearancePreview.openPreview(*reader, firstSize, [&](QString error) {
                previewError = std::move(error);
                finished.quit();
            });
            finished.exec();
            require(previewError.isEmpty() && appearancePreview.image() == first
                            && reader->image() == first,
                    "WPE appearance preview failed or replaced the committed reading frame");
        }
        const auto wait = [&] {
            if (reader->busy())
                finished.exec();
            require(reader->error().isEmpty(), qPrintable(reader->error()));
        };
        reader->updated = [&] { finished.quit(); };
        QTemporaryDir covers;
        const auto hostPath = covers.filePath("host-cover.png");
        QImage hostCover(64, 96, QImage::Format_RGB32);
        hostCover.fill(Qt::red);
        require(covers.isValid() && hostCover.save(hostPath),
                "Could not write a host cover fixture");
        QImage cover;
        QFileInfo coverSource;
        const auto readCover = [&](const QString &preferred, bool embeddedFirst) {
            reader->coverImage(
                    QSize(120, 180),
                    [&](QImage image, QFileInfo source) {
                        cover = std::move(image);
                        coverSource = std::move(source);
                        finished.quit();
                    },
                    preferred, embeddedFirst);
            finished.exec();
        };
        readCover(hostPath, false);
        require(cover == hostCover && coverSource.filePath() == hostPath,
                "WebKit did not honor the host cover preference and provenance");
        readCover(hostPath, true);
        require(!cover.isNull() && cover != hostCover && !coverSource.exists(),
                "WebKit did not prefer the admitted embedded cover");
        const auto embeddedCover = cover;
        readCover(covers.filePath("missing.png"), false);
        require(cover == embeddedCover && reader->image() == first,
                "Cover fallback changed the displayed page or lost the embedded cover");

        const QSize thumbnailBounds(160, 130);
        const auto firstPosition = reader->state().value("position");
        QImage preview;
        QEventLoop previewDone;
        reader->previewAdjacentPage(1, thumbnailBounds, {}, [&](QImage image, bool) {
            preview = std::move(image);
            previewDone.quit();
        });
        previewDone.exec();
        require(preview.size() == thumbnailBounds && reader->image() == first
                        && reader->state().value("position") == firstPosition,
                "WPE preview replaced the confirmed reading position or pixels");
        require(reader->turn(1), "WPE rejected a forward turn");
        wait();
        require(reader->image() != first, "WPE did not turn to the previewed page");
        QImage committedPreview;
        reader->previewPage(reader->page(), thumbnailBounds, [&](QImage image) {
            committedPreview = std::move(image);
            previewDone.quit();
        });
        previewDone.exec();
        require(committedPreview == preview, "WPE preview did not match the target page");
        require(reader->turn(-1), "WPE rejected a reverse turn");
        wait();
        require(reader->page() == 0 && reader->image() == first, "WPE first page did not restore");
        bool cancelledPreview = false;
        reader->previewAdjacentPage(1, thumbnailBounds, {},
                                    [&](QImage, bool) { cancelledPreview = true; });
        reader->cancelPagePreview();
        require(reader->turn(1), "WPE did not queue a turn behind an in-flight preview");
        wait();
        require(!cancelledPreview && reader->image() != first,
                "WPE published a cancelled preview or discarded the queued turn");
        require(reader->turn(-1), "WPE rejected a reverse turn after a cancelled preview");
        wait();
#ifdef KOBALT_WITH_WEBKIT
        const auto originalPosition = reader->state().value("position");
        const auto retained = reader->image();
        const auto pid = rendererPid();
        require(::kill(pid, SIGSTOP) == 0 && reader->turn(1) && reader->busy()
                        && ::kill(pid, SIGKILL) == 0,
                "Could not kill a renderer with a turn outstanding");
        finished.exec();
        require(!reader->busy() && !reader->error().isEmpty() && reader->image() == first
                        && reader->state().value("position") == originalPosition,
                "Renderer failure replaced the last confirmed position or pixels");
        require(reader->turn(1), "WPE rejected a turn after renderer failure");
        wait();
        require(rendererPid() != pid && reader->image() != first && retained == first,
                "WPE recovery did not use fresh slots or replaced a retained image");
        require(reader->turn(-1), "WPE rejected a reverse turn after recovery");
        wait();
        require(reader->image() == first, "WPE recovery changed the original page");
#endif
        const auto target = QStringLiteral("OEBPS/chapter1.xhtml");
        require(reader->title().contains("Type Tester") && !reader->author().isEmpty()
                        && reader->chapters().size() > 2
                        && reader->chapters()[2].title.contains("Room to Breathe"),
                "WPE did not read EPUB 3 metadata and TOC");
        require(reader->goToChapter(2), "WPE rejected a TOC entry");
        const int reflowPixels = minimumFontPixels() + 2;
        reader->editAppearance(appearance::Patch({ { "font_pixels", reflowPixels } }), firstSize);
        wait();
        require(reader->sourceLocation().href == target && reader->fontSize() == reflowPixels,
                "A WPE reflow dropped the in-flight chapter jump or font request");
        {
            const auto source = reader->sourceLocation();
            const auto pixels = reader->image();
            while (!reader->prepareSyncedPosition())
                finished.exec();
            const auto legacy = reader->syncedPosition();
            require(!legacy.isEmpty() && legacy.startsWith('/')
                            && reader->syncedPositionError().isEmpty()
                            && reader->sourceLocation() == source && reader->image() == pixels,
                    "Source export did not produce a Blaze anchor without changing the reader");
            QEventLoop syncDone;
            QString placeholder;
            reader->displayedText(reader->page(), [&](QString text) {
                placeholder = text;
                syncDone.quit();
            });
            syncDone.exec();
            require(placeholder.isEmpty(),
                    "A position-conversion document supplied displayed text");
            SyncedPositionDescription description;
            reader->describeSyncedPosition(legacy, [&](SyncedPositionDescription value) {
                description = value;
                syncDone.quit();
            });
            syncDone.exec();
            require(description.comparison.status == PositionComparison::Status::Compared
                            && description.comparison.direction == 0,
                    "Equivalent Blaze/source positions did not compare equally");
            bool imported = false;
            require(reader->goToSyncedPosition(legacy,
                                               [&](QString error) {
                                                   require(error.isEmpty(), qPrintable(error));
                                                   imported = true;
                                                   syncDone.quit();
                                               }),
                    "WebKit refused a mapped KOReader position");
            syncDone.exec();
            require(imported && !reader->busy() && reader->sourceLocation().href == source.href,
                    "Mapped import completed before its confirmed destination frame");
            const auto beforeFailure = reader->state().value("position");
            require(reader->goToSyncedPosition(
                            "/invalid/no-such-node.0",
                            [&](QString error) {
                                require(!error.isEmpty(),
                                        "Unresolved mapping was reported as successful");
                                syncDone.quit();
                            }),
                    "WebKit refused to validate an unresolved sync position");
            syncDone.exec();
            require(reader->state().value("position") == beforeFailure && !reader->busy(),
                    "Unresolved sync import changed the reading position");
            auto missing = source;
            missing.path.append(65535);
            const auto retainedPixels = reader->image();
            require(reader->goToSyncedPosition(
                            sourcePositionToken(missing, reader->sourceHash()),
                            [&](QString error) {
                                require(!error.isEmpty(),
                                        "An unresolved renderer target was accepted");
                                syncDone.quit();
                            }),
                    "Could not validate an unresolved source import");
            syncDone.exec();
            require(reader->state().value("position") == beforeFailure
                            && reader->image() == retainedPixels && reader->error().isEmpty(),
                    "A renderer fallback replaced a valid passage or made the reader unusable");
            auto approximate = source;
            approximate.offset = 2 * 1024 * 1024;
            require(reader->goToSyncedPosition(
                            sourcePositionToken(approximate, reader->sourceHash()),
                            [&](QString error) {
                                require(!error.isEmpty(),
                                        "An approximate import was reported as exact");
                                syncDone.quit();
                            }),
                    "Could not validate an approximate source import");
            syncDone.exec();
            require(reader->state().value("position") == beforeFailure
                            && reader->image() == retainedPixels && reader->error().isEmpty(),
                    "Approximate import did not restore the confirmed source frame");
            AnnotationPageEdges restoredEdges;
            reader->annotationPageEdges([&](AnnotationPageEdges edges) {
                restoredEdges = edges;
                syncDone.quit();
            });
            syncDone.exec();
            require(!restoredEdges.first.text.isEmpty()
                            && !restoredEdges.first.rectangles.isEmpty(),
                    "A failed approximate import left geometry queries on a different renderer view");
            auto interior = source;
            interior.offset = qMax(0, source.offset) + 1;
            const auto exactToken = sourcePositionToken(interior, reader->sourceHash());
            require(reader->goToSyncedPosition(exactToken,
                                               [&](QString error) {
                                                   require(error.isEmpty(), qPrintable(error));
                                                   syncDone.quit();
                                               }),
                    "Could not import an exact interior source point");
            syncDone.exec();
            require(reader->sourceLocation() == interior
                            && reader->state().value("position") == exactToken,
                    "Exact import was replaced by the first visible word of its page");
            for (const int size : { reflowPixels + 1, reflowPixels }) {
                reader->editAppearance(appearance::Patch({ { "font_pixels", size } }));
                while (reader->busy())
                    finished.exec();
                require(reader->sourceLocation() == interior
                                && reader->state().value("position") == exactToken,
                        "Reflow replaced the canonical imported source point");
            }
            require(reader->goTo(sourcePositionToken(source, reader->sourceHash())),
                    "Could not restore the original source point");
            while (reader->busy())
                finished.exec();
        }
        const auto beforeReflow = reader->image().copy();
        require(reader->adjustWebKitFont(+3), "WPE rejected font size");
        require(reader->adjustWebKitFont(+2), "WPE rejected newer font size");
        wait();
        require(reader->fontSize() == reflowPixels + 5 && reader->image() != beforeReflow
                        && reader->sourceLocation().href == target,
                "WPE did not publish the latest font size and pixels");
        reader->resize(QSize(320, 240));
        wait();
        require(reader->image().size() == QSize(320, 240), "WPE viewport did not reflow");
        const auto savedLocation = reader->sourceLocation();
        const auto bookmark = reader->state().value("position").toString();
        const auto digest = reader->sourceHash();
        require(sourcePositionFromToken(bookmark, digest) == savedLocation
                        && !sourcePositionFromToken(bookmark, QByteArray("another-book")).valid(),
                "Bookmark location did not belong to its publication");
        Location unlaidChapter, unlistedChapter;
        unlaidChapter.href = QStringLiteral("OEBPS/chapter2.xhtml");
        unlistedChapter.href = QStringLiteral("OEBPS/unknown.xhtml");
        auto otherColumn = savedLocation;
        otherColumn.offset += 500;
        const auto deferred = sourcePositionToken(unlaidChapter, digest);
        require(reader->canNavigateSourcePosition(deferred)
                        && !reader->canNavigateSourcePosition(
                                sourcePositionToken(unlistedChapter, digest))
                        && !reader->canNavigateSourcePosition(
                                sourcePositionToken(unlaidChapter, "other-publication")),
                "WebKit confused a deferred chapter mark with an invalid position");
        reader->pageSummary(reader->page(), [&](PageSummary summary) {
            require(summary.start == bookmark && summary.bookPage == -1
                            && !reader->hasExactBookPage(),
                    "WebKit presented an unverified page number in a new bookmark");
            finished.quit();
        });
        finished.exec();
        reader->bookmarkLocations(
                { bookmark, sourcePositionToken(otherColumn, digest), deferred },
                [&](BookmarkLocations locations) {
                    require(locations.pages == QVector<int>({ reader->page(), -1, -1 })
                                    && locations.bookPages == QVector<int>({ -1, -1, -1 }),
                            "WebKit labeled unmeasured mark pages");
                    finished.quit();
                },
                true, false);
        finished.exec();
        qunsetenv("KOBALT_WPE_RENDERER");
        const auto openAgain = [&](const QString &book, const QJsonObject &saved, QSize size) {
            auto reopened =
                    std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
            const auto fresh = std::make_shared<SourceLease>();
            reopened->open({ QUrl::fromLocalFile(book).toString(),
                             book,
                             size,
                             saved,
                             {},
                             fresh,
                             localResourceFactory(book, fresh) },
                           [&](OpeningResult result) {
                               outcome = result;
                               finished.quit();
                           });
            finished.exec();
            require(outcome.ready(), qPrintable(openingMessage(outcome)));
            reopened->updated = [&finished] { finished.quit(); };
            return reopened;
        };
        {
            qputenv("KOBALT_WPE_RENDERER", launcher);
            auto nativeSession =
                    std::make_unique<ReaderSession>(test::readerFonts(), test::readerPlaceholder());
            auto &native = *nativeSession;
            const auto access = std::make_shared<SourceLease>();
            const auto codec = nickel::positionCodec();
            native.open({ identity,
                          path,
                          firstSize,
                          {},
                          {},
                          access,
                          localResourceFactory(path, access),
                          codec },
                        [&](OpeningResult result) {
                            outcome = result;
                            finished.quit();
                        });
            finished.exec();
            require(outcome.ready(), "Could not open the source/native conversion fixture");
            native.updated = [&finished] { finished.quit(); };
            while (native.chapters().size() < 3 || native.busy())
                finished.exec();
            require(native.goToChapter(2), "Could not select a native conversion passage");
            while (native.busy())
                finished.exec();
            QEventLoop nativeDone;
            QString position, error;
            native.nativePosition([&](QString value, QString failure) {
                position = value;
                error = failure;
                nativeDone.quit();
            });
            nativeDone.exec();
            require(!position.isEmpty() && error.isEmpty(), "Source/native export failed");
            PositionComparison comparison;
            native.compareNativePosition(position, [&](PositionComparison value) {
                comparison = value;
                nativeDone.quit();
            });
            nativeDone.exec();
            require(comparison.status == PositionComparison::Status::Compared
                            && comparison.direction == 0,
                    qPrintable(
                            QString("Native comparison failed: status %1, direction %2, error %3, native %4, source %5")
                                    .arg(int(comparison.status))
                                    .arg(comparison.direction)
                                    .arg(comparison.error)
                                    .arg(position)
                                    .arg(sourcePositionToken(native.sourceLocation(),
                                                             native.sourceHash()))));
            require(native.goToNative(position,
                                      [&](QString failure) {
                                          error = failure;
                                          nativeDone.quit();
                                      }),
                    "Native import was not accepted");
            nativeDone.exec();
            require(error.isEmpty() && !native.busy(),
                    "Native import failed or completed before its destination frame");
            bool superseded = false;
            const auto larger = native.fontSize() + 1;
            require(native.goToNative(position,
                                      [&](QString failure) {
                                          superseded = !failure.isEmpty();
                                          finished.quit();
                                      }),
                    "Could not prepare a native import before reflow");
            native.editAppearance(appearance::Patch({ { "font_pixels", larger } }));
            while (native.busy() || !superseded)
                finished.exec();
            require(native.error().isEmpty() && native.fontSize() == larger,
                    "An obsolete native import blocked the requested reflow");
            struct NativeBridge final : ReadingBridge
            {
                ReadingProgress progress;
                ReadingActivity observed;
                int starts = 0, writes = 0, stops = 0, finishes = 0;
                bool changed = false, finished = false;
                bool deviceTransition() const override { return false; }
                bool writable() const override { return true; }
                ReadingProgress read(QString *) const override { return progress; }
                bool takeChange() override { return std::exchange(changed, false); }
                bool signalsChanges() const override { return true; }
                NativeActivityResult markReading() override
                {
                    ++starts;
                    return NativeActivityResult::Completed;
                }
                void observeReading(const ReadingActivity &value) override { observed = value; }
                void stopReading() override { ++stops; }
                void finishReading(std::function<void(NativeActivityResult)> done) override
                {
                    ++finishes;
                    done(NativeActivityResult::Completed);
                }
                NativeSaveResult write(const ReadingProgress &expected, const QString &location,
                                       double, bool complete, const ReadingActivity &) override
                {
                    require(expected == progress, "Source native save used a stale baseline");
                    ++writes;
                    finished = complete;
                    progress.location = location;
                    ++progress.modified;
                    progress.status = complete ? 2 : 1;
                    return NativeSaveResult::verified(progress, false);
                }
            };
            auto bridge = std::make_unique<NativeBridge>();
            auto *calls = bridge.get();
            calls->progress = { identity, position, 1000, 1, true };
            const auto baseline = calls->progress;
            QTemporaryDir nativeProfile;
            require(nativeProfile.isValid(), "Could not prepare the source native profile");
            const storage::Paths nativePaths{ nativeProfile.path() };
            auto nativeBook = std::make_unique<ReadingBook>(
                    std::move(nativeSession), nativePaths.bookState(identity), nativePaths,
                    identity, native.sourceHash(), std::move(bridge), baseline, baseline);
            require(nativeBook->canWriteNative(), "Source reader still disabled its native bridge");
            nativeBook->markNativeReading();
            while (!native.prepareSyncedPosition())
                finished.exec();
            nativeBook->observeReading();
            require(calls->starts == 1 && calls->observed.sourceFlow
                            && !calls->observed.nativePosition.isEmpty()
                            && calls->observed.position.startsWith('/'),
                    "Source reading did not reach native activity with mapped positions");
            QString savedCanonical;
            nativeBook->onPositionSaved(
                    [&](const QString &saved, quint64) { savedCanonical = saved; });
            require(nativeBook->writeNative(position, {}).saved() && calls->writes == 1,
                    "Source native progress write was not accepted");
            require(savedCanonical == native.state().value("position").toString(),
                    "Native acknowledgement used a platform position as the canonical source position");
            require(native.goToFraction(1), "Could not prepare source native completion");
            while (native.busy() || !native.mainSourceProgress().ready())
                finished.exec();
            require(nativeBook->offerFinish(), "Source native completion was not offered");
            nativeBook->markFinished();
            native.nativePosition([&](QString value, QString failure) {
                position = value;
                error = failure;
                nativeDone.quit();
            });
            nativeDone.exec();
            require(error.isEmpty() && nativeBook->writeNative(position, {}).saved()
                            && calls->finished && calls->progress.status == 2,
                    "Source completion did not reach the native finished state");
            calls->progress.status = 0;
            calls->progress.location.clear();
            ++calls->progress.modified;
            calls->changed = true;
            nativeBook->pollProgress();
            require(nativeBook->pendingProgress(),
                    "A later native unread change was not reconciled by WebKit");
            bool ended = false;
            nativeBook->finishReading([&](NativeActivityResult result) {
                ended = result == NativeActivityResult::Completed;
            });
            require(ended && calls->finishes == 1 && calls->stops > 0,
                    "Source reading skipped native activity completion");
            const auto nativeFingerprint = native.sourceHash();
            native.cancelSource();
            nativeBook.reset();
            auto unreadRecord = storage::readBookState(nativePaths, identity).object;
            auto unread = baseline;
            unread.status = 0;
            unreadRecord["schema"] = 1;
            unreadRecord["book"] = identity;
            unreadRecord["fingerprint"] = QString::fromLatin1(nativeFingerprint);
            unreadRecord["nickel_progress"] = unread.json();
            require(storage::writeBookState(nativePaths, identity, unreadRecord),
                    "Could not prepare an unchanged native unread baseline");
            auto unmoved = openAgain(path, unreadRecord, firstSize);
            require(!unmoved->webKitPositionChanged(),
                    "A new opening reported an explicit reading move");
            auto openingBridge = std::make_unique<NativeBridge>();
            openingBridge->progress = unread;
            const auto unmovedHash = unmoved->sourceHash();
            auto openingBook = std::make_unique<ReadingBook>(
                    std::move(unmoved), nativePaths.bookState(identity), nativePaths, identity,
                    unmovedHash, std::move(openingBridge), unread, unread);
            openingBook->markNativeReading();
            bool checkpointed = false;
            openingBook->checkpointForClose([&](bool saved) {
                checkpointed = saved;
                nativeDone.quit();
            });
            nativeDone.exec();
            require(checkpointed
                            && ReadingProgress::fromJson(
                                       storage::readBookState(nativePaths, identity)
                                               .object.value("nickel_progress")
                                               .toObject())
                                            .status
                                    == 1,
                    "An unmoved opening did not retain the acknowledged native reading status");
            openingBook.reset();
            qunsetenv("KOBALT_WPE_RENDERER");
        }
        {
            auto original = openAgain(path, {}, firstSize);
            require(original->goToChapter(2), "Could not prepare a legacy-only saved passage");
            while (original->busy())
                finished.exec();
            const auto originalSnapshot = original->state();
            auto legacyOnly = originalSnapshot;
            legacyOnly["book"] = identity;
            legacyOnly["schema"] = 1;
            legacyOnly["fingerprint"] = QString::fromLatin1(original->sourceHash());
            const auto originalSource = original->sourceLocation();
            qputenv("KOBALT_WPE_RENDERER", launcher);
            auto restored = openAgain(path, legacyOnly, firstSize);
            require(restored->usesWebKit()
                            && restored->sourceLocation().href == originalSource.href,
                    "WebKit did not restore a legacy-only Blaze checkpoint");
            require(original->state().value("position") == originalSnapshot.value("position")
                            && original->state().value("dom_version")
                                    == originalSnapshot.value("dom_version"),
                    "Legacy conversion changed the other engine's reading position");
            restored.reset();
            QFile archive(path);
            require(archive.open(QIODevice::ReadOnly), "Could not prepare a legacy archive hash");
            auto oldRecord = legacyOnly;
            oldRecord.remove("fingerprint");
            oldRecord.remove(sourcePositionKey);
            oldRecord["sha256"] = QString::fromLatin1(
                    QCryptographicHash::hash(archive.readAll(), QCryptographicHash::Sha256)
                            .toHex());
            QTemporaryDir oldProfile;
            require(oldProfile.isValid(), "Could not prepare the legacy-boundary profile");
            const storage::Paths oldPaths{ oldProfile.path() };
            require(storage::writeBookState(oldPaths, identity, oldRecord),
                    "Could not seed a legacy hash checkpoint");
            auto oldSession = openAgain(path, oldRecord, firstSize);
            const auto oldHash = oldSession->sourceHash();
            auto oldBook = std::make_unique<ReadingBook>(
                    std::move(oldSession), oldPaths.bookState(identity), oldPaths, identity,
                    oldHash, nullptr, ReadingProgress{}, ReadingProgress{});
            auto *unchanged = oldBook->session();
            require(unchanged->savedStateMatched() && !unchanged->webKitPositionChanged(),
                    "The legacy hash opening was not recognized as an unchanged source");
            while (unchanged->chapters().size() < 2)
                finished.exec();
            QEventLoop boundaryDone;
            bool marked = false;
            unchanged->chapterBoundaryActions(
                    1, [&](QVector<ReaderSession::ChapterBoundaryAction> actions) {
                        for (const auto &action : actions)
                            if (action.start && !action.reset) {
                                marked = action.apply();
                                break;
                            }
                        boundaryDone.quit();
                    });
            boundaryDone.exec();
            require(marked && !unchanged->webKitPositionChanged(),
                    "Could not mark a boundary without moving the legacy reading position");
            bool saved = false;
            oldBook->checkpointForClose([&](bool ok) {
                saved = ok;
                boundaryDone.quit();
            });
            boundaryDone.exec();
            const auto afterMark = storage::readBookState(oldPaths, identity).object;
            require(saved && afterMark.value("position") == oldRecord.value("position")
                            && !afterMark.contains(sourcePositionKey)
                            && afterMark.value("main_text_marks").toObject().contains("start"),
                    "A boundary-only save invented a resume point for a matching legacy checkpoint");
            oldBook.reset();
            original.reset();
            qunsetenv("KOBALT_WPE_RENDERER");
        }
        auto blaze = openAgain(path, {}, firstSize);
        const auto legacy = blaze->state().value("position");
        const auto domVersion = blaze->state().value("dom_version");
        require(!legacy.toString().isEmpty() && domVersion.isDouble(),
                "Default engine must supply an XPointer and DOM version");
        blaze.reset();
        QTemporaryDir profile;
        require(profile.isValid(), "Could not create M6 test profile");
        const storage::Paths paths{ profile.path() };
        const ReadingProgress nickelUnread{ identity, {}, 1234, 0, true };
        QJsonObject legacyState{ { "book", identity },
                                 { "schema", 1 },
                                 { "fingerprint", QString::fromLatin1(digest) },
                                 { "position", legacy },
                                 { "dom_version", domVersion } };
        require(storage::writeBookState(paths, identity, legacyState),
                "Could not seed legacy state");
        {
            qint64 activeClock = 1000;
            auto book = std::make_unique<ReadingBook>(
                    std::move(reader), paths.bookState(identity), paths, identity, digest, nullptr,
                    nickelUnread, nickelUnread, QString(), ReadingHistory::UtcClock(),
                    [&] { return activeClock; });
            book->observeReading();
            require(book->readingActive() && book->tracksReadingHistory(),
                    "WPE did not start shared local reading history");
            activeClock += 60000;
            book->sleepReading({});
            activeClock += 60000;
            require(book->readingMilliseconds() == 60000, "WPE counted sleep as reading time");
            book->observeReading();
            activeClock += 30000;
            book->rememberAppearance();
            QEventLoop appearanceSaved;
            QTimer appearancePoll;
            QObject::connect(&appearancePoll, &QTimer::timeout, &appearanceSaved, [&] {
                if (!book->savesPending())
                    appearanceSaved.quit();
            });
            appearancePoll.start(1);
            if (book->savesPending())
                appearanceSaved.exec();
            auto newer = storage::readBookState(paths, identity).object;
            newer["future_engine_field"] = QStringLiteral("keep latest");
            require(storage::writeBookState(paths, identity, newer),
                    "Could not seed a concurrent supported book-field edit");
            const auto chooseDictionary = [&](const QString &id) {
                QEventLoop choiceDone;
                bool complete = false, saved = false;
                book->saveDictionaryChoice(id, [&](bool ok) {
                    saved = ok;
                    complete = true;
                    choiceDone.quit();
                });
                if (!complete)
                    choiceDone.exec();
                return saved;
            };
            require(chooseDictionary(QStringLiteral("fixture-a"))
                            && book->dictionaryChoice() == "fixture-a",
                    "WebKit did not accept the shared dictionary preference");
            const auto dictionaryRecord = storage::readBookState(paths, identity).object;
            require(dictionaryRecord.value("dictionary_id").toString() == "fixture-a"
                            && dictionaryRecord.value("future_engine_field").toString()
                                    == "keep latest"
                            && dictionaryRecord.value("position") == legacy
                            && dictionaryRecord.value("dom_version") == domVersion,
                    "Dictionary preference changed a source checkpoint or another engine's fields");
            require(storage::profileTransaction(
                            paths.directory,
                            [](QSqlDatabase &db) {
                                return QSqlQuery(db).exec(
                                        "CREATE TRIGGER reject_dictionary BEFORE UPDATE ON book_state "
                                        "BEGIN SELECT RAISE(FAIL,'dictionary fixture'); END");
                            }),
                    "Could not prepare dictionary rollback check");
            require(!chooseDictionary(QStringLiteral("rejected-choice"))
                            && book->dictionaryChoice() == "fixture-a"
                            && storage::readBookState(paths, identity)
                                            .object.value("dictionary_id")
                                            .toString()
                                    == "fixture-a",
                    "Failed dictionary persistence changed the accepted preference");
            require(storage::profileTransaction(paths.directory,
                                                [](QSqlDatabase &db) {
                                                    return QSqlQuery(db).exec(
                                                            "DROP TRIGGER reject_dictionary");
                                                }),
                    "Could not release dictionary rollback check");
            QEventLoop choicesDone;
            int choiceCallbacks = 0;
            bool choicesSaved = true;
            const auto choiceComplete = [&](bool ok) {
                choicesSaved &= ok;
                if (++choiceCallbacks == 2)
                    choicesDone.quit();
            };
            book->saveDictionaryChoice(QStringLiteral("fixture-b"), choiceComplete);
            book->saveDictionaryChoice(QStringLiteral("fixture-a"), choiceComplete);
            if (choiceCallbacks != 2)
                choicesDone.exec();
            require(choicesSaved && book->dictionaryChoice() == "fixture-a"
                            && storage::readBookState(paths, identity)
                                            .object.value("dictionary_id")
                                            .toString()
                                    == "fixture-a",
                    "Queued dictionary edits did not preserve the last explicit choice");
            newer = storage::readBookState(paths, identity).object;
            require(storage::profileTransaction(
                            paths.directory,
                            [](QSqlDatabase &db) {
                                return QSqlQuery(db).exec(
                                        "CREATE TRIGGER reject_activity BEFORE UPDATE ON reading_sessions "
                                        "BEGIN SELECT RAISE(FAIL,'activity fixture'); END");
                            }),
                    "Could not prepare the activity rollback fixture");
            QEventLoop failedSave;
            bool failed = false;
            book->onCheckpointFailed([&] {
                failed = true;
                failedSave.quit();
            });
            book->saveReadingActivity();
            failedSave.exec();
            ActivityRecords rolledBack;
            require(failed && book->activitySaveCoolingDown()
                            && ActivityRecordStore::read(paths.directory, {}, QDate::currentDate(),
                                                         &rolledBack)
                            && rolledBack.sessions.size() == 1
                            && rolledBack.sessions.first().milliseconds == 60000
                            && storage::readBookState(paths, identity).object == newer,
                    "WPE failed activity transaction changed its book record or history");
            require(storage::profileTransaction(paths.directory,
                                                [](QSqlDatabase &db) {
                                                    return QSqlQuery(db).exec(
                                                            "DROP TRIGGER reject_activity");
                                                }),
                    "Could not release the activity rollback fixture");
            QJsonObject queued;
            require(book->checkpoint(&queued, true), "Could not retry the WPE activity checkpoint");
            require(queued.value("position") == book->session()->state().value("position"),
                    "WebKit checkpoint report did not describe the current reader position");
            // Closing during the retry must capture the newer duration.
            activeClock += 10000;
            book->stopReading(true);
            require(book->readingMilliseconds() == 100000,
                    "WPE active reading time did not resume after sleep");
            bool saved = false;
            QEventLoop savedLoop;
            book->checkpointForClose([&](bool ok) {
                saved = ok;
                savedLoop.quit();
            });
            savedLoop.exec();
            require(saved, "WPE close did not checkpoint its position");
            require(book->session()->turn(1), "WPE rejected turn before close");
        }
        ReaderSession::drain([&] { finished.quit(); });
        finished.exec();
        require(lease->revoked(), "WPE kept the source lease after close");
        const auto record = storage::readBookState(paths, identity).object;
        ActivityRecords activity;
        require(ActivityRecordStore::read(paths.directory, {}, QDate::currentDate(), &activity)
                        && activity.sessions.size() == 1
                        && activity.sessions.first().milliseconds == 100000
                        && !activity.sessions.first().startPosition.isEmpty()
                        && !activity.sessions.first().endPosition.isEmpty()
                        && record.value("future_engine_field").toString() == "keep latest",
                "WPE activity checkpoint lost history, source positions or a saved engine field");
        require(record.value("position") == legacy && record.value("dom_version") == domVersion
                        && record.value("dictionary_id").toString() == "fixture-a"
                        && savedSourcePosition(record, digest) == savedLocation,
                "WPE changed legacy fields or lost the source location");
        auto nativeCheck = record;
        require(!resetNativeUnread(nativeCheck, nickelUnread) && nativeCheck == record,
                "An unchanged unread Nickel baseline cleared WPE progress");
        auto future = record;
        auto unsupported = future.value(sourcePositionKey).toObject();
        unsupported["version"] = 19;
        future[sourcePositionKey] = unsupported;
        require(!rememberSourcePosition(future, savedLocation, digest, QStringLiteral("wpe"))
                        && future.value(sourcePositionKey) == unsupported,
                "An unsupported source record was replaced");
        auto olderEdit = record;
        olderEdit["position"] = QStringLiteral("/later-native-pointer");
        require(!savedSourcePosition(olderEdit, digest).valid(),
                "A stale companion overrode a later legacy position");
        qputenv("KOBALT_WPE_RENDERER", launcher);
        reader = openAgain(path, record, firstSize);
        require(reader->usesWebKit() && reader->sourceLocation().href == target,
                "WPE did not reopen the saved chapter with a different viewport");
        {
            auto book = std::make_unique<ReadingBook>(std::move(reader), paths.bookState(identity),
                                                      paths, identity, digest, nullptr,
                                                      ReadingProgress{}, ReadingProgress{});
            require(!book->offerFinish(), "WPE offered completion near the beginning");
            require(book->session()->goToFraction(1), "WPE rejected end navigation");
            finished.exec();
            require(book->dictionaryChoice() == "fixture-a",
                    "WebKit did not restore its saved dictionary preference");
            require(book->offerFinish(), "WPE did not offer source-based completion");
            book->markFinished();
            book->suppressFinishPrompt();
            const auto accepted = book->session()->state().value("position").toString();
            bool saved = false;
            QEventLoop savedLoop;
            book->checkpointForClose([&](bool ok) {
                saved = ok;
                savedLoop.quit();
            });
            savedLoop.exec();
            const auto completed = storage::readBookState(paths, identity).object;
            require(saved && book->finishedHere() && !book->offerFinish()
                            && completed.value("finished_position").toString() == accepted
                            && completed.value("suppress_finish_prompt").toBool()
                            && completed.value("position") == legacy
                            && completed.value("future_engine_field")
                                    == record.value("future_engine_field"),
                    "WPE completion did not preserve local workflow or saved engine fields");
        }
        ReaderSession::drain([&] { finished.quit(); });
        finished.exec();
        qunsetenv("KOBALT_WPE_RENDERER");
        auto withLostLegacy = record;
        withLostLegacy["position"] = QStringLiteral("/body/DocFragment[9999]/p[99].4");
        require(rememberSourcePosition(withLostLegacy, savedLocation, digest,
                                       QStringLiteral("wpe")),
                "Could not bind the shared position to the stale legacy position");
        {
            QTemporaryDir deferredProfile;
            require(deferredProfile.isValid(), "Could not create the deferred-position profile");
            const storage::Paths deferredPaths{ deferredProfile.path() };
            auto unresolved = savedLocation;
            unresolved.path = { 65535 };
            auto deferredRecord = withLostLegacy;
            require(rememberSourcePosition(deferredRecord, unresolved, digest,
                                           QStringLiteral("wpe"))
                            && storage::writeBookState(deferredPaths, identity, deferredRecord),
                    "Could not seed a shared position outside Blaze's source tree");
            auto fallback = openAgain(path, deferredRecord, firstSize);
            require(!fallback->recoveredOpeningPosition()
                            && fallback->deferredOpeningSource() == unresolved,
                    "Blaze marked an unresolved companion for recovery");
            auto book = std::make_unique<ReadingBook>(
                    std::move(fallback), deferredPaths.bookState(identity), deferredPaths, identity,
                    digest, nullptr, ReadingProgress{}, ReadingProgress{});
            bool saved = false;
            QEventLoop savedLoop;
            book->checkpointForClose([&](bool ok) {
                saved = ok;
                savedLoop.quit();
            });
            savedLoop.exec();
            const auto afterClose = storage::readBookState(deferredPaths, identity).object;
            require(saved && savedSourcePosition(afterClose, digest) == unresolved,
                    "Closing a fallback view discarded its unresolved companion");
        }
        blaze = openAgain(path, withLostLegacy, firstSize);
        require(!blaze->usesWebKit() && blaze->sourceLocation().href == target
                        && !blaze->recoveredOpeningPosition(),
                "Blaze's legacy fallback displaced or marked a valid WPE position for replacement");
        require(blaze->goTo(bookmark), "Blaze rejected a WPE source bookmark");
        finished.exec();
        require(blaze->error().isEmpty() && blaze->sourceLocation().href == target,
                "Blaze could not resolve the WPE source bookmark");
        Location chapterTwo;
        chapterTwo.href = QStringLiteral("OEBPS/chapter2.xhtml");
        require(blaze->goTo(sourcePositionToken(chapterTwo, digest)),
                "Blaze rejected a typed second chapter");
        finished.exec();
        require(blaze->error().isEmpty() && blaze->sourceLocation().href == chapterTwo.href,
                "Blaze could not address another chapter by source location");
        {
            auto book = std::make_unique<ReadingBook>(std::move(blaze), paths.bookState(identity),
                                                      paths, identity, digest, nullptr,
                                                      ReadingProgress{}, ReadingProgress{});
            bool saved = false;
            QEventLoop savedLoop;
            book->checkpointForClose([&](bool ok) {
                saved = ok;
                savedLoop.quit();
            });
            savedLoop.exec();
            require(saved, "Blaze checkpoint with a shared location failed");
        }
        const auto fromBlaze = storage::readBookState(paths, identity).object;
        require(savedSourcePosition(fromBlaze, digest).href == chapterTwo.href
                        && !fromBlaze.value("position").toString().isEmpty(),
                "Blaze checkpoint lost its native or shared location");
        qputenv("KOBALT_WPE_RENDERER", launcher);
        reader = openAgain(path, fromBlaze, QSize(320, 240));
        require(reader->usesWebKit() && reader->sourceLocation().href == chapterTwo.href,
                "WPE could not switch from the saved Blaze location");
        reader.reset();
        ReaderSession::drain([&] { finished.quit(); });
        finished.exec();

        QTemporaryDir fixture;
        require(fixture.isValid()
                        && test::writeBook(fixture.path(), "songs.epub", test::songbook(15)),
                "Could not stage the EPUB navigation fixture");
        auto songs = openAgain(fixture.filePath("songs.epub"), {}, firstSize);
        require(songs->title() == "Large songbook" && songs->chapters().size() == 15
                        && songs->chapters()[10].title == "Song 11",
                "WPE did not read EPUB NCX chapter labels");
        require(songs->goToChapter(10), "WPE rejected an NCX fragment target");
        finished.exec();
        require(songs->error().isEmpty() && songs->page() > 0 && !songs->pageLinks().isEmpty(),
                "WPE did not land on the linked column");
        const auto returnAnchor = songs->state().value("position").toString();
        const auto link = songs->pageLinks().first().source;
        LinkDetails details;
        songs->linkDetails(link, [&](LinkDetails result) {
            details = result;
            finished.quit();
        });
        finished.exec();
        require(details.kind == LinkKind::Passage && songs->goTo(details.target),
                "WPE did not resolve an internal EPUB link");
        finished.exec();
        require(songs->error().isEmpty() && songs->goTo(returnAnchor),
                "WPE did not accept the return location");
        finished.exec();
        require(songs->error().isEmpty()
                        && songs->state().value("position").toString() == returnAnchor,
                "WPE did not return to the recorded source location");
        songs.reset();
        ReaderSession::drain([&] { finished.quit(); });
        finished.exec();

        auto files = test::linkBook();
        files["OEBPS/first.xhtml"].replace(
                "</body>",
                "<p><a href='#inline-note'>Inline reference</a>"
                "<a epub:type='noteref' href='second.xhtml#absent-note'>Missing note</a></p>"
                "<aside id='inline-note' role='doc-footnote'>Fish &lt; Chips</aside>"
                "<p>A rain<strong>bow</strong> appears.</p><p>漢字。</p></body>");
        files["OEBPS/second.xhtml"].replace("</body>",
                                            "<p>needle <em>through</em> markup</p></body>");
        require(test::writeBook(fixture.path(), "links.epub", files),
                "Could not stage the WPE footnote fixture");
        // This check queries every reference on the displayed page. Use the
        // supported shared font range rather than the retired probe's 18px default.
        auto links = openAgain(fixture.filePath("links.epub"), {}, QSize(800, 1200));
        links->editAppearance(appearance::Patch({ { "font_pixels", minimumFontPixels() } }));
        if (links->busy())
            finished.exec();
        require(links->error().isEmpty() && links->fontSize() == minimumFontPixels(),
                "Could not prepare the link fixture's supported typography");
        require(links->usesWebKit() && links->goToChapter(0),
                "WPE could not open the links chapter");
        finished.exec();
        const auto shown = links->pageLinks();
        const auto findLink = [&shown, &links](const QString &fragment) {
            for (const auto &link : shown)
                if (QUrl(link.source).fragment() == fragment)
                    return link;
            QStringList visible;
            for (const auto &link : shown)
                visible.append(QUrl(link.source).fragment());
            require(false,
                    qPrintable(QString("Reference %1 is not visible: font %2, page %3/%4, links %5")
                                       .arg(fragment)
                                       .arg(links->fontSize())
                                       .arg(links->page())
                                       .arg(links->pages())
                                       .arg(visible.join(','))));
            return PageLink{};
        };
        const auto detailsFor = [&](const QString &source) {
            LinkDetails result;
            links->linkDetails(source, [&](LinkDetails details) {
                result = std::move(details);
                finished.quit();
            });
            finished.exec();
            return result;
        };
        const auto note = findLink(QStringLiteral("short"));
        require(note.kind == LinkKind::Footnote && note.tappable("footnotes")
                        && !note.rectangles.isEmpty(),
                "WPE did not classify an explicit cross-chapter note");
        const auto reference = note.rectangles.first();
        const auto point = QPoint(reference.left() + 3, reference.center().y());
        WordSelection selected;
        QEventLoop queried;
        links->wordAt(point, [&](WordSelection word) {
            selected = std::move(word);
            QTimer::singleShot(0, &queried, &QEventLoop::quit);
        });
        queried.exec();
        const auto begin = sourcePositionFromToken(selected.start, links->sourceHash());
        const auto end = sourcePositionFromToken(selected.end, links->sourceHash());
        require(selected.text == "short" && !selected.rectangles.isEmpty()
                        && selected.rectangles.first().contains(point) && begin.valid()
                        && end.valid() && begin.href == links->sourceLocation().href
                        && end.href == begin.href
                        && end.offset - begin.offset == selected.text.size(),
                "WPE word query did not return visible geometry and counted source boundaries");
        TextRange wordContext;
        links->textRange(
                selected.start, selected.end,
                [&](TextRange value) {
                    wordContext = std::move(value);
                    queried.quit();
                },
                true);
        queried.exec();
        require(wordContext.text == selected.text && wordContext.context == "Read a short note."
                        && wordContext.start == selected.start,
                "WebKit dictionary context did not preserve its source passage");
        AnnotationPageEdges firstEdges;
        links->annotationPageEdges([&](AnnotationPageEdges value) {
            firstEdges = std::move(value);
            queried.quit();
        });
        queried.exec();
        require(!firstEdges.first.text.isEmpty() && !firstEdges.last.text.isEmpty()
                        && !firstEdges.first.rectangles.isEmpty()
                        && !firstEdges.last.rectangles.isEmpty(),
                "Reader session did not supply page-edge handles for WebKit");
        WordSelection lastWord;
        links->wordAt(QPoint(reference.right() - 3, reference.center().y()),
                      [&](WordSelection word) {
                          lastWord = std::move(word);
                          QTimer::singleShot(0, &queried, &QEventLoop::quit);
                      });
        queried.exec();
        require(lastWord.text == "note", "WPE did not hit the second word");
        TextRange selection;
        links->annotationRange(lastWord.start, lastWord.end, selected.start, selected.end,
                               [&](TextRange range) {
                                   selection = std::move(range);
                                   queried.quit();
                               });
        queried.exec();
        require(selection.text == "short note" && selection.start == selected.start
                        && selection.end == lastWord.end,
                "WPE lost a token when reversing a multiword selection");
        AnnotationGeometry selectionGeometry;
        links->annotationGeometry(selection.start, selection.end, [&](AnnotationGeometry geometry) {
            selectionGeometry = std::move(geometry);
            queried.quit();
        });
        queried.exec();
        require(!selectionGeometry.rectangles.isEmpty() && selectionGeometry.start.visible
                        && selectionGeometry.end.visible
                        && selectionGeometry.start.outward == QPoint(-1, 0)
                        && selectionGeometry.end.outward == QPoint(1, 0),
                "WPE did not return the visible selection endpoints");
        QTemporaryDir annotationRoot;
        const auto annotationIdentity = QStringLiteral("file:///webkit-annotations.epub");
        const auto highlightLayout = [] { return QStringLiteral("webkit-range"); };
        require(annotationRoot.isValid(), "Could not create isolated annotation storage");
        {
            HighlightSession annotations(*links, highlightLayout, annotationRoot.path(),
                                         annotationIdentity, links->sourceHash(), links->title());
            bool saved = false;
            annotations.save(selection.start, selection.end, {}, [&](bool accepted) {
                saved = accepted;
                queried.quit();
            });
            queried.exec();
            require(saved && annotations.highlights().size() == 1,
                    "WPE did not persist the multiword selection");
            const auto waitForWriter = [&] {
                if (!annotations.saving())
                    return;
                QTimer poll;
                QObject::connect(&poll, &QTimer::timeout, &queried, [&] {
                    if (!annotations.saving())
                        queried.quit();
                });
                poll.start(5);
                queried.exec();
            };
            waitForWriter();
            require(annotations.recolor(annotations.highlights().first().id, "pink"),
                    "WPE could not recolor the saved highlight");
            waitForWriter();
            bool overlap = true;
            annotations.save(lastWord.start, lastWord.end, {}, [&](bool accepted) {
                overlap = accepted;
                queried.quit();
            });
            queried.exec();
            require(!overlap && annotations.error() == "overlap",
                    "WPE allowed overlapping persistent highlights");
        }
        {
            HighlightSession reopened(*links, highlightLayout, annotationRoot.path(),
                                      annotationIdentity, links->sourceHash(), links->title());
            require(reopened.highlights().size() == 1
                            && reopened.highlights()[0].start == selection.start
                            && reopened.highlights()[0].end == selection.end
                            && reopened.highlights()[0].color == "pink",
                    "WPE did not restore the saved range from storage");
            ReaderMarkupRequest markup;
            markup.saved.append({ selection.start, selection.end, QStringLiteral("gray") });
            links->setMarkup(markup);
            bool drawn = false;
            links->captureMarkup([&](bool ready) {
                drawn = ready;
                queried.quit();
            });
            queried.exec();
            require(drawn && links->markup().imageKey == links->image().cacheKey()
                            && !links->markup().saved.first().rectangles.isEmpty(),
                    "WPE did not redraw the reopened highlight on its current frame");
            // The same stored source annotation must resolve in Blaze without
            // rewriting the saved endpoints or requiring a WebKit renderer.
            qunsetenv("KOBALT_WPE_RENDERER");
            auto other = openAgain(fixture.filePath("links.epub"), {}, QSize(800, 1200));
            qputenv("KOBALT_WPE_RENDERER", launcher);
            require(!other->usesWebKit() && other->goTo(selection.start),
                    "Blaze rejected the stored source annotation");
            finished.exec();
            TextRange translated;
            other->textRange(
                    selection.start, selection.end,
                    [&](TextRange range) {
                        translated = std::move(range);
                        queried.quit();
                    },
                    false);
            queried.exec();
            require(translated.text == selection.text,
                    "Blaze resolved a different excerpt for the shared source annotation");
            TextRange editableRange;
            other->annotationRange(selection.start, selection.end, [&](TextRange range) {
                editableRange = range;
                queried.quit();
            });
            queried.exec();
            require(editableRange.text == selection.text,
                    "Blaze could not prepare shared source endpoints for annotation editing");
            TextRange legacyExcerpt;
            links->textRange(
                    translated.start, translated.end,
                    [&](TextRange range) {
                        legacyExcerpt = range;
                        queried.quit();
                    },
                    false);
            queried.exec();
            require(legacyExcerpt.text == selection.text,
                    "WebKit did not resolve the Blaze annotation excerpt");
            AnnotationGeometry legacyGeometry;
            links->annotationGeometry(translated.start, translated.end,
                                      [&](AnnotationGeometry geometry) {
                                          legacyGeometry = geometry;
                                          queried.quit();
                                      });
            queried.exec();
            require(!legacyGeometry.rectangles.isEmpty(),
                    "WebKit did not draw the Blaze annotation geometry");
            QVector<int> legacyOverlap;
            links->intersectingRanges(
                    selection.start, selection.end,
                    { { translated.start, translated.end }, { "/invalid.0", "/invalid.9" } },
                    [&](QVector<int> ranges) {
                        legacyOverlap = ranges;
                        queried.quit();
                    });
            queried.exec();
            require(legacyOverlap == QVector<int>{ 0 },
                    "Shared overlap resolution lost the translated range or included an unresolved one");
            const auto sourceReturn = links->state().value("position").toString();
            require(links->goTo(translated.start), "WebKit rejected a legacy bookmark");
            while (links->busy())
                finished.exec();
            require(links->error().isEmpty()
                            && links->sourceLocation().href
                                    == sourcePositionFromToken(selection.start, links->sourceHash())
                                               .href,
                    "WebKit did not reach the translated legacy bookmark");
            require(links->goTo(sourceReturn), "Could not return from the legacy bookmark");
            while (links->busy())
                finished.exec();
            bool failedNavigation = false;
            links->navigationFailed = [&](QString error) {
                failedNavigation = !error.isEmpty();
                finished.quit();
            };
            require(links->goTo("/invalid.3"), "Could not validate an unresolved legacy bookmark");
            while (links->busy() || !failedNavigation)
                finished.exec();
            require(links->error().isEmpty()
                            && links->state().value("position").toString() == sourceReturn,
                    "Unresolved legacy navigation changed the confirmed reading position");
            links->navigationFailed = {};
            other->setMarkup(markup);
            drawn = false;
            other->captureMarkup([&](bool ready) {
                drawn = ready;
                queried.quit();
            });
            queried.exec();
            require(drawn && !other->markup().saved.isEmpty()
                            && !other->markup().saved.first().rectangles.isEmpty()
                            && reopened.highlights()[0].start == selection.start,
                    "Blaze lost the shared highlight geometry or rewrote its stored endpoint");
            auto foreign = sourcePositionFromToken(selection.start, links->sourceHash());
            TextRange rejected;
            other->textRange(
                    sourcePositionToken(foreign, "other-publication"), selection.end,
                    [&](TextRange range) {
                        rejected = range;
                        queried.quit();
                    },
                    false);
            queried.exec();
            require(rejected.text.isEmpty(),
                    "Blaze accepted an annotation from another fingerprint");
            const auto waitForEdit = [&] {
                if (!reopened.saving())
                    return;
                QTimer poll;
                QObject::connect(&poll, &QTimer::timeout, &queried, [&] {
                    if (!reopened.saving())
                        queried.quit();
                });
                poll.start(5);
                queried.exec();
            };
            const auto id = reopened.highlights().first().id;
            require(reopened.setNote(id, QStringLiteral("A local source note")),
                    "WebKit could not edit the saved highlight note");
            waitForEdit();
            require(reopened.remove(id), "WebKit could not delete the saved highlight");
            waitForEdit();
            require(reopened.highlights().isEmpty(),
                    "Deleted WebKit highlight remained in the active list");
        }
        const auto passage = findLink(QStringLiteral("destination"));
        require(passage.kind == LinkKind::Passage && !passage.tappable("footnotes")
                        && detailsFor(passage.source).kind == LinkKind::Passage,
                "WPE treated a regular passage as a note");
        const auto noteOrigin = links->state().value("position").toString();
        const auto shortNote = detailsFor(note.source);
        require(shortNote.kind == LinkKind::Footnote
                        && shortNote.html.contains(QString::fromUtf8("café &amp; tea"))
                        && shortNote.html.contains("</p><p>Second paragraph")
                        && shortNote.html.contains("<strong>short</strong>")
                        && links->state().value("position").toString() == noteOrigin,
                "WPE did not preview the cross-chapter note without moving");
        const auto inlineNote = findLink(QStringLiteral("inline-note"));
        require(inlineNote.kind == LinkKind::Footnote
                        && detailsFor(inlineNote.source).html == "<p>Fish &lt; Chips</p>",
                "WPE did not classify and escape a same-chapter note");
        const auto oversized = detailsFor(findLink(QStringLiteral("oversize")).source);
        const auto absent = detailsFor(findLink(QStringLiteral("absent-note")).source);
        require(oversized.kind == LinkKind::Passage && oversized.html.isEmpty()
                        && absent.kind == LinkKind::Passage && absent.html.isEmpty(),
                "WPE produced a popup for an oversized or missing note");
        require(std::none_of(shown.cbegin(), shown.cend(),
                             [](const PageLink &link) {
                                 return !link.source.startsWith("kobalt-epub:");
                             }),
                "WPE exposed an external or executable book link");
        bool stalePreview = false;
        links->linkDetails(note.source, [&](const LinkDetails &) { stalePreview = true; });
        require(links->goTo(shortNote.target), "WPE could not show the note in the book");
        finished.exec();
        require(!stalePreview && links->error().isEmpty()
                        && links->sourceLocation().href.endsWith("/foot notes.xhtml")
                        && links->goTo(noteOrigin),
                "WPE showed a stale note preview or missed its destination");
        finished.exec();
        require(links->error().isEmpty()
                        && links->state().value("position").toString() == noteOrigin,
                "WPE could not return to the note reference");
        const auto searchText = QStringLiteral("DESTINATION TEXT");
        int batches = 0;
        QVector<SearchHit> hits;
        links->search(searchText, [&](SearchBatch batch) {
            require(!batch.limited, "WPE stopped a valid whole-book search");
            hits += batch.hits;
            if (!batch.hits.isEmpty())
                ++batches;
            if (batch.done)
                finished.quit();
        });
        finished.exec();
        require(hits.size() == 40 && batches > 1
                        && links->state().value("position").toString() == noteOrigin,
                "WPE search missed a later chapter or changed the reading position");
        const auto hit = hits.last();
        const auto hitLocation = sourcePositionFromToken(hit.start, links->sourceHash());
        require(hit.page == -1 && hit.text == "destination text"
                        && hitLocation.href.endsWith("/second.xhtml") && links->goTo(hit.start),
                "WPE search lost the matched text or its source location");
        finished.exec();
        require(links->error().isEmpty() && links->sourceLocation().href == hitLocation.href,
                "WPE could not open the search result");
        require(links->bookPages() > links->pages() && links->bookPage() >= links->page(),
                "WPE did not publish its observed total after visiting the complete spine");
        require(links->bookPagesEstimated()
                        && (links->chapterPages() == 0 || links->chapterPagesEstimated())
                        && links->mainPages() == links->bookPages()
                        && links->sourceProgress().ready()
                        && links->mainPercent() == int(links->sourceProgress().value() * 100)
                        && !links->go(links->bookPage())
                        && !links->state().value("whole_book_ready").toBool(),
                "WebKit promoted extent observations to exact pagination or replaced source progress");
        QVector<QRect> match;
        links->rangeRects(hit.start, hit.end, [&](QVector<QRect> rects) {
            match = std::move(rects);
            QTimer::singleShot(0, &queried, &QEventLoop::quit);
        });
        queried.exec();
        require(!match.isEmpty() && QRect(QPoint(), links->image().size()).contains(match.first()),
                "WPE could not draw a visible search range");
        hits.clear();
        links->search(
                searchText,
                [&](SearchBatch batch) {
                    hits += batch.hits;
                    links->cancelSearch();
                    finished.quit();
                },
                SearchScope::Chapter);
        finished.exec();
        require(!hits.isEmpty() && hits.size() < 40,
                "WPE did not deliver a bounded chapter batch before cancellation");
        require(links->goToChapter(1), "WPE could not reset the page search boundary");
        finished.exec();
        require(links->hasPageSearchBoundary(), "WPE missed the last visible position");
        const auto scan = [&](const QString &query, SearchScope scope) {
            QVector<SearchHit> result;
            links->search(
                    query,
                    [&](SearchBatch batch) {
                        require(!batch.limited, "WPE did not resolve the page search boundary");
                        result += batch.hits;
                        if (batch.done)
                            finished.quit();
                    },
                    scope);
            finished.exec();
            return result;
        };
        const auto inlineMatch = scan("needle through markup", SearchScope::Book);
        require(inlineMatch.size() == 1 && inlineMatch.first().text == "needle through markup",
                "WPE could not search across inline EPUB markup");
        const auto before = scan(searchText, SearchScope::Before);
        const auto after = scan(searchText, SearchScope::After);
        require(!before.isEmpty() && !after.isEmpty() && before.size() + after.size() == 40
                        && before.last().start != after.first().start,
                "WPE search scopes did not partition the long chapter at the displayed page");
        const auto joinedWord = scan("rainbow", SearchScope::Book);
        require(joinedWord.size() == 1 && links->goTo(joinedWord.first().start),
                "Could not navigate to the inline dictionary fixture");
        finished.exec();
        QVector<QRect> inlineRects;
        links->rangeRects(joinedWord.first().start, joinedWord.first().end,
                          [&](QVector<QRect> value) {
                              inlineRects = std::move(value);
                              queried.quit();
                          });
        queried.exec();
        require(!inlineRects.isEmpty(), "Inline word had no displayed geometry");
        WordSelection inlineWord;
        links->wordAt(inlineRects.last().center(), [&](WordSelection value) {
            inlineWord = std::move(value);
            queried.quit();
        });
        queried.exec();
        require(inlineWord.text == "rainbow" && inlineWord.start == joinedWord.first().start
                        && inlineWord.end == joinedWord.first().end,
                "Dictionary word lookup did not join inline markup with stable source endpoints");
        const auto hanHit = scan(QString::fromUtf8("漢字"), SearchScope::Book);
        require(hanHit.size() == 1 && links->goTo(hanHit.first().start),
                "Could not navigate to the Han dictionary fixture");
        finished.exec();
        links->rangeRects(hanHit.first().start, hanHit.first().end, [&](QVector<QRect> value) {
            inlineRects = std::move(value);
            queried.quit();
        });
        queried.exec();
        require(!inlineRects.isEmpty(), "Han word had no displayed geometry");
        links->wordAt(inlineRects.first().center(), [&](WordSelection value) {
            inlineWord = std::move(value);
            queried.quit();
        });
        queried.exec();
        require(inlineWord.text == QString::fromUtf8("漢")
                        || inlineWord.text == QString::fromUtf8("字"),
                "WebKit dictionary lookup did not preserve individual Han selection");
        links->resize(QSize(540, 700));
        finished.exec();
        require(links->error().isEmpty() && links->bookPages() == 0 && !links->bookPagesEstimated()
                        && links->sourceProgress().ready()
                        && links->displayBookPosition({}).contains('~'),
                "WPE kept old viewport counts or lost independent source progress");
        links.reset();
        ReaderSession::drain([&] { finished.quit(); });
        finished.exec();
#ifdef KOBALT_WITH_WEBKIT
        qputenv("KOBALT_WPE_RENDERER", QFile::encodeName(recorder.fileName()));
        const auto descriptors = [] {
            return QDir("/proc/self/fd")
                    .entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot)
                    .size();
        };
        const auto initialDescriptors = descriptors();
        const auto longBook = fixture.filePath("long-book.epub");
        require(test::writeBook(fixture.path(), "long-book.epub", test::songbook(180)),
                "Could not stage the long WPE fixture");
        for (int open = 0; open < 3; ++open) {
            auto longReader = openAgain(longBook, {}, firstSize);
            const auto pid = rendererPid();
            require(longReader->chapters().size() == 180 && longReader->goToChapter(140),
                    "WPE could not navigate deep into a long book");
            finished.exec();
            const auto start = longReader->state().value("position");
            const auto pixels = longReader->image().copy();
            for (const int direction : { 1, -1 }) {
                for (int page = 0; page < 8; ++page) {
                    require(longReader->turn(direction), "WPE declined a long-book stress turn");
                    finished.exec();
                    require(longReader->error().isEmpty(), "WPE failed a long-book stress turn");
                }
            }
            require(longReader->state().value("position") == start && longReader->image() == pixels,
                    "Repeated WPE turns changed the restored page");
            longReader->previewAdjacentPage(1, thumbnailBounds, {}, [](QImage, bool) {
                require(false, "A WPE preview callback escaped session close");
            });
            longReader.reset();
            ReaderSession::drain([&] { finished.quit(); });
            finished.exec();
            require(::kill(pid, 0) == -1 && errno == ESRCH,
                    "The WPE renderer remained after the session drained");
        }
        require(descriptors() <= initialDescriptors, "WPE sessions leaked parent descriptors");

        qunsetenv("KOBALT_WPE_RENDERER");
        renderingMode::setOverride(1);
        auto chapterReader = openAgain(path, {}, firstSize);
        renderingMode::setOverride(-1);
        const auto initialPosition = chapterReader->state().value("position");
        const auto initialPage = chapterReader->image().copy();
        require(chapterReader->state().contains("book_fraction")
                        && chapterReader->sourceLocation().href != savedLocation.href,
                "Blaze did not start before the saved WPE chapter");
        auto missingLocation = savedLocation;
        missingLocation.path.append(1000);
        require(chapterReader->goTo(sourcePositionToken(missingLocation, digest)),
                "Blaze rejected the cross-chapter bookmark request");
        finished.exec();
        require(!chapterReader->error().isEmpty()
                        && chapterReader->state().value("position") == initialPosition
                        && chapterReader->image() == initialPage,
                "An unresolved WPE bookmark changed the active Blaze chapter");
        require(chapterReader->goTo(bookmark),
                "Blaze rejected the valid cross-chapter WPE bookmark request");
        finished.exec();
        require(chapterReader->error().isEmpty()
                        && chapterReader->sourceLocation().href == savedLocation.href,
                "Blaze could not restore a WPE bookmark in a different chapter window");
#endif
        ReaderSession::drain([&app] { app.quit(); });
    });
    return app.exec();
}

// Checks the reader session: opening failures, sync previews and imports, stale results, appearance progress, buffered turns, previews and non-linear pages.
int main(int argc, char **argv)
{
    if (argc == 3 && QByteArray(argv[1]) == "--webkit")
        return webKitReader(argc, argv);
    const int result = run(argc, argv);
    std::puts(
            "PASS: position comparison status, session typography, retained fresh access, preview lifetime, denied reopen, stale completion and application shutdown");
    return result;
}
