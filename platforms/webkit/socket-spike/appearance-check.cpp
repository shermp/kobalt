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
    std::puts("Native normalization wire and layout/paint identity checks passed");
}
