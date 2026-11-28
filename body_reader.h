#pragma once
#include "transfer_policy.h"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace fd {
enum class BodyResult { Complete, Interrupted, ReadError, WriteError, ShortBody, Oversize };

// Readers supply raw response bytes directly into unfilled buffer space. Each
// sink call receives a contiguous, checked span and an absolute file offset.
template <class Reader, class Writer, class Stop>
BodyResult CopyHttpBody(std::vector<unsigned char>& buffer, std::int64_t start,
                        std::int64_t expectedBytes, Reader&& read, Writer&& write, Stop&& stop) {
    using Clock = std::chrono::steady_clock;
    if (buffer.empty() || buffer.size() > std::numeric_limits<unsigned>::max() ||
        start < 0 || expectedBytes < -1) return BodyResult::Oversize;
    std::int64_t received = 0;
    std::size_t used = 0;
    auto lastWrite = Clock::now();
    for (;;) {
        if (stop()) return BodyResult::Interrupted;
        const auto room = static_cast<unsigned>(buffer.size() - used);
        unsigned amount = 0;
        if (!read(buffer.data() + used, room, amount)) return BodyResult::ReadError;
        if (amount > room || !policy::StreamWriteAllowed(received, amount, expectedBytes) ||
            received > std::numeric_limits<std::int64_t>::max() - start ||
            !policy::StreamWriteAllowed(start + received, amount, -1))
            return BodyResult::Oversize;
        received += amount;
        used += amount;
        const auto now = Clock::now();
        if (used && (used == buffer.size() || !amount || received == expectedBytes ||
                     now - lastWrite >= std::chrono::milliseconds(100))) {
            if (stop()) return BodyResult::Interrupted;
            const auto offset = start + received - static_cast<std::int64_t>(used);
            if (!write(buffer.data(), static_cast<unsigned>(used), offset))
                return BodyResult::WriteError;
            used = 0;
            lastWrite = now;
        }
        if (!amount)
            return expectedBytes < 0 || received == expectedBytes ?
                BodyResult::Complete : BodyResult::ShortBody;
    }
}
}
