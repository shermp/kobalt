#pragma once
#include <cstdint>
#include <array>
#include <string>

namespace retained {
enum class Alignment : uint8_t { Publisher, Left, Justify, Center, Right };
enum class WidowsOrphans : uint8_t { Publisher, Avoid, Allow };
enum class Hyphenation : uint8_t { Publisher, Off, On };

// Complete renderer-supported appearance, independent of Qt and GUI settings.
// Outer margins are conveyed by the content viewport's dimensions.
struct Appearance
{
    static constexpr unsigned maxFontFamilyBytes = 2048;
    uint32_t fontPixels = 18, columns = 1, gap = 0;
    // Zero retains publisher spacing; the reader uses its resolved 100–300% value.
    uint16_t lineSpacing = 0;
    // Empty selects publisher fonts. Nonempty names are bounded UTF-8 strings.
    std::string fontFamily = {};
    // Concrete native defaults for standalone callers; the host resolves its
    // shared generic-family preferences against the publication and catalog.
    std::array<std::string, 3> genericFamilies{ "Noto Serif", "IBM Plex Sans", "IBM Plex Mono" };
    // Zero leaves publisher axis selection intact. Weight uses native CSS's
    // range; normalWeight identifies heavier low-level publisher variations.
    uint16_t fontWeight = 0, normalWeight = 0, opticalSize = 0;
    Alignment alignment = Alignment::Publisher;
    int16_t paragraphSpacing = -1, paragraphIndent = -1;
    uint8_t wordSpacing = 100;
    WidowsOrphans widowsOrphans = WidowsOrphans::Publisher;
    Hyphenation hyphenation = Hyphenation::Publisher;
    bool darkMode = false;
    bool normalizePageMargins = true, reduceChapterSpacing = false;
    bool normalizeTextColors = false, normalizeLightWeights = false;

    static bool validFontFamily(const std::string &name)
    {
        if (name.size() > maxFontFamilyBytes)
            return false;
        for (size_t i = 0; i < name.size();) {
            const auto first = uint8_t(name[i++]);
            if (first < 0x80) {
                if (first < 0x20 || first == 0x7f)
                    return false;
                continue;
            }
            unsigned count;
            uint32_t point, minimum;
            if (first >= 0xc2 && first <= 0xdf) {
                count = 1;
                point = first & 0x1f;
                minimum = 0x80;
            } else if (first >= 0xe0 && first <= 0xef) {
                count = 2;
                point = first & 0x0f;
                minimum = 0x800;
            } else if (first >= 0xf0 && first <= 0xf4) {
                count = 3;
                point = first & 0x07;
                minimum = 0x10000;
            } else {
                return false;
            }
            if (count > name.size() - i)
                return false;
            while (count--) {
                const auto next = uint8_t(name[i++]);
                if (next < 0x80 || next > 0xbf)
                    return false;
                point = (point << 6) | (next & 0x3f);
            }
            if (point < minimum || point < 0xa0 || point > 0x10ffff
                || (point >= 0xd800 && point <= 0xdfff))
                return false;
        }
        return true;
    }

    bool valid(uint32_t width) const
    {
        for (const auto &family : genericFamilies)
            if (family.empty() || !validFontFamily(family))
                return false;
        // The host applies the shared physical size range at its screen density.
        return fontPixels >= 1 && fontPixels <= 1024 && columns >= 1 && columns <= 2 && gap <= 3072
                && (columns == 2 || gap == 0) && gap < width && width - gap >= columns
                && (lineSpacing == 0 || (lineSpacing >= 100 && lineSpacing <= 300))
                && validFontFamily(fontFamily) && fontWeight <= 1000 && normalWeight <= 1000
                && (bool(fontWeight) == bool(normalWeight))
                && ((!fontWeight && !opticalSize) || !fontFamily.empty())
                && alignment <= Alignment::Right && paragraphSpacing >= -1
                && paragraphSpacing <= 200 && paragraphIndent >= -1 && paragraphIndent <= 300
                && (wordSpacing == 80 || wordSpacing == 100 || wordSpacing == 120)
                && widowsOrphans <= WidowsOrphans::Allow && hyphenation <= Hyphenation::On;
    }

    bool sameLayout(const Appearance &other) const
    {
        return fontPixels == other.fontPixels && columns == other.columns && gap == other.gap
                && lineSpacing == other.lineSpacing && fontFamily == other.fontFamily
                && genericFamilies == other.genericFamilies && fontWeight == other.fontWeight
                && normalWeight == other.normalWeight && opticalSize == other.opticalSize
                && alignment == other.alignment && paragraphSpacing == other.paragraphSpacing
                && paragraphIndent == other.paragraphIndent && wordSpacing == other.wordSpacing
                && widowsOrphans == other.widowsOrphans && hyphenation == other.hyphenation
                && normalizePageMargins == other.normalizePageMargins
                && reduceChapterSpacing == other.reduceChapterSpacing
                && normalizeLightWeights == other.normalizeLightWeights;
    }

    bool operator==(const Appearance &other) const
    {
        return sameLayout(other) && darkMode == other.darkMode
                && normalizeTextColors == other.normalizeTextColors;
    }

    bool operator!=(const Appearance &other) const { return !(*this == other); }
};
} // namespace retained
