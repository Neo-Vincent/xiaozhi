// uni4mic_helper: root helper for the R1's RK_MA4 4-mic array.
//
// The Android app sandbox (SELinux untrusted_app) cannot open /dev/snd, so a
// normal app cannot run the on-device Unisound 4-mic front-end directly. This
// helper is started as root (Magisk su) and does the capture+processing, then
// streams 16 kHz mono int16 PCM over a localhost TCP socket to the app.
//
//   card1 (96k/2ch/S32 packed) --unpack_es_v2--> 4 mic --Unisound_MicArray_Process-->
//     16 kHz mono  --TCP 127.0.0.1:PORT-->  app
//
// AEC is left OFF in the algorithm (AEC_ON=0): beamforming/denoise only; the app
// still runs its own AEC3 on the beamformed signal.
//
// Build (armv7): armv7a-linux-androideabi22-clang -O2 -o uni4mic_helper \
//                    uni4mic_helper.c -ldl
// Run (root):    su -c '/data/local/tmp/xz/uni4mic_helper 12800 &'
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

// Daemonize (unless -f is passed) so the helper survives the launching shell.
static void daemonize(void) {
    pid_t p = fork();
    if (p < 0) _exit(1);
    if (p > 0) _exit(0);
    setsid();
    p = fork();
    if (p < 0) _exit(1);
    if (p > 0) _exit(0);
    chdir("/");
    int lf = open("/data/local/tmp/xz/uni4mic_helper.log",
                  O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
    int nl = open("/dev/null", O_RDONLY);
    if (nl >= 0) { dup2(nl, 0); if (nl > 2) close(nl); }
}

struct pcm;
struct pcm* (*pcm_open)(unsigned, unsigned, unsigned, void*);
int (*pcm_is_ready)(struct pcm*);
const char* (*pcm_get_error)(struct pcm*);
int (*pcm_read)(struct pcm*, void*, unsigned);
int (*pcm_close)(struct pcm*);

typedef void* (*init_fn)(const char*);
typedef int (*set_fn)(void*, int, int*);
typedef int (*get_fn)(void*, int, int*);
typedef int (*proc_fn)(void*, int16_t*, int, int16_t*, int, int16_t**, int16_t**, int*);

#define PCM_IN 0x10000000u
#define FPR 256
#define WPF 12
#define WPR (FPR * WPF)
#define BPR (WPR * 4)

static int write_all(int fd, const void* buf, size_t n) {
    const char* p = (const char*)buf;
    while (n > 0) {
        ssize_t w = send(fd, p, n, 0);
        if (w <= 0) return -1;
        p += w; n -= (size_t)w;
    }
    return 0;
}

// ---- software AEC reference (app playback PCM over TCP 127.0.0.1:port+1) ----
// The app sends 60 ms (960-sample) mono frames of the exact PCM it is playing.
// We delay them by the measured echo-path delay (default 548 ms) and feed them
// to Unisound_MicArray_Process() as echo_ref, so the algorithm's AEC runs on the
// 4 raw mics BEFORE the adaptive beamformer. A one-sample-per-call slip keeps
// the delay line aligned despite the playback (44.1 kHz) and capture (96 kHz)
// clock domains.
#define REF_RING 65536
static int16_t g_ref_ring[REF_RING];
static size_t g_ref_r = 0, g_ref_w = 0, g_ref_count = 0;
static pthread_mutex_t g_ref_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_ref_delay = 548 * 16;
static int g_ref_port = 0;
static volatile int g_sw_aec = 0;

static void ref_push(const int16_t* data, size_t n) {
    pthread_mutex_lock(&g_ref_mu);
    for (size_t i = 0; i < n; i++) {
        g_ref_ring[g_ref_w] = data[i];
        g_ref_w = (g_ref_w + 1) % REF_RING;
        if (g_ref_count < REF_RING) g_ref_count++;
        else g_ref_r = (g_ref_r + 1) % REF_RING;
    }
    pthread_mutex_unlock(&g_ref_mu);
}

// Feed n samples delayed by g_ref_delay. The target fill is g_ref_delay; when
// the fill drifts outside a 10 ms deadband, drop one sample (reference too old)
// or hold the oldest one (too new). This mirrors the app's render queue but with
// a gradual slip instead of a multi-sample jump.
static void ref_take(int16_t* out, size_t n) {
    pthread_mutex_lock(&g_ref_mu);
    if (g_ref_count > (size_t)g_ref_delay + 160) {
        g_ref_r = (g_ref_r + 1) % REF_RING;
        g_ref_count--;
    }
    for (size_t i = 0; i < n; i++) {
        if (g_ref_count > (size_t)g_ref_delay) {
            out[i] = g_ref_ring[g_ref_r];
            g_ref_r = (g_ref_r + 1) % REF_RING;
            g_ref_count--;
        } else if (g_ref_count > 0) {
            out[i] = g_ref_ring[g_ref_r];  // underrun: hold (duplicate)
        } else {
            out[i] = 0;
        }
    }
    pthread_mutex_unlock(&g_ref_mu);
}

static void* ref_thread(void* arg) {
    (void)arg;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return NULL;
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)g_ref_port);
    if (bind(srv, (struct sockaddr*)&a, sizeof(a)) != 0) {
        fprintf(stderr, "[helper] ref bind failed: %s\n", strerror(errno));
        close(srv);
        return NULL;
    }
    listen(srv, 1);
    fprintf(stderr, "[helper] AEC reference listening on 127.0.0.1:%d\n", g_ref_port);
    for (;;) {
        int c = accept(srv, NULL, NULL);
        if (c < 0) continue;
        fprintf(stderr, "[helper] AEC reference client connected\n");
        int16_t frame[960];
        for (;;) {
            size_t got = 0;
            while (got < sizeof(frame)) {
                ssize_t n = recv(c, (char*)frame + got, sizeof(frame) - got, 0);
                if (n <= 0) {
                    if (n < 0 && errno == EINTR) continue;
                    break;
                }
                got += (size_t)n;
            }
            if (got < sizeof(frame)) break;
            ref_push(frame, 960);
        }
        close(c);
        fprintf(stderr, "[helper] AEC reference client disconnected\n");
    }
    return NULL;
}

