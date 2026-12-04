#include "user-style.h"

#include <algorithm>
#include <cstdio>

int main()
{
    const auto chunk = [](unsigned offset, unsigned total, std::string bytes) {
        std::string payload;
        spike::put(payload, offset, 4);
        spike::put(payload, total, 4);
        return payload + bytes;
    };
    spike::UserStyle style;
    for (unsigned offset = 0; offset < spike::UserStyle::maximumBytes;) {
        const auto size =
                std::min(spike::UserStyle::chunkBytes, spike::UserStyle::maximumBytes - offset);
        if (!style.append(chunk(offset, spike::UserStyle::maximumBytes, std::string(size, 'x'))))
            return 1;
        offset += size;
    }
    if (!style.complete() || style.bytes.size() != spike::UserStyle::maximumBytes
        || style.append(chunk(0, 1, "x")))
        return 1;
    for (const auto &bad :
         { chunk(1, 2, "x"), chunk(0, 0, "x"), chunk(0, spike::UserStyle::maximumBytes + 1, "x"),
           chunk(0, 1, "xx"), chunk(0, 1, std::string(1, '\0')), chunk(0, 1, ""),
           chunk(0, spike::maxPayload, std::string(spike::maxPayload, 'x')) }) {
        spike::UserStyle empty;
        if (empty.append(bad) || !empty.bytes.empty())
            return 1;
    }
    spike::UserStyle partial;
    if (!partial.append(chunk(0, 4, "ab")) || partial.complete()
        || partial.append(chunk(0, 4, "cd")) || partial.append(chunk(2, 5, "cd"))
        || partial.bytes != "ab" || !partial.append(chunk(2, 4, "cd")) || !partial.complete()
        || partial.bytes != "abcd")
        return 1;
    std::puts("Bounded, ordered user stylesheet transfer checks passed");
}
