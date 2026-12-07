#pragma once

#include "render-wire.h"
#include "../retained/appearance.h"
#include "../retained/source-extent.h"

#include <vector>

namespace spike {
constexpr unsigned maxBookPath = 128;
constexpr unsigned maxBookHref = 1400;
constexpr unsigned maxFragmentBytes = 512;
constexpr unsigned maxBookLanguage = 128;
constexpr uint32_t sourceFractionScale = 1000000000;
constexpr unsigned maxResourceBytes = 8 * 1024 * 1024;
constexpr unsigned resourceChunk = 4000;
constexpr uint32_t lastColumn = UINT32_MAX;

inline bool validBookLanguage(const std::string &value)
{
    const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    if (value.empty() || value.size() > maxBookLanguage || !alpha(value.front()))
        return false;
    unsigned segment = 0;
    for (const auto c : value) {
        if (c == '-') {
            if (!segment)
                return false;
            segment = 0;
        } else if ((!alpha(c) && (c < '0' || c > '9')) || ++segment > 8)
            return false;
    }
    return segment != 0;
}

// A render command describes a position in the host's admitted spine. The
// render request ID names the frame, independently of document/layout changes.
struct BookAnchor
{
    std::vector<uint32_t> path;
    int offset = -1;
    bool after = true;

    void append(std::string &data) const
    {
        put(data, path.size(), 2);
        put(data, unsigned(offset + 1), 4);
        put(data, after, 1);
        for (const auto index : path)
            put(data, index, 4);
    }

    bool decode(const std::string &data, size_t start)
    {
        if (start > data.size() || data.size() - start < 7)
            return false;
        const auto *p = data.data() + start;
        const auto count = read(p, 2), encoded = read(p + 2, 4), affinity = read(p + 6, 1);
        if (count > maxBookPath || encoded > 2 * 1024 * 1024 + 1 || affinity > 1
            || data.size() - start != 7 + count * 4)
            return false;
        path.clear();
        for (unsigned i = 0; i < count; ++i) {
            const auto index = read(p + 7 + i * 4, 4);
            if (index > 2 * 1024 * 1024)
                return false;
            path.push_back(uint32_t(index));
        }
        offset = int(encoded) - 1;
        after = affinity != 0;
        return true;
    }
};

constexpr unsigned maxSourceMarkers = 16;

struct BookAnchors
{
    std::vector<BookAnchor> anchors;

    std::string encode() const
    {
        std::string data;
        put(data, anchors.size(), 1);
        for (const auto &anchor : anchors) {
            std::string encoded;
            anchor.append(encoded);
            put(data, encoded.size(), 2);
            data += encoded;
        }
        return data;
    }

    bool decode(const std::string &data)
    {
        if (data.empty())
            return false;
        const auto count = read(data.data(), 1);
        if (!count || count > maxSourceMarkers)
            return false;
        size_t offset = 1;
        anchors.clear();
        for (unsigned i = 0; i < count; ++i) {
            if (data.size() - offset < 2)
                return false;
            const auto size = read(data.data() + offset, 2);
            offset += 2;
            BookAnchor anchor;
            if (size > data.size() - offset || !anchor.decode(data.substr(offset, size), 0))
                return false;
            anchors.push_back(std::move(anchor));
            offset += size;
        }
        return offset == data.size();
    }
};

struct BookMarkers
{
    std::vector<std::string> fragments;

    std::string encode() const
    {
        std::string data;
        put(data, fragments.size(), 1);
        for (const auto &fragment : fragments) {
            put(data, fragment.size(), 2);
            data += fragment;
        }
        return data;
    }

    bool decode(const std::string &data)
    {
        if (data.empty())
            return false;
        const auto count = read(data.data(), 1);
        if (!count || count > maxSourceMarkers)
            return false;
        size_t offset = 1;
        fragments.clear();
        for (unsigned i = 0; i < count; ++i) {
            if (data.size() - offset < 2)
                return false;
            const auto size = read(data.data() + offset, 2);
            offset += 2;
            if (size > maxFragmentBytes || size > data.size() - offset)
                return false;
            auto fragment = data.substr(offset, size);
            if (fragment.find('\0') != std::string::npos)
                return false;
            fragments.push_back(std::move(fragment));
            offset += size;
        }
        return offset == data.size();
    }
};

struct BookSourceMarker
{
    BookAnchor anchor;
    retained::SourceExtent source;
};

struct BookMarkersReply
{
    std::vector<BookSourceMarker> markers;

