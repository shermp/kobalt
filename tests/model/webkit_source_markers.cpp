#include "check.h"
#include "engine/webkit/book_client.h"
#include "engine/engine_worker.h"
#include "publication/local_resources.h"
#include "publication/source_lease.h"
#include "support/qt_compat.h"
#include "book_fixtures.h"

#include <QGuiApplication>
#include <QTemporaryDir>
#include <QTimer>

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
    QByteArray body = "<html xmlns='http://www.w3.org/1999/xhtml'><head>"
                      "<title id='outside'>Outside the reading source</title></head><body>";
    for (int i = 0; i < 180; ++i)
        body += "<p id='p" + QByteArray::number(i)
                + "'>Ordinary source text 𐐀 with whitespace and punctuation.</p>";
    body += "<p id='tail'><span id='尾' style='display:none'></span>Endmarker</p></body></html>";
    files["one.xhtml"] = body;
    require(test::writeBook(fixture.path(), "markers.epub", files), "Could not write source EPUB");
    auto lease = std::make_shared<SourceLease>();
    webkit::Source source;
    source.lease = lease;
    QEventLoop admitted;
    qt::invoke(
            engineWorker(),
            [&] {
                QString error;
                source.resources =
                        openLocalWebResources(fixture.filePath("markers.epub"), lease, &error);
                require(bool(source.resources), qPrintable(error));
                source.spine = source.resources->spine();
                for (const auto &href : source.spine)
                    source.uris.append(source.resources->url(href));
                qt::invoke(&app, [&] { admitted.quit(); }, Qt::QueuedConnection);
            },
            Qt::QueuedConnection);
    admitted.exec();
    auto *client = new webkit::BookClient(QString::fromLocal8Bit(argv[1]), std::move(source),
                                          QSize(640, 800));
    quint64 layout = 0;
    const auto render = [&](QSize size, unsigned pixels) {
        QEventLoop loop;
        webkit::Page page;
        bool complete = false;
        retained::Appearance appearance;
        appearance.fontPixels = pixels;
        client->render(size, appearance, 0, ++layout, [&](webkit::Page value) {
            page = std::move(value);
            complete = true;
            loop.quit();
        });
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
    auto first = render(QSize(480, 640), 24);
    const auto original = first.image.copy();
    const QStringList fragments = { "",       "p0",     "p90", "tail", QString::fromUtf8("尾"),
                                    "absent", "outside" };
    const auto before = markers(fragments);
    require(before.size() == fragments.size() && before[0].source.valid()
                    && before[0].source.before == 0 && before[1].source.before == 0
                    && before[2].source.before > 0
                    && before[3].source.before > before[2].source.before && before[4].source.valid()
                    && before[4].anchor.valid()
                    && before[4].source.before == before[3].source.before && !before[5].source.ready
                    && !before[6].source.ready && before[4].source.total == before[0].source.total,
            "Publisher markers lost body, hidden, Unicode, outside-body or missing-ID semantics");
    QStringList oversized;
    for (int i = 0; i < 17; ++i)
        oversized.append(QStringLiteral("p0"));
    require(markers(oversized).isEmpty() && markers({ QString(513, 'x') }).isEmpty()
                    && markers({ QString(QChar(0)) }).isEmpty() && markers({}).isEmpty(),
            "Unbounded source-marker query was accepted");
    require(first.image == original, "Source query changed displayed pixels");
    first.image = {};
    auto reflow = render(QSize(620, 780), 32);
    const auto after = markers(fragments);
    require(after.size() == before.size(), "Source markers lost after reflow");
    for (int i = 0; i < before.size(); ++i)
        require(after[i].source.ready == before[i].source.ready
                        && after[i].source.before == before[i].source.before
                        && after[i].source.total == before[i].source.total
                        && after[i].anchor == before[i].anchor,
                "Source markers depended on layout geometry");
    reflow.image = {};
    bool staleCompleted = false;
    client->sourceMarkers({ "p90" }, [&](QVector<webkit::SourceMarker> stale) {
        require(stale.isEmpty(), "Source markers escaped their displayed revision");
        staleCompleted = true;
    });
    auto foreground = render(QSize(480, 640), 24);
    require(staleCompleted, "Foreground work did not complete the superseded marker query");
    require(foreground.image == original, "Marker query interfered with foreground reflow");
    foreground.image = {};
    client->close();
    QEventLoop drained;
    webkit::BookClient::drain([&] { drained.quit(); });
    drained.exec();
    qInfo("Native publisher source markers: bounded DOM resolution and reflow stability passed");
    QTimer::singleShot(0, &app, &QCoreApplication::quit);
    return app.exec();
}