int main(int argc, char** argv) {
    int port = argc > 1 ? atoi(argv[1]) : 12800;
    int foreground = 0;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "-f") == 0) foreground = 1;
    if (!foreground) daemonize();
    signal(SIGPIPE, SIG_IGN);

    void* t = dlopen("/system/lib/libtinyalsa.so", RTLD_NOW);
    if (!t) { fprintf(stderr, "[helper] tinyalsa: %s\n", dlerror()); return 2; }
    pcm_open = dlsym(t, "pcm_open");
    pcm_is_ready = dlsym(t, "pcm_is_ready");
    pcm_get_error = dlsym(t, "pcm_get_error");
    pcm_read = dlsym(t, "pcm_read");
    pcm_close = dlsym(t, "pcm_close");

    unsigned cfg[9] = {2, 96000, 2048, 8, 1, 8, 0x4000, 8, 1};  // 2ch 96k S32
    struct pcm* cap = pcm_open(1, 0, PCM_IN, cfg);
    if (!cap || !pcm_is_ready(cap)) {
        fprintf(stderr, "[helper] card1 open failed: %s\n", cap ? pcm_get_error(cap) : "null");
        return 3;
    }

    void* h = dlopen("/system/lib/libUniMicArray.so", RTLD_NOW);
    if (!h) { fprintf(stderr, "[helper] libUniMicArray: %s\n", dlerror()); return 2; }
    init_fn init = dlsym(h, "Unisound_MicArray_Init");
    set_fn set = dlsym(h, "Unisound_MicArray_Set");
    get_fn get = dlsym(h, "Unisound_MicArray_Get");
    proc_fn proc = dlsym(h, "Unisound_MicArray_Process");
    void* alg = init("/system/usr/uni_4mic_config/");
    if (!alg) { fprintf(stderr, "[helper] algorithm init failed\n"); return 3; }
    g_sw_aec = getenv("UNI4MIC_SW_AEC") != NULL;
    if (g_sw_aec) {
        const char* d = getenv("UNI4MIC_SW_AEC_DELAY_MS");
        int ms = d ? atoi(d) : 548;
        if (ms < 0) ms = 0;
        g_ref_delay = ms * 16;
        g_ref_port = port + 1;
        // Prefill with `delay` zeros: they represent the silence before the
        // playback started. The first reference sample pushed by the app is then
        // fed exactly `delay` ms later, when its echo reaches the mics.
        static const int16_t kZeros[256] = {0};
        for (int i = 0; i < g_ref_delay; i += 256) {
            int n = g_ref_delay - i;
            if (n > 256) n = 256;
            ref_push(kZeros, (size_t)n);
        }
        pthread_t rt;
        if (pthread_create(&rt, NULL, ref_thread, NULL) == 0) pthread_detach(rt);
    }
    int aec_on = g_sw_aec ? 1 : 0;
    set(alg, 10, &aec_on);
    if (get) {
        int aec_state = -1;
        get(alg, 10, &aec_state);
        fprintf(stderr, "[helper] aec_on=%d sw_ref=%d\n", aec_state, g_sw_aec);
    }
    fprintf(stderr, "[helper] ready (card1 + 4mic); serving 127.0.0.1:%d\n", port);

    uint32_t* words = malloc(BPR);
    int16_t* mic = malloc(FPR * 4 * 2);
    int16_t* ref = malloc(FPR * 2 * 2);

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    if (bind(srv, (struct sockaddr*)&a, sizeof(a)) != 0) { perror("bind"); return 4; }
    if (listen(srv, 1) != 0) { perror("listen"); return 4; }

    for (;;) {
        int c = accept(srv, NULL, NULL);
        if (c < 0) { if (errno == EINTR) continue; perror("accept"); break; }
        fprintf(stderr, "[helper] client connected\n");
        for (;;) {
            if (pcm_read(cap, words, BPR) != 0) continue;
            for (int g = 0; g < FPR; g++) {
                int16_t m[4] = {0, 0, 0, 0}, rf[2] = {0, 0};
                const uint32_t* w = words + g * WPF;
                for (int i = 0; i < WPF; i++) {
                    int tag = (int)((w[i] >> 8) & 0xff);
                    int16_t s = (int16_t)(w[i] >> 16);
                    switch (tag) {
                        case 0x00: m[0] = s; break;
                        case 0x10: m[1] = s; break;
                        case 0x80: m[2] = s; break;
                        case 0x90: m[3] = s; break;
                        case 0x50: rf[0] = s; break;
                        case 0x40: rf[1] = s; break;
                        default: break;
                    }
                }
                for (int k = 0; k < 4; k++) mic[g * 4 + k] = m[k];
                ref[g * 2] = rf[0]; ref[g * 2 + 1] = rf[1];
            }
            if (g_sw_aec) {
                int16_t mono[FPR];
                ref_take(mono, FPR);
                for (int g = 0; g < FPR; g++) {
                    ref[g * 2] = mono[g];
                    ref[g * 2 + 1] = mono[g];
                }
                static int dbg = 0;
                if (++dbg % 60 == 0) {
                    double ms = 0, rs = 0;
                    for (int i = 0; i < FPR * 4; i++) ms += (double)mic[i] * mic[i];
                    for (int i = 0; i < FPR * 2; i++) rs += (double)ref[i] * ref[i];
                    ms = sqrt(ms / (FPR * 4));
                    rs = sqrt(rs / (FPR * 2));
                    int aec_state = -1;
                    if (get) get(alg, 10, &aec_state);
                    fprintf(stderr, "[helper] mic=%.0f ref=%.0f aec=%d\n", ms, rs, aec_state);
                }
            }
            int16_t* out = NULL; int16_t* ov = NULL; int out_len = 0;
            if (proc(alg, mic, FPR, ref, 1, &out, &ov, &out_len) != 0) continue;
            if (out && out_len > 0) {
                if (write_all(c, out, (size_t)out_len * 2) != 0) break;  // client gone
            }
        }
        close(c);
        fprintf(stderr, "[helper] client disconnected\n");
    }
    return 0;
}
