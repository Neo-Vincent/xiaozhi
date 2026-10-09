// Concurrency test for the shared-config mutex (H8).
//
// ConfigServer's HTTP thread edits cfg_ (POST /config) while the engine reads
// it from the event loop / audio / MCP threads. App and ConfigServer share one
// mutex (ConfigServer::SetConfigMutex); this test simulates the reader side with
// a thread that copies cfg_ under the same mutex while the HTTP handler keeps
// rewriting it. Build with -DXZ_TEST_TSAN=ON: without the fix the handler's
// unsynchronized std::string writes race the locked reader and ThreadSanitizer
// reports it.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "config_server.h"

using namespace xzcli;

static std::atomic<int> g_failures{0};

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            g_failures.fetch_add(1);                                         \
        }                                                                    \
    } while (0)

namespace {
// Minimal HTTP/1.1 client: sends one request, returns the response text.
std::string SendHttpRequest(int port, const std::string& method, const std::string& path,
                        const std::string& body) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return "";
    }
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        close(fd);
        return "";
    }
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" +
                      "Content-Type: application/x-www-form-urlencoded\r\n" +
                      "Content-Length: " + std::to_string(body.size()) +
                      "\r\nConnection: close\r\n\r\n" + body;
    send(fd, req.data(), req.size(), MSG_NOSIGNAL);
    std::string resp;
    char buf[1024];
    ssize_t n;
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0) {
        resp.append(buf, static_cast<size_t>(n));
    }
    close(fd);
    return resp;
}
}  // namespace

int main() {
    const std::string cfg_path = "/tmp/xz_cfg_concurrency_test.json";
    unlink(cfg_path.c_str());

    Config cfg;
    std::mutex cfg_mutex;
    ConfigServer server(cfg_path, cfg);
    // The App wires its own config_mutex_ in here; the reader below uses the
    // same mutex to emulate the engine.
    server.SetConfigMutex(&cfg_mutex);

    // Find a free port in a small range (skip on failure rather than flake).
    HttpServer* http = nullptr;
    int port = 0;
    for (int p = 38080; p < 38100 && http == nullptr; p++) {
        auto* candidate = new HttpServer(p);
        server.Attach(*candidate);
        if (candidate->Start()) {
            http = candidate;
            port = p;
        } else {
            delete candidate;
        }
    }
    if (http == nullptr) {
        fprintf(stderr, "SKIP: no free port for the HTTP config test\n");
        return 0;
    }

    std::atomic<bool> stop{false};
    std::atomic<long> reads{0};
    std::thread reader([&] {
        while (!stop.load()) {
            std::lock_guard<std::mutex> lock(cfg_mutex);
            // Touch exactly the fields the POST handler rewrites.
            std::string s = cfg.server_url + cfg.wake_word + cfg.device_id;
            const double gate = cfg.vad_pre_gate_db;
            const int gain = cfg.mic_gain_db;
            if (s.size() > 100000 || gain < -100 || gain > 1000 || gate > 1.0) {
                g_failures.fetch_add(1);  // a torn read would be nonsense
            }
            reads.fetch_add(1);
            if ((reads.load() & 0x3FF) == 0) {
                std::this_thread::yield();
            }
        }
    });

    int ok_count = 0;
    for (int i = 0; i < 300; i++) {
        const std::string body =
            "server_url=ws%3A%2F%2F192.168.9.100%3A8001%2Fxiaozhi%2Fv1"
            "&wake_word=hello" + std::to_string(i) +
            "&device_id=dev" + std::to_string(i) +
            "&client_id=cid" + std::to_string(i) +
            "&mic_gain=" + std::to_string(i % 40) +
            "&vad_threshold=0.25";
        const std::string resp = SendHttpRequest(port, "POST", "/config", body);
        if (resp.find("\"ok\":true") != std::string::npos) {
            ok_count++;
        }
    }

    stop.store(true);
    reader.join();

    CHECK(ok_count > 0);
    // The handler persisted the last save.
    Config reloaded;
    CHECK(LoadConfigFile(cfg_path, reloaded));

    http->Stop();
    delete http;
    unlink(cfg_path.c_str());

    if (g_failures.load() == 0) {
        printf("ALL CONFIG SERVER CONCURRENCY TESTS PASSED (%d saves, %ld reads)\n",
               ok_count, reads.load());
        return 0;
    }
    printf("%d FAILURES\n", g_failures.load());
    return 1;
}
