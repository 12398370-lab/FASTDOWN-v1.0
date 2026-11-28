#include "a20_policy.h"

#include <cassert>
#include <cstdint>
#include <limits>

int main() {
    using namespace fd::a20;
    for (unsigned status : {0u, 200u, 408u, 429u, 500u, 502u, 503u, 504u}) {
        assert(RetryStream(status, 0, 3, false, false));
        assert(!RetryStream(status, 2, 3, false, false));
        assert(!RetryStream(status, 0, 3, true, false));
        assert(!RetryStream(status, 0, 3, false, true));
    }
    for (unsigned status : {206u, 301u, 400u, 403u, 404u, 416u, 501u})
        assert(!RetryStream(status, 0, 3, false, false));
    assert(!RetryStream(200, 0, 0, false, false));
    assert(UseReadyStream(true, 200));
    assert(!UseReadyStream(true, 206));
    assert(!UseReadyStream(false, 200));

    assert(WorkerShare(HttpWorkerBudget[3], 1) == 24);
    assert(WorkerShare(HttpWorkerBudget[3], 8) == 3);
    assert(WorkerShare(HttpWorkerBudget[1], 0) == 8);
    assert(WorkerShare(2, 8) == 1);
    for (auto buffer : HttpBufferKiB) assert(buffer >= 128 && buffer <= 512);

    constexpr std::int64_t MiB = 1024 * 1024;
    assert(ValidCheckpointGeometry(20 * MiB + 1, 4 * MiB, 6));
    assert(ValidCheckpointGeometry(20 * MiB + 1, 8 * MiB, 3));
    assert(!ValidCheckpointGeometry(20 * MiB + 1, 8 * MiB, 2));
    assert(!ValidCheckpointGeometry(20 * MiB + 1, 5 * MiB, 5));
    assert(!ValidCheckpointGeometry(0, 4 * MiB, 1));
    assert(!ValidCheckpointGeometry(std::numeric_limits<std::int64_t>::max(), 4 * MiB, 1000000));

    assert(Origin(L"https://user:secret@example.org:8443/dir?q=secret#fragment") ==
           L"https://example.org:8443");
    assert(Origin(L"https://[::1]:8080?x=y") == L"https://[::1]:8080");
    assert(Origin(L"magnet:?xt=urn:btih:1234").empty());
    assert(Origin(L"file:///C:/").empty());

    assert(ContrastTextChannel(255, 255, 255) == 17);
    assert(ContrastTextChannel(0, 0, 0) == 255);
    const int weights[]{22,9,12,12,10,9,8,18};
    for (int width : {700, 971, 1234}) {
        int used = 0, prior = 0;
        for (int weight : weights) {
            used += ColumnPixels(width, prior, weight);
            prior += weight;
        }
        assert(used == width);
    }
    assert(ColumnPixels(100, 100, 1) == 0);
    assert(LegacyAppearanceIndex(633, 633, 663) == 663);
    assert(LegacyAppearanceIndex(6299, 630, 660) == 6569);
    assert(LegacyAppearanceIndex(-1, 630, 660) == 0);
}
