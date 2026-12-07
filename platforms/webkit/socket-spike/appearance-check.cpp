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
    frame.images.push_back({ "kobalt-epub://book-1/cover.png", 2, 3, 100, 200, false });
    spike::BookFrame decoded;
    if (!decoded.decode(frame.encode(page.frame)) || !decoded.source.valid()
        || decoded.source.before != 25 || decoded.source.total != 100 || decoded.images.size() != 1
        || decoded.images[0].uri != frame.images[0].uri || decoded.images[0].width != 100)
        return 1;
    const auto imageFrame = frame.encode(page.frame);
    for (size_t size = 0; size < imageFrame.size(); ++size)
        if (decoded.decode(imageFrame.substr(0, size)))
            return 1;
    frame.images[0].note = true;
    if (decoded.decode(frame.encode(page.frame)))
        return 1;
    frame.images[0].note = false;
    for (const auto source :
         { retained::SourceExtent{ true, 101, 100 }, retained::SourceExtent{ false, 25, 100 },
           retained::SourceExtent{ true, 0, 0 } }) {
        frame.source = source;
        if (decoded.decode(frame.encode(page.frame)))
            return 1;
    }
    spike::BookMarkers request{ { "", "p12", "尾" } }, requestCopy;
    const auto requestBytes = request.encode();
    if (!requestCopy.decode(requestBytes) || requestCopy.fragments != request.fragments)
        return 1;
    for (size_t i = 0; i < requestBytes.size(); ++i)
        if (requestCopy.decode(requestBytes.substr(0, i)))
            return 1;
    if (requestCopy.decode(requestBytes + "x")
        || requestCopy.decode(spike::BookMarkers{ { std::string(513, 'x') } }.encode())
        || requestCopy.decode(spike::BookMarkers{ { std::string(1, '\0') } }.encode())
        || requestCopy.decode(spike::BookMarkers{ std::vector<std::string>(17) }.encode()))
        return 1;
    spike::BookMarkersReply reply, replyCopy;
    spike::BookAnchors anchors{ { { {}, -1, true }, { { 1, 2 }, 7, false } } }, anchorsCopy;
    const auto anchorBytes = anchors.encode();
    if (!anchorsCopy.decode(anchorBytes) || anchorsCopy.anchors.size() != 2
        || anchorsCopy.anchors[1].path != anchors.anchors[1].path
        || anchorsCopy.anchors[1].offset != 7 || anchorsCopy.anchors[1].after)
        return 1;
    for (size_t i = 0; i < anchorBytes.size(); ++i)
        if (anchorsCopy.decode(anchorBytes.substr(0, i)))
            return 1;
    if (anchorsCopy.decode(anchorBytes + "x") || anchorsCopy.decode(spike::BookAnchors{}.encode())
        || anchorsCopy.decode(spike::BookAnchors{ std::vector<spike::BookAnchor>(17) }.encode())
        || anchorsCopy.decode(spike::BookAnchors{ { { {}, -2, true } } }.encode())
        || anchorsCopy.decode(
                spike::BookAnchors{ { { { 2 * 1024 * 1024 + 1 }, -1, true } } }.encode()))
        return 1;
    anchors.anchors.assign(16, { std::vector<uint32_t>(128, 1), 2 * 1024 * 1024, true });
    if (anchors.encode().size() > spike::maxPayload || !anchorsCopy.decode(anchors.encode()))
        return 1;
    reply.markers = { { { { 1, 2 }, -1, true }, { true, 25, 100 } }, {} };
    const auto replyBytes = reply.encode();
    if (!replyCopy.decode(replyBytes) || replyCopy.markers.size() != 2
        || replyCopy.markers[0].anchor.path != reply.markers[0].anchor.path
        || replyCopy.markers[0].anchor.offset != -1 || replyCopy.markers[0].source.before != 25
        || replyCopy.markers[1].source.ready)
        return 1;
    for (size_t i = 0; i < replyBytes.size(); ++i)
        if (replyCopy.decode(replyBytes.substr(0, i)))
            return 1;
    auto invalidReply = replyBytes;
    invalidReply[1] = 2;
    if (replyCopy.decode(invalidReply) || replyCopy.decode(replyBytes + "x"))
        return 1;
    reply.markers[0].source.before = 101;
    if (replyCopy.decode(reply.encode()))
        return 1;
    reply.markers.assign(16, { { std::vector<uint32_t>(128, 1), -1, true }, { true, 0, 100 } });
    if (reply.encode().size() > spike::maxPayload || !replyCopy.decode(reply.encode()))
        return 1;
    std::puts("Appearance, source percentage, extent and marker wire checks passed");
}
