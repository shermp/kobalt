#include "check.h"
#include "publication/local_resources.h"
#include "publication/publication.h"
#include "publication/web_resources.h"
#include "publication/page_estimate.h"
#include "publication/source_position.h"
#include "render/page_content.h"
#ifdef KOBALT_WITH_WEBKIT
#  include "reading/opening_job.h"
#endif
#include "support/strings.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QUrl>
#include <QtEndian>

#include <thread>
#include <tuple>
#include <cmath>
#include <limits>

#include <zlib.h>

using namespace kobalt;

namespace {
void u16(QByteArray &bytes, quint16 value)
{
    value = qToLittleEndian(value);
    bytes.append(reinterpret_cast<const char *>(&value), 2);
}

void u32(QByteArray &bytes, quint32 value)
{
    value = qToLittleEndian(value);
    bytes.append(reinterpret_cast<const char *>(&value), 4);
}

QByteArray zip(const QMap<QString, QByteArray> &files, bool deflated = false, bool badCrc = false)
{
    QByteArray bytes, directory;
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        const auto name = it.key().toUtf8(), data = it.value();
        QByteArray packed = data;
        if (deflated) {
            z_stream stream{};
            require(deflateInit2(&stream, 1, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK,
                    "deflate init");
            packed.resize(compressBound(data.size()));
            stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.constData()));
            stream.avail_in = data.size();
            stream.next_out = reinterpret_cast<Bytef *>(packed.data());
            stream.avail_out = packed.size();
            require(deflate(&stream, Z_FINISH) == Z_STREAM_END, "deflate fixture");
            packed.resize(stream.total_out);
            deflateEnd(&stream);
        }
        const quint32 offset = bytes.size();
        const auto crc = crc32(0, reinterpret_cast<const Bytef *>(data.constData()), data.size())
                ^ (badCrc && it.key() == "data.bin" ? 1U : 0U);
        u32(bytes, 0x04034b50);
        u16(bytes, 20);
        u16(bytes, 0);
        u16(bytes, deflated ? 8 : 0);
        u32(bytes, 0);
        u32(bytes, crc);
        u32(bytes, packed.size());
        u32(bytes, data.size());
        u16(bytes, name.size());
        u16(bytes, 0);
        bytes += name;
        bytes += packed;
        u32(directory, 0x02014b50);
        u16(directory, 20);
        u16(directory, 20);
        u16(directory, 0);
        u16(directory, deflated ? 8 : 0);
        u32(directory, 0);
        u32(directory, crc);
        u32(directory, packed.size());
        u32(directory, data.size());
        u16(directory, name.size());
        u16(directory, 0);
        u16(directory, 0);
        u16(directory, 0);
        u16(directory, 0);
        u32(directory, 0);
        u32(directory, offset);
        directory += name;
    }
    const quint32 offset = bytes.size();
    bytes += directory;
    u32(bytes, 0x06054b50);
    u16(bytes, 0);
    u16(bytes, 0);
    u16(bytes, files.size());
    u16(bytes, files.size());
    u32(bytes, directory.size());
    u32(bytes, offset);
    u16(bytes, 0);
    return bytes;
}

