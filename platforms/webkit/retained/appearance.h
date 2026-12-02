#pragma once
#include <cstdint>

namespace retained {
// Complete renderer-supported appearance, independent of Qt and GUI settings.
// Outer margins are conveyed by the content viewport's dimensions.
struct Appearance
{
    uint32_t fontPixels = 18, columns = 1, gap = 0;

    bool valid(uint32_t width) const
    {
        return fontPixels >= 8 && fontPixels <= 96 && columns >= 1 && columns <= 2 && gap <= 512
                && (columns == 2 || gap == 0) && gap < width && width - gap >= columns;
    }

    bool operator==(const Appearance &other) const
    {
        return fontPixels == other.fontPixels && columns == other.columns && gap == other.gap;
    }

    bool operator!=(const Appearance &other) const { return !(*this == other); }
};
} // namespace retained
