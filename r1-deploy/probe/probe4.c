// Read-only probe #4: drive the REAL HAL entry the Android audio HAL uses
// (uni_4mic_pcm_open/read/close) in THIS process, to see whether the built-in
// 4-mic algorithm (and its threads) actually initialize. Capture-only.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <dirent.h>
#include <unistd.h>

typedef void* (*open_fn)(void*);
typedef int   (*read_fn)(void*, void*, unsigned);
typedef int   (*close_fn)(void*);

static void list_threads(void) {
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    struct dirent* e;
    printf("threads:");
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[128]; snprintf(p, sizeof(p), "/proc/self/task/%s/comm", e->d_name);
        FILE* f = fopen(p, "r");
        if (f) { char b[64] = {0}; if (fgets(b, sizeof(b), f)) { b[strcspn(b,"\n")]=0; printf(" [%s]", b); } fclose(f); }
    }
    closedir(d);
    printf("\n");
}

int main(void) {
    void* h = dlopen("/system/lib/libuni4michal.so", RTLD_NOW);
    if (!h) { printf("dlopen failed: %s\n", dlerror()); return 2; }
    open_fn  xopen  = (open_fn)  dlsym(h, "uni_4mic_pcm_open");
    read_fn  xread  = (read_fn)  dlsym(h, "uni_4mic_pcm_read");
    close_fn xclose = (close_fn) dlsym(h, "uni_4mic_pcm_close");
    printf("open=%p read=%p close=%p\n", (void*)xopen,(void*)xread,(void*)xclose);

    void* hal = xopen(NULL);
    printf("uni_4mic_pcm_open(NULL) -> %p\n", hal);
    if (!hal) { printf("open failed\n"); return 3; }

    usleep(400000);
    list_threads();

    short buf[320];
    for (int i = 0; i < 6; i++) {
        int r = xread(hal, buf, sizeof(buf));
        printf("read#%d ret=%d  s0..s7=%d %d %d %d %d %d %d %d\n",
               i, r, buf[0],buf[1],buf[2],buf[3],buf[4],buf[5],buf[6],buf[7]);
    }
    usleep(200000);
    list_threads();

    xclose(hal);
    printf("closed\n");
    return 0;
}
