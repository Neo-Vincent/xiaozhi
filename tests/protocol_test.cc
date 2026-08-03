// Unit test for Protocol binary framing (v1/v2/v3) and Opus round-trip.
#include <arpa/inet.h>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "opus_codec.h"
#include "protocol.h"

using namespace xzcli;

static int failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                 \
        } else {                                                        \
            printf("ok: %s\n", #cond);                                  \
        }                                                               \
    } while (0)

int main() {
    // --- Opus round-trip ---
    OpusCodec codec;
    CHECK(codec.InitEncoder(16000, 60));
    CHECK(codec.InitDecoder(16000));
    std::vector<int16_t> pcm(16000 * 60 / 1000);
    for (size_t i = 0; i < pcm.size(); i++) {
        pcm[i] = static_cast<int16_t>(12000 * std::sin(2.0 * M_PI * 440.0 * i / 16000.0));
    }
    std::vector<uint8_t> opus;
    CHECK(codec.Encode(pcm.data(), pcm.size(), opus));
    printf("  opus frame: %zu bytes from %zu samples\n", opus.size(), pcm.size());
    std::vector<int16_t> decoded;
    CHECK(codec.Decode(opus.data(), opus.size(), decoded));
    CHECK(decoded.size() == pcm.size());
    // Opus has an algorithmic decoder delay (lookahead) of several samples;
    // find the best shift and check that the signal correlates well.
    int best_delay = 0;
    double best_err = 1e18;
    for (int delay = 0; delay < 40 && delay < static_cast<int>(decoded.size()); delay++) {
        double sum = 0;
        for (size_t i = delay; i < decoded.size(); i++) {
            sum += std::abs(static_cast<int>(decoded[i]) - static_cast<int>(pcm[i - delay]));
        }
        sum /= (decoded.size() - delay);
        if (sum < best_err) {
            best_err = sum;
            best_delay = delay;
        }
    }
    printf("  best delay=%d avg abs err=%.1f\n", best_delay, best_err);
    CHECK(best_err < 1500.0);

    // --- Protocol binary v2 framing ---
    {
        auto packet = std::make_unique<AudioStreamPacket>();
        packet->sample_rate = 16000;
        packet->frame_duration = 60;
        packet->timestamp = 12345;
        packet->payload = opus;

        // Manually build a v2 frame and check field layout matches spec.
        std::string serialized(sizeof(BinaryProtocol2) + packet->payload.size(), '\0');
        auto* bp2 = reinterpret_cast<BinaryProtocol2*>(&serialized[0]);
        bp2->version = htons(2);
        bp2->type = 0;
        bp2->reserved = 0;
        bp2->timestamp = htonl(packet->timestamp);
        bp2->payload_size = htonl(static_cast<uint32_t>(packet->payload.size()));
        memcpy(bp2->payload, packet->payload.data(), packet->payload.size());

        CHECK(ntohs(bp2->version) == 2);
        CHECK(ntohs(bp2->type) == 0);
        CHECK(ntohl(bp2->timestamp) == 12345);
        CHECK(ntohl(bp2->payload_size) == opus.size());
        CHECK(sizeof(BinaryProtocol2) == 16);
        CHECK(sizeof(BinaryProtocol3) == 4);
        CHECK(serialized.size() == 16 + opus.size());
    }

    // --- Protocol v3 framing ---
    {
        auto packet = std::make_unique<AudioStreamPacket>();
        packet->payload = opus;
        std::string serialized(sizeof(BinaryProtocol3) + packet->payload.size(), '\0');
        auto* bp3 = reinterpret_cast<BinaryProtocol3*>(&serialized[0]);
        bp3->type = 0;
        bp3->reserved = 0;
        bp3->payload_size = htons(static_cast<uint16_t>(packet->payload.size()));
        memcpy(bp3->payload, packet->payload.data(), packet->payload.size());
        CHECK(ntohs(bp3->payload_size) == opus.size());
        CHECK(serialized.size() == 4 + opus.size());
    }

    if (failures == 0) {
        printf("\nALL TESTS PASSED\n");
        return 0;
    }
    printf("\n%d TEST(S) FAILED\n", failures);
    return 1;
}