void checkWebResources(const QString &fixture, const QString &scratch)
{
    auto checkBook = [](const QString &path) {
        QFile file(path);
        Publication publication;
        QString error;
        require(file.open(QIODevice::ReadOnly) && publication.inspect(file, &error),
                qPrintable(error));
        auto lease = std::make_shared<SourceLease>();
        auto cache = localResourceFactory(path, lease)(publication.sizes(), {}, {});
        auto resources = WebResources::open(publication, cache, lease, &error);
        require(resources && resources->fingerprint() == publication.fingerprint(),
                qPrintable(error));
        return std::make_tuple(std::move(resources), std::move(cache), std::move(lease));
    };

    auto [book, cache, lease] = checkBook(fixture);
    require(book->language().startsWith("en"),
            "The admitted publication lost its language metadata");
    require(book->spine().contains(QStringLiteral("OEBPS/chapter1.xhtml"))
                    && book->navigation() == QStringLiteral("OEBPS/nav.xhtml"),
            "Type Tester has incorrect manifest order or navigation");
    const auto metadataRequests = cache->statistics()["requests"].toInt();
    const auto metadataProgress = book->progressMap();
    require(metadataProgress.spineCount() == book->spine().size()
                    && cache->statistics()["requests"].toInt() == metadataRequests,
            "Progress metadata read or parsed publication content");
    const auto chapter = book->url("OEBPS/chapter1.xhtml");
    const int before = cache->statistics()["requests"].toInt();
    const auto reading = book->read(chapter);
    require(reading.mediaType == "application/xhtml+xml" && reading.bytes.contains("<p"),
            "Type Tester chapter did not load");
    require(book->read(chapter).bytes == reading.bytes
                    && cache->statistics()["requests"].toInt() == before + 1,
            "Scoped request extracted the same chapter twice");
    require(book->read(book->url("OEBPS/styles.css")).mediaType == "text/css"
                    && book->read(book->url("OEBPS/cover.png")).mediaType == "image/png",
            "Declared stylesheet or image did not load");
    const QSize coverBounds(120, 180);
    const auto cover = book->coverImage(coverBounds);
    require(!cover.isNull() && cover.width() <= coverBounds.width()
                    && cover.height() <= coverBounds.height(),
            "The admitted cover did not fit its requested bounds");
    const auto illustration = book->image(book->url("OEBPS/cover.png"));
    require(!illustration.isNull() && !imageContentId(illustration).isEmpty()
                    && imageContentId(illustration)
                            == imageContentId(book->image(book->url("OEBPS/cover.png")))
                    && book->image(QByteArray("file:///tmp/absent.png")).isNull()
                    && book->image(chapter).isNull(),
            "Illustration extraction did not retain an admitted resource identity");
    const auto expectedWords = measurePageEstimate(reading.bytes);
    WebResources::WordStep measured;
    int steps = 0;
    do {
        measured = book->measureWordsStep(book->spine().indexOf("OEBPS/chapter1.xhtml"));
        ++steps;
    } while (!measured.complete && steps < 1000);
    require(expectedWords.parsed && measured.complete && measured.words == expectedWords.words
                    && steps
                            == qMax(1,
                                    int((reading.bytes.size() + pageEstimatePart - 1)
                                        / pageEstimatePart)),
            "Source word measurement did not reuse the bounded shared text counter");
    const auto prefix = chapter.left(chapter.indexOf("/OEBPS/"));
    const auto requests = cache->statistics()["requests"].toInt();
    for (const auto &url :
         { QByteArray("https://example.org/OEBPS/chapter1.xhtml"),
           QByteArray("file:///OEBPS/chapter1.xhtml"), prefix + "/OEBPS/../OEBPS/chapter1.xhtml",
           prefix + "/OEBPS/%2e%2e/OEBPS/chapter1.xhtml", prefix + "/OEBPS%2Fchapter1.xhtml",
           prefix + "/META-INF/container.xml", prefix + "/OEBPS/toc.ncx", chapter + "?x",
           chapter + "#anchor" }) {
        require(book->read(url).bytes.isNull(), "Unauthorized URI was served");
    }
    auto [other, otherCache, otherLease] = checkBook(fixture);
    require(other->read(chapter).bytes.isNull()
                    && cache->statistics()["requests"].toInt() == requests,
            "Cross-opening URL or rejected resource reached the archive");
    lease->revoke();
    require(book->read(chapter).bytes.isNull() && book->coverImage(coverBounds).isNull(),
            "Revoked opening served cached publication bytes");

    QMap<QString, QByteArray> files{
        { "mimetype", "application/epub+zip" },
        { "META-INF/container.xml",
          "<container xmlns='urn:oasis:names:tc:opendocument:xmlns:container'><rootfiles>"
          "<rootfile full-path='OPS/book.opf' media-type='application/oebps-package+xml'/>"
          "</rootfiles></container>" },
        { "OPS/ch ap.xhtml",
          "<html xmlns='http://www.w3.org/1999/xhtml'><body>Test</body></html>" },
        { "OPS/spoof.png", "<html>not a bitmap</html>" },
        { "OPS/big.css", QByteArray(2 * 1024 * 1024 + 1, 'x') },
        { "OPS/font.woff2", QByteArray("wOF2fixture") },
        { "OPS/hidden.xhtml", "<html>undeclared</html>" },
    };
    const QByteArray opf =
            "<package xmlns='http://www.idpf.org/2007/opf'><manifest>"
            "<item id='c' href='ch%20ap.xhtml' media-type='application/xhtml+xml'/>"
            "<item id='i' href='spoof.png' media-type='image/png' properties='cover-image'/>"
            "<item id='s' href='big.css' media-type='text/css'/>"
            "<item id='f' href='font.woff2' media-type='font/woff2'/>"
            "<item id='m' href='wrong.png' media-type='text/css'/>"
            "</manifest><spine><itemref idref='c'/></spine></package>";
    files["OPS/wrong.png"] = "body{}";
    auto openSynthetic = [&](const QByteArray &package, bool expectedAdmission = true,
                             std::shared_ptr<SourceLease> resourceLease = {}) {
        files["OPS/book.opf"] = package;
        const auto bytes = zip(files, true);
        QFile file(scratch);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate)
                        && file.write(bytes) == bytes.size(),
                "write scoped EPUB");
        file.close();
        Publication publication;
        QString error;
        require(publication.inspect(bytes, &error) == expectedAdmission,
                "Unexpected ZIP admission");
        if (!resourceLease)
            resourceLease = std::make_shared<SourceLease>();
        return openLocalWebResources(scratch, std::move(resourceLease), &error);
    };
    {
        const auto original = files["OPS/ch ap.xhtml"];
        files["OPS/ch ap.xhtml"] = "<html xmlns='http://www.w3.org/1999/xhtml'><body><p>"
                + QByteArray("source words ").repeated(2500) + "</p></body></html>";
        auto words = openSynthetic(opf);
        require(bool(words), "Could not open stepped word fixture");
        auto step = words->measureWordsStep(0);
        require(!step.complete, "Source counting consumed an entire long document in one step");
        while (!step.complete)
            step = words->measureWordsStep(0);
        require(step.words == 5000,
                "Stepped source measurement split logical words at chunk boundaries");
        words.reset();
        files["OPS/ch ap.xhtml"] = QByteArray(WebResources::maximumWordItemBytes + 1, 'x');
        auto oversized = openSynthetic(opf);
        require(oversized && oversized->measureWordsStep(0).complete
                        && oversized->measureWordsStep(0).words == -1
                        && oversized->read(oversized->url("OPS/ch ap.xhtml")).bytes.size()
                                == WebResources::maximumWordItemBytes + 1,
                "Advisory source counting accepted an oversized item");
        oversized.reset();
        files["OPS/ch ap.xhtml"] = original;
    }
    {
        const auto original = files["OPS/ch ap.xhtml"];
        files["OPS/ch ap.xhtml"] =
                "<html xmlns='http://www.w3.org/1999/xhtml'><body>"
                "<p>Before sentence.</p><p>Alpha <em>café</em> ends here. Next sentence!</p>"
                "<script>Hidden context.</script><p>Last word.</p></body></html>";
        files["OPS/second.xhtml"] = "<html xmlns='http://www.w3.org/1999/xhtml'><body>"
                                    "<p>Other section.</p></body></html>";
        auto package = opf;
        package.replace(
                "</manifest>",
                "<item id='two' href='second.xhtml' media-type='application/xhtml+xml'/></manifest>");
        package.replace("</spine>", "<itemref idref='two'/></spine>");
        auto source = openSynthetic(package);
        require(bool(source), "Could not open source interaction fixture");
        const auto token = [&](const QString &href, QVector<int> path, int offset, bool after) {
            Location at;
            at.href = href;
            at.path = std::move(path);
            at.offset = offset;
            at.after = after;
            return sourcePositionToken(at, source->fingerprint());
        };
        const auto first = source->spine()[0], second = source->spine()[1];
        const auto word = source->textRange(token(first, { 1, 0 }, 0, true),
                                            token(first, { 1, 0 }, 4, false), true);
        require(word.text == QString::fromUtf8("café")
                        && word.context == QString::fromUtf8("Alpha café ends here."),
                qPrintable(QString("Sentence context lost inline text: %1 / %2")
                                   .arg(word.text, word.context)));
        const auto left = token(first, { 3 }, 0, true), leftEnd = token(first, { 3 }, 4, false);
        const auto right = token(second, { 0 }, 0, true), rightEnd = token(second, { 0 }, 5, false);
        const auto spanning = source->selectionRange({ right, rightEnd, left, leftEnd });
        require(spanning.start == left && spanning.end == rightEnd
                        && spanning.text == "Last word. Other" && !spanning.text.contains("Hidden"),
                "Cross-section selection did not retain source order and visible text");
        const auto overlaps = source->intersectingRanges(
                left, rightEnd,
                { { left, leftEnd },
                  { right, rightEnd },
                  { QStringLiteral("/legacy/anchor"), QStringLiteral("/legacy/end") } });
        require(overlaps == QVector<int>({ 0, 1 }),
                "Cross-section overlap handling lost valid highlights or changed an unresolved anchor");
        const auto edges =
                source->pageWords(token(first, { 1 }, 0, true), token(first, { 1 }, 18, false));
        require(edges.first.text == "Alpha" && edges.second.text == "here"
                        && !edges.first.start.isEmpty() && !edges.second.end.isEmpty(),
                qPrintable(QString("Visible word boundaries were not resolved: %1 / %2")
                                   .arg(edges.first.text, edges.second.text)));
        source.reset();
        files["OPS/ch ap.xhtml"] = original;
        files.remove("OPS/second.xhtml");
    }
    auto navigationOpf = opf;
    navigationOpf.replace("<package ", "<package version='3.0' ");
    navigationOpf.replace("</manifest>",
                          "<item id='nav' href='nav.xhtml' media-type='application/xhtml+xml' "
                          "properties='nav'/></manifest>");
    const QByteArray navigationHead = "<html xmlns='http://www.w3.org/1999/xhtml' "
                                      "xmlns:epub='http://www.idpf.org/2007/ops'><body>";
    const QByteArray contents =
            "<nav epub:type='toc supplementary'><ol><li><a href='ch%20ap.xhtml'>"
            "A <span>chapter</span></a></li></ol></nav>";
    files["OPS/nav.xhtml"] = navigationHead
            + "<nav epub:type='page-list'><ol><li><a href='ch%20ap.xhtml#p12'>12</a></li>"
              "<li><a href='ch%20ap.xhtml#roman'>iv</a></li>"
              "<li><a href='ch%20ap.xhtml#p-𐐀'>二</a></li>"
              "<li><a href='https://example.org/book'>External</a></li>"
              "<li><a href='hidden.xhtml#p'>Undeclared</a></li>"
              "<li><a href='nav.xhtml#p'>Outside spine</a></li>"
              "<li><a href='ch%20ap.xhtml?query'>Query</a></li>"
              "<li><a href='ch%20ap.xhtml#bad%zz'>Bad escape</a></li>"
              "<li><a href='ch%20ap.xhtml#"
            + QString(200, QChar(0x65e5)).toUtf8()
            + "'>Oversized UTF-8 fragment</a></li></ol></nav>" + contents
            + "<nav epub:type='landmarks'><ol><li><a epub:type='bodymatter' "
              "href='ch%20ap.xhtml#main'>Main text</a></li></ol></nav></body></html>";
    {
        auto navigation = openSynthetic(navigationOpf);
        require(bool(navigation), "Could not admit navigation fixture");
        const auto data = navigation->navigationData();
        require(data.chapters.size() == 1 && data.chapters.first().title == "A chapter"
                        && data.printedPages.size() == 3 && data.landmarks.size() == 1,
                "Navigation groups, tokenized types or unsafe-target filtering failed");
        const auto base = QString::fromLatin1(navigation->url("OPS/ch ap.xhtml"));
        require(data.printedPages[0].title == "12" && data.printedPages[0].position == base + "#p12"
                        && data.printedPages[1].title == "iv"
                        && data.printedPages[1].position == base + "#roman"
                        && data.printedPages[2].title == QString::fromUtf8("二")
                        && QUrl(data.printedPages[2].position).fragment(QUrl::FullyDecoded)
                                == QString::fromUtf8("p-𐐀")
                        && data.landmarks.first().position == base + "#main"
                        && data.mainStarts == QStringList({ base + "#main" })
                        && data.mainEnds.isEmpty() && data.printedPages[0].page == -1,
                "Publisher labels lost their source target or acquired layout page numbers");
#ifdef KOBALT_WITH_WEBKIT
        OpeningJob opening;
        opening.path = scratch;
        opening.lease = std::make_shared<SourceLease>();
        opening.factory = localResourceFactory(scratch, opening.lease);
        const auto output = runWebKitOpening(opening);
        require(output.outcome.ready() && output.frame.chapters.size() == 1
                        && output.frame.printedPages.size() == 3
                        && output.frame.landmarks.size() == 1
                        && output.webSource.mainStarts.size() == 1,
                "Native opening did not deliver admitted publisher navigation to the shared UI");
#endif
    }
    files["OPS/nav.xhtml"] = navigationHead
            + "<nav epub:type='landmarks'><ol>"
              "<li><a epub:type='bibliography backmatter' href='ch%20ap.xhtml#back'>Back</a></li>"
              "<li><a epub:type='bodymatter' href='ch%20ap.xhtml#body'></a></li>"
              "<li><a type='bodymatter' href='ch%20ap.xhtml#unprefixed'>Wrong type</a></li>"
              "<li><a xmlns:other='urn:other' other:type='bodymatter' "
              "href='ch%20ap.xhtml#wrong-namespace'>Wrong namespace</a></li>"
              "<li><a epub:type='bodymatter' href='https://example.org/book'>Remote</a></li>"
              "</ol></nav></body></html>";
    {
        auto navigation = openSynthetic(navigationOpf);
        const auto data = navigation->navigationData();
        const auto base = QString::fromLatin1(navigation->url("OPS/ch ap.xhtml"));
        require(data.mainStarts == QStringList({ base + "#body" })
                        && data.mainEnds == QStringList({ base + "#back" }),
                "Main-text hints lost namespace, unlabeled-target or admission rules");
    }
    files["OPS/nav.xhtml"] = navigationHead
            + "<nav epub:type='landmarks'><ol><li><a epub:type='bodymatter' "
              "href='ch%20ap.xhtml#body'>Body</a></li><broken";
    {
        auto navigation = openSynthetic(navigationOpf);
        const auto data = navigation->navigationData();
        require(data.mainStarts.isEmpty() && data.mainEnds.isEmpty(),
                "Malformed landmarks published partial main-text hints");
    }
    files["OPS/nav.xhtml"] = navigationHead + "<nav epub:type='landmarks'><ol>"
            + QByteArray("<li><a epub:type='bodymatter' href='ch%20ap.xhtml#body'>Body</a></li>")
                      .repeated(WebResources::maximumMainTextHints + 1)
            + "</ol></nav></body></html>";
    {
        auto navigation = openSynthetic(navigationOpf);
        const auto data = navigation->navigationData();
        require(data.mainStarts.isEmpty() && data.mainEnds.isEmpty(),
                "Excessive main-text hints produced a partial default range");
    }
    auto guideOpf = opf;
    guideOpf.replace("<package ", "<package version='2.0' ");
    guideOpf.replace("</package>",
                     "<guide><reference type='index' href='ch%20ap.xhtml#front'/>"
                     "<reference type='text' href='ch%20ap.xhtml#body'/>"
                     "<reference type='bibliography' href='ch%20ap.xhtml#back'/>"
                     "<reference type='cover' href='ch%20ap.xhtml#cover'/>"
                     "<reference type='text' href='https://example.org/book'/></guide></package>");
    {
        auto navigation = openSynthetic(guideOpf);
        const auto data = navigation->navigationData();
        const auto base = QString::fromLatin1(navigation->url("OPS/ch ap.xhtml"));
        require(data.mainStarts == QStringList({ base + "#body" })
                        && data.mainEnds == QStringList({ base + "#front", base + "#back" }),
                "EPUB 2 guide defaults were lost without a navigation document");
    }
    files["OPS/nav.xhtml"] = navigationHead + contents + "<broken";
    {
        auto navigation = openSynthetic(navigationOpf);
        const auto data = navigation->navigationData();
        require(data.chapters.size() == 1 && data.printedPages.isEmpty()
                        && data.landmarks.isEmpty(),
                "Malformed optional navigation discarded the completed table of contents");
    }
    files["OPS/nav.xhtml"] = navigationHead + contents + "<nav epub:type='page-list'><ol>"
            + QByteArray("<li><a href='ch%20ap.xhtml#p'>1</a></li>")
                      .repeated(maximumChapterEntries + 1)
            + "</ol></nav></body></html>";
    {
        auto resourceLease = std::make_shared<SourceLease>();
        auto navigation = openSynthetic(navigationOpf, true, resourceLease);
        require(navigation->navigationData().printedPages.size() == maximumChapterEntries,
                "Publisher navigation exceeded its bounded entry limit");
        resourceLease->revoke();
        const auto revoked = navigation->navigationData();
        require(revoked.chapters.isEmpty() && revoked.printedPages.isEmpty()
                        && revoked.landmarks.isEmpty(),
                "Revoked publication exposed navigation destinations");
    }
    auto ncxOpf = opf;
    ncxOpf.replace("</manifest>",
                   "<item id='ncx' href='toc.ncx' media-type='application/x-dtbncx+xml'/>"
                   "</manifest>");
    ncxOpf.replace("<spine>", "<spine toc='ncx'>");
    files["OPS/toc.ncx"] =
            "<ncx xmlns='http://www.daisy.org/z3986/2005/ncx/'><navMap><navPoint>"
            "<navLabel><text>NCX chapter</text></navLabel>"
            "<content src='ch%20ap.xhtml'/></navPoint></navMap><pageList>"
            "<pageTarget value='12'><navLabel><text>12</text></navLabel>"
            "<content src='ch%20ap.xhtml#p12'/></pageTarget>"
            "<pageTarget value='13'><content src='ch%20ap.xhtml#p13'/></pageTarget>"
            "<pageTarget value='4'><navLabel><text>iv</text></navLabel>"
            "<content src='ch%20ap.xhtml#roman'/></pageTarget>"
            "<pageTarget value='  '><content src='ch%20ap.xhtml#empty'/></pageTarget>"
            "</pageList></ncx>";
    {
        auto navigation = openSynthetic(ncxOpf);
        const auto data = navigation->navigationData();
        require(data.chapters.size() == 1 && data.chapters.first().title == "NCX chapter"
                        && data.printedPages.size() == 3 && data.printedPages[0].title == "12"
                        && data.printedPages[1].title == "13" && data.printedPages[2].title == "iv"
                        && data.landmarks.isEmpty(),
                "NCX page labels or numeric fallback were lost");
    }
    auto nonlinearOpf = opf;
    nonlinearOpf.replace(
            "</manifest>",
            "<item id='note' href='note.xhtml' media-type='application/xhtml+xml'/></manifest>");
    nonlinearOpf.replace("</spine>", "<itemref idref='note' linear='no'/></spine>");
    files["OPS/note.xhtml"] =
            "<html xmlns='http://www.w3.org/1999/xhtml'><body>Admitted note.</body></html>";
    {
        auto nonlinear = openSynthetic(nonlinearOpf);
        require(nonlinear && nonlinear->spine().size() == 2
                        && nonlinear->linearSpineItems() == QVector<bool>({ true, false }),
                "Nonlinear metadata changed admitted spine order");
        require(!nonlinear->read(nonlinear->url("OPS/note.xhtml")).bytes.isEmpty(),
                "Nonlinear content was removed from resource authority");
    }
    {
        auto resourceLease = std::make_shared<SourceLease>();
        auto source = openSynthetic(nonlinearOpf, true, resourceLease);
        const auto map = source->progressMap();
        const auto firstBytes = double(files.value("OPS/ch ap.xhtml").size());
        const auto totalBytes = firstBytes + files.value("OPS/note.xhtml").size();
        const auto measured = map.progress(0, 0.25, false);
        const LayoutGeneration sourceGeneration{ resourceLease->generation(), 0 };
        require(measured.state() == QueryState::ReadyEstimated
                        && measured.basis() == QueryBasis::Bytes
                        && measured.generation() == sourceGeneration
                        && std::abs(measured.value() - firstBytes / totalBytes * 0.25) < 1e-12,
                "Source progress lost its estimate basis or source generation");
        require(map.progress(0, 0.25, true).value() == 0.25 && !map.progress(1, 0.25, true).ready(),
                "Nonlinear source progress acquired a filtered index");
        const auto end = map.at(1, true);
        require(map.at(0, true).spineIndex == 0 && end.spineIndex == 0 && end.fraction == 1
                        && map.at(1, false).spineIndex == 1,
                "Source percentage endpoints crossed a filtered spine boundary");
        const auto target = map.at(0.75, false);
        require(target.valid()
                        && std::abs(map.progress(target.spineIndex, target.fraction, false).value()
                                    - 0.75)
                                < 1e-12
                        && map.at(std::nextafter(1.0, 0.0), false).valid(),
                "Source percentage mapping did not round-trip");
        for (const auto invalid : { -0.1, 1.1, std::numeric_limits<double>::infinity(),
                                    std::numeric_limits<double>::quiet_NaN() })
            require(!map.at(invalid, false).valid() && !map.progress(0, invalid, false).ready()
                            && !map.boundary(0, invalid, false).ready(),
                    "An invalid percentage reached the source flow");
        require(!map.progress(-1, 0.5, false).ready() && !map.progress(2, 0.5, false).ready(),
                "Source progress accepted an unadmitted spine index");
        resourceLease->revoke();
        require(!source->progressMap().valid(), "A revoked source exported new progress metadata");
    }
    {
        const SpineProgress leading({ 10, 30, 20 }, { false, true, false });
        require(leading.at(0, true).spineIndex == 1 && leading.at(1, true).spineIndex == 1
                        && leading.progress(1, 0.5, true).value() == 0.5,
                "Filtered source endpoints included a skipped head or tail");
        const SpineProgress repeated({ 20, 20 }, {});
        require(repeated.at(0.75, false).spineIndex == 1
                        && repeated.progress(0, 0, false).value() == 0
                        && repeated.progress(1, 0, false).value() == 0.5,
                "Spine occurrences collapsed in source progress");
        const SpineProgress hidden({ 20 }, { false });
        require(leading.boundary(0, 0.5, true).value() == 0
                        && leading.boundary(2, 0.5, true).value() == 1
                        && leading.boundary(3, 0, true).value() == 1
                        && !leading.boundary(3, 0.5, true).ready()
                        && !leading.boundary(4, 0, true).ready()
                        && !hidden.boundary(0, 0, true).ready(),
                "Source range boundaries lost skipped items or the exclusive spine end");
        require(hidden.valid() && !hidden.at(0.5, true).valid() && hidden.at(0.5, false).valid(),
                "An empty filtered flow invented a percentage destination");
        require(!SpineProgress().valid() && !SpineProgress({ -1 }, {}).valid()
                        && !SpineProgress({ std::numeric_limits<qint64>::max(), 1 }, {}).valid(),
                "Invalid source weights produced a usable flow");
    }
    auto scoped = openSynthetic(opf);
    require(scoped && scoped->linearSpineItems() == QVector<bool>({ true }),
            "A missing linear attribute must retain normal reading flow");
    require(scoped && !scoped->read(scoped->url("OPS/ch ap.xhtml")).bytes.isNull()
                    && scoped->read(scoped->url("OPS/font.woff2")).mediaType == "font/woff2",
            "Canonical escaped name or supported font failed");
    for (const auto *member : { "OPS/big.css", "OPS/wrong.png", "OPS/hidden.xhtml" }) {
        require(scoped->url(QString::fromLatin1(member)).isEmpty(),
                "Oversized, mistyped or unlisted member was authorized");
    }
    require(scoped->read(scoped->url("OPS/spoof.png")).bytes.isNull()
                    && scoped->coverImage(coverBounds).isNull(),
            "MIME signature mismatch was accepted");
    const auto pinnedChapter = scoped->url("OPS/ch ap.xhtml");
    auto rewritten = opf;
    require(bool(openSynthetic(rewritten)), "Replacement fixture did not open");
    require(scoped->read(pinnedChapter).bytes.isNull(),
            "Changed EPUB served cached resource bytes");