    std::string encode() const
    {
        std::string data;
        put(data, markers.size(), 1);
        for (const auto &marker : markers) {
            put(data, marker.source.ready, 1);
            if (!marker.source.ready)
                continue;
            std::string anchor;
            marker.anchor.append(anchor);
            put(data, anchor.size(), 2);
            data += anchor;
            put(data, marker.source.before, 4);
            put(data, marker.source.total, 4);
        }
        return data;
    }

    bool decode(const std::string &data)
    {
        if (data.empty())
            return false;
        const auto count = read(data.data(), 1);
        if (!count || count > maxSourceMarkers)
            return false;
        size_t offset = 1;
        markers.clear();
        for (unsigned i = 0; i < count; ++i) {
            if (offset == data.size())
                return false;
            const auto ready = read(data.data() + offset++, 1);
            if (ready > 1)
                return false;
            BookSourceMarker marker;
            if (ready) {
                if (data.size() - offset < 2)
                    return false;
                const auto size = read(data.data() + offset, 2);
                offset += 2;
                if (data.size() - offset < 8 || size > data.size() - offset - 8
                    || !marker.anchor.decode(data.substr(offset, size), 0))
                    return false;
                offset += size;
                marker.source = { true, uint32_t(read(data.data() + offset, 4)),
                                  uint32_t(read(data.data() + offset + 4, 4)) };
                offset += 8;
                if (!marker.source.valid())
                    return false;
            }
            markers.push_back(std::move(marker));
        }
        return offset == data.size();
    }
};

struct BookPage
{
    FrameSpec frame;
    Revision revision;
    uint32_t column = 0;
    retained::Appearance appearance;
    std::string uri, href, fragment;
    std::string language = "en-US";
    bool restore = false, preview = false;
    bool seekFraction = false;
    uint32_t sourceFraction = 0;
    BookAnchor anchor;

    std::string encode() const
    {
        auto data = frame.encode() + revision.encode();
        put(data, column, 4);
        put(data, appearance.fontPixels, 4);
        put(data, appearance.columns, 1);
        put(data, appearance.gap, 2);
        put(data, appearance.lineSpacing, 2);
        put(data, appearance.fontFamily.size(), 2);
        for (const auto &family : appearance.genericFamilies)
            put(data, family.size(), 2);
        put(data, uri.size(), 2);
        put(data, href.size(), 2);
        put(data, fragment.size(), 2);
        put(data, unsigned(restore) | (unsigned(preview) << 1) | (unsigned(seekFraction) << 2), 1);
        put(data, appearance.fontWeight, 2);
        put(data, appearance.normalWeight, 2);
        put(data, appearance.opticalSize, 2);
        put(data, unsigned(appearance.alignment), 1);
        put(data, unsigned(appearance.paragraphSpacing + 1), 2);
        put(data, unsigned(appearance.paragraphIndent + 1), 2);
        put(data, appearance.wordSpacing, 1);
        put(data, unsigned(appearance.widowsOrphans), 1);
        put(data, unsigned(appearance.hyphenation), 1);
        put(data, appearance.darkMode, 1);
        put(data,
            unsigned(appearance.normalizePageMargins)
                    | (unsigned(appearance.reduceChapterSpacing) << 1)
                    | (unsigned(appearance.normalizeTextColors) << 2)
                    | (unsigned(appearance.normalizeLightWeights) << 3),
            1);
        put(data, language.size(), 2);
        put(data, sourceFraction, 4);
        data += appearance.fontFamily;
        for (const auto &family : appearance.genericFamilies)
            data += family;
        data += language;
        data += uri;
        data += href;
        data += fragment;
        if (restore)
            anchor.append(data);
        return data;
    }

