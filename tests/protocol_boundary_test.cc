// Regression test for the v2 binary-frame boundary check (protocol.cc).
// On 32-bit (ARMv7) the old `sizeof(BinaryProtocol2) + psize > len` expression
// wraps for psize = 0xFFFFFFF0, so a malformed frame passed the check and read
// out of bounds. The subtractive form must reject it on every word size.
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "protocol.h"

using namespace xzcli;

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                      \
        } else {                                                             \
            printf("ok: %s\n", #cond);                                       \
        }                                                                    \
    } while (0)

// Default (disconnected) state and lock-free access to the getters that are now
// atomic / mutex-guarded (connected_, error_occurred_, version_, session_id_).
// The reader stress runs concurrently with Close() to smoke-test the accessors.
static void TestProtocolGetters() {
    Protocol p;
    CHECK(!p.IsConnected());
    CHECK(!p.IsAudioChannelOpened());
    CHECK(p.version() == 1);
    CHECK(p.session_id().empty());

    std::atomic<bool> stop{false};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; i++) {
        readers.emplace_back([&] {
            while (!stop.load()) {
                (void)p.IsConnected();
                (void)p.IsAudioChannelOpened();
                (void)p.version();
                (void)p.session_id();
            }
        });
    }
    for (int i = 0; i < 2000; i++) {
        p.Close();
    }
    stop.store(true);
    for (auto& t : readers) {
        t.join();
    }
    CHECK(true);  // no crash / no TSan report
}

int main() {
    TestProtocolGetters();

    const size_t hdr2 = sizeof(BinaryProtocol2);
    const size_t hdr3 = sizeof(BinaryProtocol3);

    // The hostile value: the additive form wraps to hdr2 on 32-bit.
    CHECK(!Protocol::ValidV2Frame(hdr2, 0xFFFFFFF0u));        // len == header only
    CHECK(!Protocol::ValidV2Frame(hdr2 + 4, 0xFFFFFFF0u));    // len larger, still too small
    CHECK(!Protocol::ValidV2Frame(hdr2 + 1024, 0xFFFFFFF0u)); // big len, still under psize
    // Normal cases.
    CHECK(Protocol::ValidV2Frame(hdr2, 0));                   // empty payload
    CHECK(Protocol::ValidV2Frame(hdr2 + 100, 100));           // exact fit
    CHECK(Protocol::ValidV2Frame(hdr2 + 100, 99));            // smaller payload
    // Header too short is always invalid.
    CHECK(!Protocol::ValidV2Frame(hdr2 - 1, 0));
    CHECK(!Protocol::ValidV2Frame(0, 0));

    // v3 uses uint16 payload size: still verify the subtractive bounds.
    CHECK(!Protocol::ValidV3Frame(hdr3 - 1, 0));
    CHECK(Protocol::ValidV3Frame(hdr3, 0));
    CHECK(!Protocol::ValidV3Frame(hdr3 + 1, 2));
    CHECK(Protocol::ValidV3Frame(hdr3 + 2, 2));
    CHECK(!Protocol::ValidV3Frame(hdr3, 65535));
    CHECK(Protocol::ValidV3Frame(hdr3 + 65535, 65535));

    if (failures == 0) {
        printf("ALL PROTOCOL BOUNDARY TESTS PASSED\n");
        return 0;
    }
    printf("%d FAILURES\n", failures);
    return 1;
}
