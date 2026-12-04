#pragma once

#include "wire.h"

namespace spike {
// Opening-only transfer. Each acknowledged chunk fits the ordinary control
// budget; no file path or new resource authority crosses into the renderer.
struct UserStyle
{
    static constexpr unsigned maximumBytes = 256 * 1024;
    static constexpr unsigned chunkBytes = maxPayload - 8;
    std::string bytes;
    unsigned total = 0;

    bool append(const std::string &payload)
    {
        if (payload.size() <= 8 || payload.size() > maxPayload || complete())
            return false;
        const auto offset = unsigned(read(payload.data(), 4));
        const auto length = unsigned(read(payload.data() + 4, 4));
        const auto chunk = payload.size() - 8;
        if (!length || length > maximumBytes || offset != bytes.size() || (total && total != length)
            || offset > length || chunk > length - offset
            || payload.find('\0', 8) != std::string::npos)
            return false;
        total = length;
        bytes.append(payload, 8, chunk);
        return true;
    }

    bool complete() const { return total && bytes.size() == total; }
};
} // namespace spike
