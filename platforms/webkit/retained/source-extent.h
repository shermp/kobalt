#pragma once
#include <cstdint>

namespace retained {
struct SourceExtent
{
    static constexpr uint32_t maximum = 2 * 1024 * 1024;
    bool ready = false;
    uint32_t before = 0, total = 0;

    bool valid() const { return ready && total && before <= total && total <= maximum; }

    double fraction() const { return double(before) / total; }
};
} // namespace retained
