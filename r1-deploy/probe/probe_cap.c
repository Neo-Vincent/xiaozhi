// Read-only probe: capture raw frames from card1 (RK_MA4, the 4-mic device)
// via tinyalsa and dump to a file for offline analysis. Tries while the device
// is free (retries through mediaserver standby gaps).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#define PCM_IN 0x10000000

struct pcm;

int main(int argc, char** argv) {
    int card = 1, dev = 0;
    unsigned ch = 2, rate = 96000, fmt = 1;  // S32_LE
    const char* out = "/data/local/tmp/raw.bin";
    if (argc > 1) ch = (unsigned)atoi(argv[1]);
    if (argc > 2) rate = (unsigned)atoi(argv[2]);
    if (argc > 3) fmt = (unsigned)atoi(argv[3]);

    void* h = dlopen("/system/lib/libtinyalsa.so", RTLD_NOW);
    if (!h) { printf("dlopen tinyalsa failed: %s\n", dlerror()); return 2; }
    struct pcm* (*pcm_open)(unsigned,unsigned,unsigned,void*) = dlsym(h,"pcm_open");
    int (*pcm_is_ready)(struct pcm*) = dlsym(h,"pcm_is_ready");
    const char* (*pcm_get_error)(struct pcm*) = dlsym(h,"pcm_get_error");
    int (*pcm_read)(struct pcm*,void*,unsigned) = dlsym(h,"pcm_read");
    int (*pcm_close)(struct pcm*) = dlsym(h,"pcm_close");
    unsigned (*pcm_get_buffer_size)(struct pcm*) = dlsym(h,"pcm_get_buffer_size");

    unsigned cfg[9] = { ch, rate, 2048, 8, fmt, 8, 0x4000, 8, 1 };
    printf("trying card=%d dev=%d ch=%u rate=%u fmt=%u\n", card, dev, ch, rate, fmt);

    struct pcm* p = NULL;
    for (int i = 0; i < 100; i++) {
        p = pcm_open(card, dev, PCM_IN, cfg);
        if (p && pcm_is_ready(p)) break;
        if (i % 10 == 0) printf("  attempt %d: %s\n", i, p ? pcm_get_error(p) : "null");
        if (p) pcm_close(p);
        p = NULL;
        usleep(200000);
    }
    if (!p) { printf("could not open card1 (busy too long)\n"); return 3; }
    printf("OPEN OK, buffer_size=%u frames\n", pcm_get_buffer_size ? pcm_get_buffer_size(p) : 0);

    size_t nbytes = (size_t)ch * 4 * 2048;   // one period
    void* buf = malloc(nbytes);
    int r = pcm_read(p, buf, (unsigned)nbytes);
    printf("pcm_read(%zu bytes) = %d\n", nbytes, r);
    if (r == 0) {
        int fd = open(out, O_WRONLY|O_CREAT|O_TRUNC, 0644);
        if (fd >= 0) { if (write(fd, buf, nbytes) != (ssize_t)nbytes) printf("short write\n"); close(fd); printf("wrote %s (%zu bytes)\n", out, nbytes); }
    }
    pcm_close(p);
    return 0;
}
