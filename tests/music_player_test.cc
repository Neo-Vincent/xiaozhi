// Media player unit test: serves an MP3 over a local HTTP server (in-test) and
// verifies the MediaPlayer decodes it into non-silent PCM via a mock AudioIO.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "audio_io.h"
#include "mcp/media_player_impl.h"
#include "mcp/media_player.h"

using namespace xzcli;

namespace {
// Mock AudioIO that records played PCM for verification.
class MockAudio : public AudioIO {
public:
    bool Init(int, size_t) override { return true; }
    void SetCaptureCallback(CaptureCallback) override {}
    bool Start() override { return true; }
    void Stop() override {}
    bool Play(const int16_t* data, size_t samples) override {
        played_.insert(played_.end(), data, data + samples);
        return true;
    }
    void FlushPlayback() override {}
    void SetDevices(const std::string&, const std::string&) override {}
    std::vector<int16_t> played_;
};

// Minimal single-request HTTP server that serves mp3 bytes.
class TinyHttpServer {
public:
    TinyHttpServer(std::vector<uint8_t> body) : body_(std::move(body)) {}
    bool Start() {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) return false;
        socklen_t alen = sizeof(addr);
        getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &alen);
        port_ = ntohs(addr.sin_port);
        if (listen(fd_, 1) < 0) return false;
        thread_ = std::thread([this]() {
            int c = accept(fd_, nullptr, nullptr);
            if (c < 0) return;
            char buf[2048];
            recv(c, buf, sizeof(buf), 0);
            std::string resp = "HTTP/1.1 200 OK\r\nContent-Length: " +
                               std::to_string(body_.size()) +
                               "\r\nContent-Type: audio/mpeg\r\nConnection: close\r\n\r\n";
            send(c, resp.data(), resp.size(), MSG_NOSIGNAL);
            size_t off = 0;
            while (off < body_.size()) {
                ssize_t n = send(c, body_.data() + off, body_.size() - off, MSG_NOSIGNAL);
                if (n <= 0) break;
                off += static_cast<size_t>(n);
            }
            close(c);
        });
        return true;
    }
    int port() const { return port_; }
    ~TinyHttpServer() {
        if (fd_ >= 0) {
            shutdown(fd_, SHUT_RDWR);  // wake a blocked accept() on failure paths
            close(fd_);
        }
        if (thread_.joinable()) thread_.join();
    }

