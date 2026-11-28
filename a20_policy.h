#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>

namespace fd::a20 {

inline constexpr std::array<unsigned, 4> HttpBufferKiB{128, 256, 512, 512};
inline constexpr std::array<unsigned, 4> HttpWorkerBudget{2, 8, 16, 24};

inline bool RetryStream(unsigned status, unsigned attempt, unsigned limit,
                        bool cancelled, bool permanent) noexcept {
    if (cancelled || permanent || limit == 0 || attempt >= limit - 1) return false;
    return status == 0 || status == 200 || status == 408 || status == 429 ||
           status == 500 || status == 502 || status == 503 || status == 504;
}

inline bool UseReadyStream(bool probeSucceeded, unsigned status) noexcept {
    return probeSucceeded && status == 200;
}

inline bool ValidCheckpointGeometry(std::int64_t total, std::int64_t chunk,
                                    std::uint64_t count) noexcept {
    constexpr std::int64_t MiB = 1024 * 1024;
    if (total <= 0 || (chunk != 4 * MiB && chunk != 8 * MiB && chunk != 16 * MiB))
        return false;
    return count > 0 && count <= 1000000 &&
           count == static_cast<std::uint64_t>(total / chunk + (total % chunk != 0));
}

inline unsigned WorkerShare(unsigned budget, unsigned jobs) noexcept {
    return std::max(1u, budget / std::max(1u, jobs));
}

inline int ContrastTextChannel(unsigned red, unsigned green, unsigned blue) noexcept {
    // Keep foreground choice stable across hover and pressed states.
    return (299u * red + 587u * green + 114u * blue >= 146000u) ? 17 : 255;
}

inline std::wstring Origin(const std::wstring& url) {
    const auto scheme = url.find(L"://");
    if (scheme == std::wstring::npos) return {};
    const auto start = scheme + 3;
    const auto end = url.find_first_of(L"/?#", start);
    const auto authority = url.substr(start, end - start);
    const auto userInfo = authority.find_last_of(L'@');
    const auto host = userInfo == std::wstring::npos ? authority : authority.substr(userInfo + 1);
    return host.empty() ? std::wstring{} : url.substr(0, start) + host;
}

inline int ColumnPixels(int width, int previousWeight, int weight) noexcept {
    if (width <= 0 || previousWeight < 0 || weight < 0 ||
        previousWeight > 100 || weight > 100 - previousWeight) return 0;
    return static_cast<int>(static_cast<std::int64_t>(width) * (previousWeight + weight) / 100 -
                            static_cast<std::int64_t>(width) * previousWeight / 100);
}

inline int LegacyAppearanceIndex(int oldIndex, int oldFamilies, int newFamilies) noexcept {
    if (oldIndex < 0 || oldFamilies <= 0 || newFamilies < oldFamilies ||
        oldIndex / oldFamilies >= 10 || newFamilies > std::numeric_limits<int>::max() / 10)
        return 0;
    return oldIndex / oldFamilies * newFamilies + oldIndex % oldFamilies;
}

}