#ifdef KOBALT_WITH_WEBKIT
    const auto readerPath = scratch + ".link";
    const auto replacementPath = scratch + ".replacement";
    require(QFile::link(scratch, readerPath) && QFile::copy(scratch, replacementPath),
            "Could not prepare reader archive replacement");
    OpeningJob opening;
    opening.path = readerPath;
    opening.lease = std::make_shared<SourceLease>();
    opening.factory = localResourceFactory(readerPath, opening.lease);
    auto output = runWebKitOpening(opening);
    auto &resources = output.webSource.resources;
    require(output.outcome.ready() && resources, "Reader could not admit the EPUB");
    const auto readerChapter = resources->url("OPS/ch ap.xhtml");
    require(!resources->read(readerChapter).bytes.isEmpty(),
            "Reader could not load the admitted chapter");
    require(QFile::remove(readerPath) && QFile::link(replacementPath, readerPath),
            "Could not replace the reader archive path");
    require(resources->read(readerChapter).bytes.isNull(),
            "Reader opening served cached bytes after the admitted archive changed");
#endif
    files["OPS/legacy.png"] = other->read(other->url("OEBPS/cover.png")).bytes;
    auto legacyOpf = opf;
    legacyOpf.replace("<manifest>",
                      "<metadata><meta name='cover' content='i'/></metadata><manifest>");
    legacyOpf.replace("href='spoof.png' media-type='image/png' properties='cover-image'",
                      "href='legacy.png' media-type='image/png'");
    auto legacy = openSynthetic(legacyOpf);
    require(legacy && legacy->coverImage(coverBounds) == cover,
            "The declared EPUB 2 cover did not resolve through the admitted manifest");
    for (const auto *href : { "../../outside.xhtml", "%2e%2e/ch.xhtml", "dir%2fch.xhtml",
                              "https://example.org/a.xhtml", "//remote/a.xhtml" }) {
        auto invalid = opf;
        require(!openSynthetic(invalid.replace("ch%20ap.xhtml", href)),
                "Malformed or external manifest URL was admitted");
    }
    auto unknownSpine = opf;
    require(!openSynthetic(unknownSpine.replace("idref='c'", "idref='missing'")),
            "Missing spine member was admitted");
    files["META-INF/license.lcpl"] = "{}";
    require(!openSynthetic(opf, false), "Protected book opened through the web scope");
    files.remove("META-INF/license.lcpl");
    files["META-INF/encryption.xml"] = "<encryption><EncryptedData/></encryption>";
    require(!openSynthetic(opf, false), "Unsupported encryption metadata was admitted");
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory");
    require(argc == 2, "Expected the Type Tester EPUB path");
    checkWebResources(QString::fromLocal8Bit(argv[1]), directory.path() + "/scoped.epub");
    const auto path = directory.path() + "/book#part?name%20.kepub.epub";
    QMap<QString, QByteArray> files{ { "mimetype", "application/epub+zip" },
                                     { "META-INF/container.xml", "<container/>" },
                                     { "book.opf", "<package/>" },
                                     { "chapter.xhtml", "<html><body><p>Recoverable HTML" },
                                     { "empty.bin", {} },
                                     { "data.bin",
                                       QByteArray(3 * ResourceCache::blockBytes + 9, 'a') } };
    auto write = [&](bool compressed = false, bool badCrc = false) {
        QFile file(path);
        const auto bytes = zip(files, compressed, badCrc);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate)
                        && file.write(bytes) == bytes.size(),
                "write EPUB");
    };
    auto sizes = [&] {
        QMap<QString, qint64> result;
        for (auto it = files.cbegin(); it != files.cend(); ++it) {
            result[it.key()] = it.value().size();
        }
        return result;
    };
    auto rejected = std::make_shared<std::atomic_bool>(false);
    for (bool compressed : { false, true }) {
        write(compressed);
        auto source = native::openLocalPublication(path);
        require(source && source->active() && source->port() == 0,
                "Local publication created a network endpoint");
        auto lease = std::make_shared<SourceLease>();
        auto factory = source->resources(lease);
        std::thread worker([&] {
            auto cache = factory(sizes(), "sans-serif", rejected);
            require(cache->readBounded("data.bin", ResourceCache::budgetBytes) == files["data.bin"],
                    "Block read differs");
            const auto requests = cache->statistics()["requests"].toInt();
            require(cache->readBounded("data.bin", ResourceCache::budgetBytes) == files["data.bin"]
                            && cache->statistics()["requests"].toInt() == requests,
                    "Cached bytes were read again");
            require(cache->readBounded("chapter.xhtml", ResourceCache::budgetBytes)
                                    == files["chapter.xhtml"]
                            && !rejected->load(),
                    "Recoverable chapter HTML was rejected as package XML");
            require(cache->size("empty.bin") == 0, "Empty resource failed");
            lease->revoke();
            require(cache->readBounded("data.bin", ResourceCache::budgetBytes).isNull()
                            && cache->failure() == ResourceCache::Failure::Cancelled,
                    "Revocation allowed cached bytes to be read");
        });
        worker.join();
    }
    write();
    {
        auto lease = std::make_shared<SourceLease>();
        lease->cancel();
        auto cache = localResourceFactory(path, lease)(sizes(), {}, rejected);
        require(cache->size("data.bin") < 0
                        && cache->failure() == ResourceCache::Failure::Cancelled,
                "Cancelled opening read the archive");
    }
    {
        auto cache =
                localResourceFactory(path, std::make_shared<SourceLease>())(sizes(), {}, rejected);
        require(cache->readBounded("data.bin", 100).isNull()
                        && cache->failure() == ResourceCache::Failure::Limit,
                "Local reads bypassed inspection limits");
        require(cache->resumeAfterInspection()
                        && cache->size("data.bin") == files["data.bin"].size(),
                "A bounded inspection prevented a normal read");
        cache->releaseBytes();
        files["data.bin"].fill('b');
        write();
        require(cache->size("data.bin") < 0 && cache->failure() == ResourceCache::Failure::Changed
                        && !cache->resumeAfterInspection(),
                "Changed resource bytes were reused");
        auto renewed =
                localResourceFactory(path, std::make_shared<SourceLease>())(sizes(), {}, rejected);
        require(renewed->readBounded("data.bin", ResourceCache::budgetBytes) == files["data.bin"],
                "New lease kept old bytes");
    }
    for (bool compressed : { false, true }) {
        write(compressed, true);
        auto cache =
                localResourceFactory(path, std::make_shared<SourceLease>())(sizes(), {}, rejected);
        require(cache->size("data.bin") < 0 && cache->failure() == ResourceCache::Failure::Transfer,
                "Invalid resource CRC was accepted");
    }
    strings::showKeys(false);
    const auto xmlError = strings::get("error.publication_package_xml_is_invalid");
    require(xmlError != QStringLiteral("error.publication_package_xml_is_invalid"),
            "Malformed package XML has no display message");
    for (const auto &xml :
         { QByteArray(), QByteArray("<package>"), QByteArray("<package><broken></package>") }) {
        files["book.opf"] = xml;
        write();
        rejected->store(false);
        auto cache =
                localResourceFactory(path, std::make_shared<SourceLease>())(sizes(), {}, rejected);
        require(cache->size("book.opf") < 0 && rejected->load(),
                "Malformed package XML was accepted");
        require(cache->error() == xmlError, "Malformed package XML lost its display message");
    }
    files["book.opf"] = "<package/>";
    {
        QByteArray png = QByteArray::fromHex("89504e470d0a1a0a0000000d49484452");
        auto dimension = [&](quint32 value) {
            value = qToBigEndian(value);
            png.append(reinterpret_cast<const char *>(&value), 4);
        };
        dimension(64);
        dimension(80);
        png.resize(300 * 1024);
        files["image.png"] = png;
        write();
        auto cache =
                localResourceFactory(path, std::make_shared<SourceLease>())(sizes(), {}, rejected);
        require(cache->deferredImageSize("image.png") == QSize(64, 80)
                        && cache->statistics()["allocated_bytes"].toDouble() == 0,
                "Image dimension probe filled the source cache");
        const auto huge = qToBigEndian(quint32(8000));
        png.replace(16, 4, reinterpret_cast<const char *>(&huge), 4);
        png.replace(20, 4, reinterpret_cast<const char *>(&huge), 4);
        files["image.png"] = png;
        write();
        cache = localResourceFactory(path, std::make_shared<SourceLease>())(sizes(), {}, rejected);
        require(cache->readBounded("image.png", ResourceCache::budgetBytes).startsWith("<svg"),
                "Oversized bitmap escaped the pixel limit");
        auto oversized = sizes();
        oversized["image.png"] = ResourceCache::budgetBytes + 1;
        cache = localResourceFactory("/missing.epub",
                                     std::make_shared<SourceLease>())(oversized, {}, rejected);
        require(cache->readBounded("image.png", ResourceCache::budgetBytes).startsWith("<svg"),
                "Oversized image source was read instead of replaced");
    }
    files["META-INF/license.lcpl"] = "{}";
    write();
    require(!native::openLocalPublication(path), "Local backend accepted a protected publication");
    std::puts(
            "PASS: local worker reads, stored and deflated CRCs, cache reuse, limits, image probes, cancellation and revocation");
}
