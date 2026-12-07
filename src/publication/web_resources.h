#pragma once

#include "resource_cache.h"
#include "engine/types.h"
#include "location.h"
#include "spine_progress.h"
#include "reading/chapter.h"
#include <QImage>
#include <functional>

namespace kobalt {
class Publication;
class SourceLease;
class PageEstimateMeasurer;

// Worker-owned access to one admitted EPUB. The supplied cache must belong to
// the same opening and lease. The renderer never receives a filesystem path.
class WebResources
{
public:
    ~WebResources();
    static constexpr int maximumMainTextHints = 64;
    // Advisory source counting never fetches an oversized spine item.
    static constexpr qint64 maximumWordItemBytes = 512 * 1024;

    struct WordStep
    {
        bool complete = false;
        qint64 words = -1;
    };

    WordStep measureWordsStep(int item);

    struct Navigation
    {
        QVector<ChapterLink> chapters, printedPages, landmarks;
        QStringList mainStarts, mainEnds;
    };

    struct Resource
    {
        QByteArray bytes;
        QByteArray mediaType;
    };

    static std::unique_ptr<WebResources> open(const Publication &, std::shared_ptr<ResourceCache>,
                                              std::shared_ptr<SourceLease>, QString *error);

    const QByteArray &fingerprint() const { return fingerprint_; }

    const QStringList &spine() const { return spine_; }

    const QVector<bool> &linearSpineItems() const { return linearSpine_; }

    SpineProgress progressMap() const;

    QString navigation() const { return navigation_; }

    QString title() const { return title_; }

    QString author() const { return author_; }

    QString language() const { return language_; }

    bool hasEmbeddedFonts() const { return hasEmbeddedFonts_; }

    QVector<ChapterLink> chapters();
    Navigation navigationData();
    QImage coverImage(QSize maximumSize);
    QImage image(const QByteArray &encodedUrl);
    QString noteText(const QString &spineMember, const QString &fragment);
    QString noteHtml(const QString &spineMember, const QString &fragment);
    SearchBatch searchText(const QString &query, SearchCursor, int lastItem, SearchScope,
                           const Location &pageEnd, const std::function<bool()> &current);
    TextRange textRange(const QString &start, const QString &end, bool withContext);
    TextRange selectionRange(const QStringList &tokens);
    QPair<WordSelection, WordSelection> pageWords(const QString &start, const QString &end);
    QVector<int> intersectingRanges(const QString &start, const QString &end,
                                    const QVector<QPair<QString, QString>> &ranges);

    // Worker-only optional legacy resolver. Source tokens stay fingerprint-bound.
    void setPositionResolver(std::function<Location(const QString &)> resolver)
    {
        positionResolver_ = std::move(resolver);
    }

    Location positionLocation(const QString &token) const;
    int compareLocations(const Location &, const Location &, bool *valid);
    QByteArray url(const QString &member) const;
    Resource read(const QByteArray &encodedUrl);

private:
    WebResources() = default;
    std::function<Location(const QString &)> positionResolver_;

    struct Member
    {
        QString name;
        QByteArray media;
        qint64 size;
    };

    struct SearchSpan
    {
        int unit, counted;
        QVector<int> path;
        int offset;
    };

    struct SearchBlock
    {
        QString text;
        QVector<SearchSpan> spans;
        int counted = 0;
    };

    bool indexSearchItem(int item, const std::function<bool()> &current);
    int countedPosition(const Location &) const;
    QString sourceExcerpt(int begin, int end) const;

    Resource readMember(const Member &member);
    QString noteContent(const QString &, const QString &, bool markup);

    QByteArray origin_, fingerprint_, cover_;
    QStringList spine_;
    QVector<bool> linearSpine_;
    QString navigation_, ncx_, title_, author_, language_;
    QString packagePath_;
    QVector<QPair<QString, bool>> guide_;
    QMap<QByteArray, Member> members_;
    std::shared_ptr<ResourceCache> cache_;
    std::shared_ptr<SourceLease> lease_;
    qint64 servedBytes_ = 0;
    int requests_ = 0;
    bool hasEmbeddedFonts_ = false;
    bool epub3_ = false;
    int wordItem_ = -1;
    qint64 wordOffset_ = 0;
    std::unique_ptr<PageEstimateMeasurer> wordMeasurer_;
    int searchItem_ = -1;
    QVector<SearchBlock> searchBlocks_;
    QMap<QByteArray, QPair<int, int>> indexedElements_;
    QString indexedText_;
    QVector<QPair<int, int>> indexedHidden_;
};
} // namespace kobalt
