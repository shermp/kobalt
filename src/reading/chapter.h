#pragma once
#include <QString>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <utility>

namespace kobalt {
// Total entries in a table of contents, including headings and nested rows.
constexpr int maximumChapterEntries = 10000;

// The platform supplies source locations; the engine resolves them without
// changing the reading position. Duplicate destinations remain separate rows.
struct ChapterTarget
{
    QString title, location;
    int depth = 0;
    qint64 words = 0;
};

struct ChapterLink
{
    QString title, position;
    int page = -1, depth = 0;
    qint64 words = 0;
    QString labelImage = {};

    bool operator==(const ChapterLink &other) const
    {
        return title == other.title && position == other.position && page == other.page
                && depth == other.depth && words == other.words && labelImage == other.labelImage;
    }

    bool operator!=(const ChapterLink &other) const { return !(*this == other); }
};

struct ChapterSelection
{
    int current = -1, next = -1, page = 0, pages = 0;

    bool operator==(const ChapterSelection &other) const
    {
        return current == other.current && next == other.next && page == other.page
                && pages == other.pages;
    }

    bool operator!=(const ChapterSelection &other) const { return !(*this == other); }
};

// Source text counts and their projected positions are estimates: publication
// styling can hide text. Negative fields remain unavailable independently.
struct SourceReadingStats
{
    qint64 volume = -1, main = -1, chapter = -1;
    qint64 volumeLeft = -1, mainLeft = -1, chapterLeft = -1;
    double before = -1;
    bool filtered = false;

    bool operator==(const SourceReadingStats &other) const
    {
        return volume == other.volume && main == other.main && chapter == other.chapter
                && volumeLeft == other.volumeLeft && mainLeft == other.mainLeft
                && chapterLeft == other.chapterLeft && before == other.before
                && filtered == other.filtered;
    }

    bool operator!=(const SourceReadingStats &other) const { return !(*this == other); }
};

// Layout-independent chapter starts on the whole-volume source scale. Missing
// destinations are -1; a producer publishes the map only after relevant starts
// resolve. These units describe relative source lengths, never pages or words.
struct ChapterSourceMap
{
    QVector<double> starts;
    double after = 0;

    bool operator==(const ChapterSourceMap &other) const
    {
        return starts == other.starts && after == other.after;
    }

    bool operator!=(const ChapterSourceMap &other) const { return !(*this == other); }
};

// Reuse the chart's relative-length input, as chapterPageLengths does below.
// The caller keeps word totals unavailable: these weights are source estimates.
inline QVector<ChapterLink> chapterSourceLengths(const QVector<ChapterLink> &contents,
                                                 const ChapterSourceMap &map)
{
    if (map.starts.size() != contents.size() || map.after <= 0 || map.after > 1)
        return {};
    QVector<int> order;
    for (int i = 0; i < contents.size(); ++i)
        if (map.starts[i] >= 0 && map.starts[i] <= map.after)
            order.append(i);
    std::stable_sort(order.begin(), order.end(),
                     [&](int a, int b) { return map.starts[a] < map.starts[b]; });
    QVector<ChapterLink> result;
    result.reserve(order.size());
    for (int i = 0; i < order.size(); ++i) {
        auto chapter = contents[order[i]];
        const double first = map.starts[order[i]];
        const double after = i + 1 < order.size() ? map.starts[order[i + 1]] : map.after;
        chapter.words = qint64(std::round(qMax(0.0, after - first) * 1000000000));
        chapter.page = -1;
        result.append(std::move(chapter));
    }
    return result;
}

// Chapter lengths in pages when the shared count is unavailable. A chapter
// runs to the next one that starts later. Shared-page chapters count one page. A chapter without a
// page keeps its place with no length, so selections still index the list.
inline QVector<ChapterLink> chapterPageLengths(QVector<ChapterLink> contents, int pages)
{
    bool any = false;
    // The nearest later entry with a greater page, even for unsorted lists.
    // A stack keeps shared-page TOCs linear instead of rescanning every suffix.
    QVector<int> later;
    for (int i = int(contents.size()) - 1; i >= 0; --i) {
        auto &chapter = contents[i];
        while (!later.isEmpty() && contents[later.last()].page <= chapter.page)
            later.removeLast();
        const int end = later.isEmpty() ? pages : contents[later.last()].page;
        later.append(i);
        chapter.words = 0;
        if (chapter.page < 0 || chapter.page >= pages)
            continue;
        chapter.words = qMax(1, end - chapter.page);
        any = true;
    }
    return any ? contents : QVector<ChapterLink>();
}
} // namespace kobalt