private:
    std::vector<uint8_t> body_;
    int fd_ = -1;
    int port_ = 0;
    std::thread thread_;
};
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <mp3-file>\n", argv[0]);
        return 1;
    }
    // Load mp3 file.
    FILE* f = fopen(argv[1], "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> mp3(static_cast<size_t>(size));
    if (fread(mp3.data(), 1, mp3.size(), f) != mp3.size()) {
        fclose(f);
        return 1;
    }
    fclose(f);

    TinyHttpServer server(mp3);
    if (!server.Start()) {
        fprintf(stderr, "FAIL: could not start test HTTP server\n");
        return 1;
    }
    std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/song.mp3";

    MockAudio audio;
    MediaPlayer player(&audio);

    if (!player.Play(url)) {
        fprintf(stderr, "FAIL: Play() returned false\n");
        return 1;
    }

    // Wait up to 10s for decode+play to produce PCM. The player resamples to
    // the app rate (MockAudio has none -> 16 kHz fallback), so ~2.6s of
    // tone.mp3 yields ~42k samples @16k.
    int waited = 0;
    while (audio.played_.size() < 16000 && waited < 100) {
        usleep(100000);
        waited++;
    }
    player.Stop();

    fprintf(stderr, "played samples: %zu\n", audio.played_.size());
    if (audio.played_.empty()) {
        fprintf(stderr, "FAIL: no PCM produced\n");
        return 1;
    }
    long peak = 0;
    for (size_t i = 0; i < audio.played_.size(); i++) {
        long v = std::abs(static_cast<long>(audio.played_[i]));
        if (v > peak) peak = v;
    }
    fprintf(stderr, "peak amplitude: %ld\n", peak);
    if (peak < 1000) {
        fprintf(stderr, "FAIL: decoded audio is too quiet (peak=%ld)\n", peak);
        return 1;
    }

    // Start gate: a music.play that begins while the assistant is speaking is
    // opened but held (no PCM) until StartDeferred(); the app calls that at
    // tts:stop. This is what keeps music from cutting off / overlapping TTS.
    TinyHttpServer gate_server(mp3);
    if (!gate_server.Start()) {
        fprintf(stderr, "FAIL: could not start gate HTTP server\n");
        return 1;
    }
    std::string gate_url =
        "http://127.0.0.1:" + std::to_string(gate_server.port()) + "/gated.mp3";
    std::atomic<bool> tts_active{true};
    player.SetStartGate([&tts_active]() { return !tts_active.load(); });
    audio.played_.clear();
    if (!player.Play(gate_url)) {
        fprintf(stderr, "FAIL: gated Play() returned false\n");
        return 1;
    }
    if (!player.HasDeferredPlay()) {
        fprintf(stderr, "FAIL: playback was not deferred by the start gate\n");
        return 1;
    }
    usleep(800000);
    fprintf(stderr, "deferred played samples: %zu\n", audio.played_.size());
    if (!audio.played_.empty()) {
        fprintf(stderr, "FAIL: deferred playback produced PCM before tts:stop\n");
        return 1;
    }
    tts_active.store(false);
    if (!player.StartDeferred()) {
        fprintf(stderr, "FAIL: StartDeferred() returned false\n");
        return 1;
    }
    waited = 0;
    while (audio.played_.size() < 16000 && waited < 100) {
        usleep(100000);
        waited++;
    }
    if (audio.played_.size() < 16000) {
        fprintf(stderr, "FAIL: deferred playback did not start (%zu samples)\n",
                audio.played_.size());
        return 1;
    }
    player.SetStartGate(nullptr);
    player.Stop();

    // Playlist: two independent one-shot HTTP servers, played back-to-back.
    // TrackEndedCallback must fire exactly once, after the last entry.
    TinyHttpServer server2(mp3);
    TinyHttpServer server3(mp3);
    if (!server2.Start() || !server3.Start()) {
        fprintf(stderr, "FAIL: could not start playlist HTTP servers\n");
        return 1;
    }
    std::string url2 = "http://127.0.0.1:" + std::to_string(server2.port()) + "/song2.mp3";
    std::string url3 = "http://127.0.0.1:" + std::to_string(server3.port()) + "/song3.mp3";

    audio.played_.clear();
    std::atomic<int> ended{0};
    player.SetTrackEndedCallback([&ended]() { ended.fetch_add(1); });
    if (!player.PlayList({url2, url3})) {
        fprintf(stderr, "FAIL: PlayList() returned false\n");
        return 1;
    }
    if (player.PlaylistSize() != 2 || player.PlaylistIndex() != 0) {
        fprintf(stderr, "FAIL: playlist index/size not reported (%d/%d)\n",
                player.PlaylistIndex(), player.PlaylistSize());
        return 1;
    }
    waited = 0;
    while (ended.load() == 0 && waited < 200) {  // up to 20s
        usleep(100000);
        waited++;
    }
    usleep(500000);  // let the output thread drain the final ring
    player.Stop();

    fprintf(stderr, "playlist played samples: %zu, ended=%d\n", audio.played_.size(),
            ended.load());
    if (ended.load() != 1) {
        fprintf(stderr, "FAIL: track-ended callback fired %d times (expected 1)\n",
                ended.load());
        return 1;
    }
    if (audio.played_.size() < 32000) {
        fprintf(stderr, "FAIL: playlist produced too few samples (%zu)\n", audio.played_.size());
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}
