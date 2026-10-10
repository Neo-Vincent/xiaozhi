// Read-only probe for the Phicomm R1 built-in Unisound 4-mic array SDK.
// - Does NOT write anything to /system or the algorithm state on the device.
// - Loads libUniMicArray.so in THIS process only and reads back its config.
// Build: armv7a-linux-androideabi22-clang -O2 -o r1probe probe.c -ldl -llog
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

static void dump_file(const char* path) {
    FILE* f = fopen(path, "r");
    printf("----- %s -----\n", path);
    if (!f) { printf("(open failed)\n"); return; }
    char line[512];
    while (fgets(line, sizeof(line), f)) fputs(line, stdout);
    fclose(f);
    printf("\n");
}

int main(void) {
    printf("=== R1 built-in audio SDK probe (read-only) ===\n\n");

    dump_file("/proc/asound/cards");
    dump_file("/system/usr/uni_4mic_config/pcm_hw_config.txt");
    dump_file("/system/usr/uni_4mic_config/MicArrayConfig.ini");
    dump_file("/system/usr/uni_4mic_config/MicArray_config.txt");

    void* h = dlopen("/system/lib/libUniMicArray.so", RTLD_NOW);
    if (!h) { printf("dlopen(libUniMicArray.so) FAILED: %s\n", dlerror()); return 2; }
    printf("dlopen(libUniMicArray.so) OK\n");

    typedef const char* (*ver_fn)(void);
    typedef void* (*init_fn)(const char*);
    typedef int   (*get_fn)(void*, int, int*);
    typedef int   (*set_fn)(void*, int, int*);

    ver_fn  ver  = (ver_fn) dlsym(h, "Unisound_MicArray_Version");
    init_fn init = (init_fn) dlsym(h, "Unisound_MicArray_Init");
    get_fn  get  = (get_fn)  dlsym(h, "Unisound_MicArray_Get");
    set_fn  set  = (set_fn)  dlsym(h, "Unisound_MicArray_Set");
    if (!ver || !init || !get || !set) { printf("dlsym FAILED\n"); return 2; }

    printf("Unisound_MicArray_Version() = %s\n\n", ver());

    // Option id map (from Unisound_MicArray_Get/Set reverse):
    //   10=AEC_ON  21=mic_num  22=speaker_num
    //   101..105 misc  201=aec_nshift  202=aec_filter_num
    const char* try_cfg[] = {
        "/system/usr/uni_4mic_config/",
        "/system/usr/uni_4mic_config",
        NULL
    };
    void* p = NULL;
    for (int i = 0; try_cfg[i]; i++) {
        p = init(try_cfg[i]);
        printf("Unisound_MicArray_Init(\"%s\") -> %p\n", try_cfg[i], p);
        if (p) break;
    }
    if (!p) { printf("init FAILED (handle null)\n"); return 3; }

    int ids[] = {10, 21, 22, 101, 102, 103, 104, 105, 201, 202};
    for (unsigned i = 0; i < sizeof(ids)/sizeof(ids[0]); i++) {
        int v = -12345;
        int r = get(p, ids[i], &v);
        printf("Get(id=%d) ret=%d value=%d\n", ids[i], r, v);
    }

    // Does setting AEC_ON work on this handle?
    int one = 1;
    set(p, 10, &one);
    int v = -1;
    get(p, 10, &v);
    printf("After Set(id=10,AEC_ON=1): Get(id=10)=%d\n", v);

    printf("\n=== probe done ===\n");
    return 0;
}