    bool decode(const std::string &data)
    {
        constexpr unsigned header = 98;
        if (data.size() < header || !FrameSpec::decode(data, frame) || frame.color)
            return false;
        const auto *p = data.data();
        revision = Revision::decode(p + 24);
        column = uint32_t(read(p + 48, 4));
        appearance.fontPixels = uint32_t(read(p + 52, 4));
        appearance.columns = uint32_t(read(p + 56, 1));
        appearance.gap = uint32_t(read(p + 57, 2));
        appearance.lineSpacing = uint16_t(read(p + 59, 2));
        const auto fontSize = read(p + 61, 2);
        const std::array<uint64_t, 3> genericSizes{ read(p + 63, 2), read(p + 65, 2),
                                                    read(p + 67, 2) };
        auto namesSize = fontSize;
        for (const auto size : genericSizes) {
            if (!size || size > retained::Appearance::maxFontFamilyBytes)
                return false;
            namesSize += size;
        }
        const auto uriSize = read(p + 69, 2), hrefSize = read(p + 71, 2);
        const auto fragmentSize = read(p + 73, 2);
        const auto flag = read(p + 75, 1);
        appearance.fontWeight = uint16_t(read(p + 76, 2));
        appearance.normalWeight = uint16_t(read(p + 78, 2));
        appearance.opticalSize = uint16_t(read(p + 80, 2));
        appearance.alignment = retained::Alignment(read(p + 82, 1));
        const auto paragraphSpacing = read(p + 83, 2), paragraphIndent = read(p + 85, 2);
        if (paragraphSpacing > 201 || paragraphIndent > 301)
            return false;
        appearance.paragraphSpacing = int(paragraphSpacing) - 1;
        appearance.paragraphIndent = int(paragraphIndent) - 1;
        appearance.wordSpacing = uint8_t(read(p + 87, 1));
        appearance.widowsOrphans = retained::WidowsOrphans(read(p + 88, 1));
        appearance.hyphenation = retained::Hyphenation(read(p + 89, 1));
        const auto dark = read(p + 90, 1), normalization = read(p + 91, 1),
                   languageSize = read(p + 92, 2);
        if (dark > 1 || normalization > 15 || !languageSize || languageSize > maxBookLanguage)
            return false;
        appearance.darkMode = dark;
        appearance.normalizePageMargins = normalization & 1;
        appearance.reduceChapterSpacing = normalization & 2;
        appearance.normalizeTextColors = normalization & 4;
        appearance.normalizeLightWeights = normalization & 8;
        seekFraction = flag & 4;
        sourceFraction = uint32_t(read(p + 94, 4));
        if (sourceFraction > sourceFractionScale || (!seekFraction && sourceFraction)
            || (seekFraction && ((flag & 1) || fragmentSize)))
            return false;
        const auto end = header + namesSize + languageSize + uriSize + hrefSize + fragmentSize;
        if (!revision.document || !revision.layout || !revision.frame
            || fontSize > retained::Appearance::maxFontFamilyBytes
            || (column > 65535 && column != lastColumn) || !uriSize || uriSize > maxBookHref
            || !hrefSize || hrefSize > maxBookHref || fragmentSize > maxFragmentBytes || flag > 7
            || ((flag & 1) && fragmentSize) || end > data.size())
            return false;
        appearance.fontFamily = data.substr(header, fontSize);
        auto next = header + fontSize;
        for (size_t i = 0; i < genericSizes.size(); ++i) {
            appearance.genericFamilies[i] = data.substr(next, genericSizes[i]);
            next += genericSizes[i];
        }
        language = data.substr(next, languageSize);
        if (!validBookLanguage(language))
            return false;
        next += languageSize;
        if (!appearance.valid(frame.width))
            return false;
        uri = data.substr(next, uriSize);
        href = data.substr(next + uriSize, hrefSize);
        fragment = data.substr(next + uriSize + hrefSize, fragmentSize);
        if (uri.compare(0, 19, "kobalt-epub://book-") || uri.find('\0') != std::string::npos
            || href.find('\0') != std::string::npos || fragment.find('\0') != std::string::npos)
            return false;
        restore = (flag & 1) != 0;
        preview = (flag & 2) != 0;
        return restore ? anchor.decode(data, end) : end == data.size();
    }
};

struct BookLink
{
    std::string uri;
    unsigned x = 0, y = 0, width = 0, height = 0;
    bool note = false;

    static constexpr unsigned noteFlag = 0x8000;

    void append(std::string &output) const
    {
        put(output, uri.size() | (note ? noteFlag : 0), 2);
        put(output, x, 2);
        put(output, y, 2);
        put(output, width, 2);
        put(output, height, 2);
        output += uri;
    }

    bool decode(const std::string &data, size_t &offset)
    {
        if (offset > data.size() || data.size() - offset < 10)
            return false;
        const auto *p = data.data() + offset;
        const auto flags = read(p, 2);
        const auto size = flags & ~uint64_t(noteFlag);
        x = unsigned(read(p + 2, 2));
        y = unsigned(read(p + 4, 2));
        width = unsigned(read(p + 6, 2));
        height = unsigned(read(p + 8, 2));
        if (!size || size > 1800 || size > data.size() - offset - 10 || !width || !height
            || x + width > 2048 || y + height > 2048)
            return false;
        uri = data.substr(offset + 10, size);
        offset += 10 + size;
        note = (flags & noteFlag) != 0;
        return uri.find('\0') == std::string::npos;
    }
};

struct BookFrame
{
    Revision revision;
    uint32_t column = 0, columns = 0;
    unsigned precision = 2, restoration = 2;
    BookAnchor anchor;
    std::vector<BookLink> links = {};
    BookAnchor pageEnd = {};
    retained::SourceExtent source = {};
    std::vector<BookLink> images = {};

