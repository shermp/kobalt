#include "book-wire.h"

#include <cstdio>

int main()
{
    spike::BookPage page;
    page.frame = { 1, 0, 600, 800, 0 };
    page.revision = { 1, 1, 1 };
    page.uri = "kobalt-epub://book-test/one.xhtml";
    page.href = "one.xhtml";
    for (unsigned flags = 0; flags < 16; ++flags) {
        page.appearance.normalizePageMargins = flags & 1;
        page.appearance.reduceChapterSpacing = flags & 2;
        page.appearance.normalizeTextColors = flags & 4;
        page.appearance.normalizeLightWeights = flags & 8;
        spike::BookPage decoded;
        auto wire = page.encode();
        if (!decoded.decode(wire) || decoded.appearance != page.appearance
            || decoded.uri != page.uri || decoded.href != page.href
            || decoded.language != page.language)
            return 1;
        wire[91] = char(flags | 16);
        if (decoded.decode(wire))
            return 1;
        const auto baseline = page.appearance;
        auto paint = baseline;
        paint.normalizeTextColors = !paint.normalizeTextColors;
        if (!baseline.sameLayout(paint) || baseline == paint)
            return 1;
        for (auto member : { &retained::Appearance::normalizePageMargins,
                             &retained::Appearance::reduceChapterSpacing,
                             &retained::Appearance::normalizeLightWeights }) {
            auto layout = baseline;
            layout.*member = !(layout.*member);
            if (baseline.sameLayout(layout))
                return 1;
        }
    }
    for (const auto fraction : { 0u, spike::sourceFractionScale / 2, spike::sourceFractionScale }) {
        page.seekFraction = true;
        page.sourceFraction = fraction;
        spike::BookPage decoded;
        if (!decoded.decode(page.encode()) || !decoded.seekFraction
            || decoded.sourceFraction != fraction)
            return 1;
    }
    page.restore = true;
    spike::BookPage invalid;
    if (invalid.decode(page.encode()))
        return 1;
    page.restore = false;
    page.sourceFraction = spike::sourceFractionScale + 1;
    if (invalid.decode(page.encode()))
        return 1;
    spike::BookFrame frame;
    frame.revision = page.revision;
    frame.columns = 2;
    frame.source = { true, 25, 100 };
    spike::BookFrame decoded;
    if (!decoded.decode(frame.encode(page.frame)) || !decoded.source.valid()
        || decoded.source.before != 25 || decoded.source.total != 100)
        return 1;
    for (const auto source :
         { retained::SourceExtent{ true, 101, 100 }, retained::SourceExtent{ false, 25, 100 },
           retained::SourceExtent{ true, 0, 0 } }) {
        frame.source = source;
        if (decoded.decode(frame.encode(page.frame)))
            return 1;
    }
    std::puts("Appearance, source percentage and source extent wire checks passed");
}
