#include "engine/webkit/book_client.h"
#include "engine/engine_worker.h"
#include "publication/local_resources.h"
#include "publication/source_position.h"
#include "support/qt_compat.h"
#include "book_fixtures.h"
#include "check.h"
#include <QGuiApplication>
#include <QEventLoop>
#include <QPainter>
#include <QTemporaryDir>
#include <QTimer>
#include <QCryptographicHash>
#include <QDir>

using namespace kobalt;

namespace {
QByteArray pixels(const QImage &image)
{
    return QCryptographicHash::hash(
            QByteArray(reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes()),
            QCryptographicHash::Sha256);
}

QImage paint(const webkit::Page &page, bool dark = false, const AnnotationGeometry &highlight = {})
{
    constexpr int header = 32, footer = 24;
    QImage result(page.viewport.body.width(), page.viewport.body.height() + header + footer,
                  QImage::Format_RGB32);
    result.fill(dark ? Qt::black : Qt::white);
    const auto *before = page.image.constBits();
    QPainter painter(&result);
    painter.fillRect(0, 0, result.width(), header, Qt::blue);
    painter.fillRect(0, result.height() - footer, result.width(), footer, Qt::green);
    painter.translate(0, header);
    painter.setClipRect(QRect(QPoint(), page.viewport.body));
    // The leased pool image is painted directly into its body placement.
    painter.drawImage(page.viewport.content.topLeft(), page.image);
    if (dark) {
        painter.setCompositionMode(QPainter::CompositionMode_Difference);
        painter.fillRect(page.viewport.content, Qt::white);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    }
    for (const auto &rect : highlight.rectangles)
        painter.fillRect(rect, QColor(255, 0, 0, 100));
    painter.end();
    require(page.image.constBits() == before, "Painting detached/copied the shared snapshot");
    require(result.pixelColor(0, 0) == QColor(Qt::blue)
                    && result.pixelColor(0, result.height() - 1) == QColor(Qt::green),
            "Body paint damaged the header/footer");
    require(result.pixelColor(1, header + 1) == QColor(dark ? Qt::black : Qt::white),
            "Outer margin did not use the host page background");
    return result;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    require(argc == 3, "Pass renderer and evidence directory");
    QTimer::singleShot(90000, &app, [] { require(false, "Margin host timed out"); });
    QTemporaryDir fixture;
    auto files = test::lookupBook();
    QByteArray body = "<html xmlns='http://www.w3.org/1999/xhtml'><head><style>"
                      "body { margin: 91px; padding: 83px; } p { margin: 0; line-height: 28px; }"
                      "</style></head><body>";
    for (int i = 0; i < 180; ++i)
        body += "<p id='p" + QByteArray::number(i)
                + "'><a href='#tail'>Anchorword</a> flows through source positions and page margins.</p>";
    body += "<p id='tail'>Endmarker</p></body></html>";
    files["one.xhtml"] = body;
    require(test::writeBook(fixture.path(), "margins.epub", files), "Could not write margin EPUB");
    auto lease = std::make_shared<SourceLease>();
    webkit::Source source;
    source.lease = lease;
    QEventLoop admitted;
    qt::invoke(
            engineWorker(),
            [&] {
                QString error;
                source.resources =
                        openLocalWebResources(fixture.filePath("margins.epub"), lease, &error);
                require(bool(source.resources), qPrintable(error));
                source.spine = source.resources->spine();
                for (const auto &href : source.spine)
                    source.uris.append(source.resources->url(href));
                qt::invoke(&app, [&] { admitted.quit(); }, Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
    admitted.exec();
    auto *client = new webkit::BookClient(QString::fromLocal8Bit(argv[1]), source, QSize(640, 720));
    const QString spineHref = source.spine.first();
    source = {};
    quint64 layout = 1;
    auto render = [&](QSize bodySize, QMargins margins, bool preview = false, int direction = 0,
                      const Location &target = Location()) {
        QEventLoop loop;
        bool complete = false;
        webkit::Page page;
        client->render(
                bodySize, 24, direction, layout,
                [&](webkit::Page result) {
                    page = std::move(result);
                    complete = true;
                    loop.quit();
                },
                target, {}, preview, margins);
        if (!complete)
            loop.exec();
        require(!page.image.isNull(), qPrintable(page.error));
        require(page.viewport.body == bodySize && page.image.size() == page.viewport.content.size(),
                "Body and snapshot dimensions were confused");
        if (!preview)
            client->accept(page);
        return page;
    };
    auto word = [&](QPoint point) {
        QEventLoop loop;
        bool complete = false;
        WordSelection selected;
        client->wordAt(point, [&](WordSelection value) {
            selected = std::move(value);
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return selected;
    };
    auto range = [&](const WordSelection &selected) {
        QEventLoop loop;
        AnnotationGeometry geometry;
        bool complete = false;
        client->rangeGeometry(selected.start, selected.end, [&](AnnotationGeometry value) {
            geometry = std::move(value);
            complete = true;
            loop.quit();
        });
        if (!complete)
            loop.exec();
        return geometry;
    };
    const QSize bodySize(480, 640);
    const QMargins margins(43, 17, 29, 31);
    auto first = render(bodySize, margins);
    require(!first.links.isEmpty(), "No visible link targets");
    const auto link = first.links.first().rectangles.first();
    require(first.viewport.content.contains(link) && link.left() == margins.left(),
            "Link geometry was not translated at the boundary or publisher margins escaped normalization");
    const auto selected = word(link.center());
    require(selected.text == QStringLiteral("Anchorword") && !selected.rectangles.isEmpty(),
            "Translated word hit did not reach the snapshot text");
    require(word(QPoint(2, 2)).text.isEmpty(), "Outer margin became a hit target");
    const auto geometry = range(selected);
    require(!geometry.rectangles.isEmpty() && geometry.start.visible && geometry.end.visible
                    && first.viewport.content.contains(geometry.start.first)
                    && first.viewport.content.contains(geometry.end.first),
            "Selection/highlight geometry or endpoints were not translated");
    const auto confirmed = pixels(first.image);
    const auto originalAnchor = first.anchor;
    const auto scene = paint(first);
    const auto dark = paint(first, true);
    const auto marked = paint(first, false, geometry);
    require(marked != scene && dark != scene, "Highlights or dark paint were lost");
    require(QDir().mkpath(QString::fromLocal8Bit(argv[2])), "Missing evidence directory");
    require(scene.save(QString::fromLocal8Bit(argv[2]) + "/light.png")
                    && dark.save(QString::fromLocal8Bit(argv[2]) + "/dark.png")
                    && marked.save(QString::fromLocal8Bit(argv[2]) + "/highlight.png"),
            "Could not save compositor evidence");
    // Equal content dimensions must produce the same borrowed pixels.
    ++layout;
    auto plain = render(first.image.size(), {});
    require(pixels(plain.image) == confirmed, "Viewport margins changed equivalent WebKit content");
    require(!plain.links.isEmpty() && plain.links.first().rectangles.first().left() == 0
                    && word(plain.links.first().rectangles.first().center()).start
                            == selected.start,
            "Zero-margin client behavior regressed");
    plain.image = {};
    first.image = {};
    ++layout;
    first = render(bodySize, margins);
    require(first.anchor == originalAnchor, "Margin round trip changed the first source anchor");
    // Preview different dimensions; live queries must use the confirmed placement after rollback.
    ++layout;
    auto preview = render(QSize(520, 680), QMargins(61, 37, 41, 53), true, 1);
    require(pixels(first.image) == confirmed && word(link.center()).start == selected.start,
            "Preview changed the confirmed image, placement or live hit testing");
    preview.image = {};
    // Asymmetric placement of equal content is a host offset, without a reflow.
    ++layout;
    auto shifted = render(bodySize, QMargins(29, 31, 43, 17));
    require(pixels(shifted.image) == confirmed, "Equal-sized asymmetric margins changed content");
    const auto shiftedWord = word(shifted.links.first().rectangles.first().center());
    require(shiftedWord.start == selected.start, "Asymmetric margins changed source identity");
    const auto shiftedScene = paint(shifted);
    const QRegion damage = QRegion(first.viewport.content.translated(0, 32))
            | QRegion(shifted.viewport.content.translated(0, 32));
    for (int y = 0; y < scene.height(); ++y)
        for (int x = 0; x < scene.width(); ++x)
            require(damage.contains(QPoint(x, y)) || scene.pixel(x, y) == shiftedScene.pixel(x, y),
                    "Margin repositioning damaged pixels outside the old/new content union");
    first.image = {};
    shifted.image = {};
    // Preserve a visible interior source range across a genuine margin reflow.
    auto interior = render(bodySize, margins, false, 2);
    require(!interior.links.isEmpty(), "Interior page has no source marker");
    const auto interiorWord = word(interior.links.first().rectangles.first().center());
    interior.image = {};
    ++layout;
    auto reflow = render(bodySize, QMargins(61, 37, 41, 53));
    const auto restored = range(interiorWord);
    require(!restored.rectangles.isEmpty(),
            "Margin reflow lost the previously visible source word");
    for (const auto &rect : restored.rectangles)
        require(reflow.viewport.content.contains(rect),
                "Reflow geometry escaped the content rectangle");
    reflow.image = {};
    // Final-page alignment still uses the existing retained bridge and padding.
    Location end;
    end.href = spineHref;
    end.path = { 180 };
    end.offset = 0;
    auto last = render(bodySize, margins, false, 0, end);
    require(last.pages.chapterPage.value() + 1 == last.pages.chapterPages.value(),
            "End source did not align the final page");
    last.image = {};
    bool invalid = false;
    client->render(
            bodySize, 24, 0, ++layout,
            [&](webkit::Page page) { invalid = page.image.isNull() && !page.error.isEmpty(); }, {},
            {}, false, QMargins(480, 0, 1, 0));
    require(invalid, "Invalid margins were accepted");
    client->close();
    QEventLoop drained;
    webkit::BookClient::drain([&] { drained.quit(); });
    drained.exec();
    qInfo("PAG3.2 host margins: shared pixels, offsets, links, selection, source reflow, previews, backgrounds and damage passed");
    QTimer::singleShot(0, &app, &QCoreApplication::quit);
    return app.exec();
}