    std::string encode(const FrameSpec &frame) const
    {
        auto data = frame.reply(frame.width * 4 * frame.height) + revision.encode();
        put(data, column, 4);
        put(data, columns, 4);
        put(data, precision, 1);
        put(data, restoration, 1);
        put(data, source.ready, 1);
        put(data, source.before, 4);
        put(data, source.total, 4);
        anchor.append(data);
        pageEnd.append(data);
        const auto count = data.size();
        data.push_back(0);
        for (const auto &link : links) {
            if (data.size() + link.uri.size() + 10 > maxPayload - headerSize)
                break;
            link.append(data);
            ++data[count];
        }
        const auto imageCount = data.size();
        data.push_back(0);
        for (const auto &image : images) {
            if (image.uri.size() > 1800 || data[imageCount] == 24
                || data.size() + image.uri.size() + 10 > maxPayload - headerSize)
                break;
            image.append(data);
            ++data[imageCount];
        }
        return data;
    }

    bool decode(const std::string &data)
    {
        constexpr unsigned header = 79;
        if (data.size() < header + 8)
            return false;
        const auto *p = data.data();
        revision = Revision::decode(p + 36);
        column = uint32_t(read(p + 60, 4));
        columns = uint32_t(read(p + 64, 4));
        precision = unsigned(read(p + 68, 1));
        restoration = unsigned(read(p + 69, 1));
        const auto sourceReady = read(p + 70, 1);
        source = { bool(sourceReady), uint32_t(read(p + 71, 4)), uint32_t(read(p + 75, 4)) };
        if (sourceReady > 1 || (source.ready ? !source.valid() : (source.before || source.total)))
            return false;
        const auto end = header + 7 + 4 * read(p + header, 2);
        if (column >= columns || columns > 65536 || precision > 2 || restoration > 2
            || end + 7 >= data.size() || !anchor.decode(data.substr(0, end), header))
            return false;
        const auto boundary = end + 7 + 4 * read(p + end, 2);
        if (boundary >= data.size() || !pageEnd.decode(data.substr(end, boundary - end), 0))
            return false;
        const auto count = read(p + boundary, 1);
        if (count > 24)
            return false;
        size_t offset = boundary + 1;
        links.clear();
        for (unsigned i = 0; i < count; ++i) {
            BookLink link;
            if (!link.decode(data, offset))
                return false;
            links.push_back(std::move(link));
        }
        if (offset >= data.size())
            return false;
        const auto imageCount = read(data.data() + offset++, 1);
        if (imageCount > 24)
            return false;
        images.clear();
        for (unsigned i = 0; i < imageCount; ++i) {
            BookLink image;
            if (!image.decode(data, offset) || image.note)
                return false;
            images.push_back(std::move(image));
        }
        return offset == data.size();
    }
};

struct BookWord
{
    BookAnchor start, end;
    std::string text;
    unsigned x = 0, y = 0, width = 0, height = 0;

    std::string encode() const
    {
        std::string first, last, data;
        start.append(first);
        end.append(last);
        put(data, first.size(), 2);
        put(data, last.size(), 2);
        put(data, x, 2);
        put(data, y, 2);
        put(data, width, 2);
        put(data, height, 2);
        return data + first + last + text;
    }

    bool decode(const std::string &data)
    {
        constexpr size_t header = 12;
        if (data.size() < header)
            return false;
        const auto *p = data.data();
        const auto first = size_t(read(p, 2)), last = size_t(read(p + 2, 2));
        const auto endAt = header + first + last;
        x = unsigned(read(p + 4, 2));
        y = unsigned(read(p + 6, 2));
        width = unsigned(read(p + 8, 2));
        height = unsigned(read(p + 10, 2));
        if (endAt >= data.size() || data.size() - endAt > 1024 || !width || !height
            || x + width > 2048 || y + height > 2048 || !start.decode(data.substr(header, first), 0)
            || !end.decode(data.substr(header + first, last), 0) || start.offset < 0
            || end.offset < 0)
            return false;
        text = data.substr(endAt);
        return text.find('\0') == std::string::npos;
    }
};
} // namespace spike
