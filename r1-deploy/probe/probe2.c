// Read-only probe #2: resolve the HAL's HAL-id -> algorithm-id mapping and
// check whether the R1 audio HAL's init (set 0x1002=1) enables AEC.
// Loads libUniMicArray.so + libuni4michal.so in THIS process only.
// Build: armv7a-linux-androideabi22-clang -O2 -o r1probe2 probe2.c -ldl -llog
#include <stdio.h>
#include <dlfcn.h>

typedef const char* (*ver_fn)(void);
typedef void* (*init_fn)(const char*);
typedef int   (*get_fn)(void*, int, int*);
typedef int   (*set_fn)(void*, int, int*);

static get_fn g_get;
static set_fn g_set;

static void show(const char* tag, void* p, int id) {
    int v = -12345;
    int r = g_get(p, id, &v);
    printf("  %-9s Get(0x%04x)=ret %d value %d\n", tag, id, r, v);
}

int main(void) {
    void* ha = dlopen("/system/lib/libUniMicArray.so", RTLD_NOW);
    void* hh = dlopen("/system/lib/libuni4michal.so", RTLD_NOW);
    if (!ha || !hh) { printf("dlopen failed: %s\n", dlerror()); return 2; }

    init_fn init = (init_fn) dlsym(ha, "Unisound_MicArray_Init");
    g_get = (get_fn) dlsym(ha, "Unisound_MicArray_Get");
    g_set = (set_fn) dlsym(ha, "Unisound_MicArray_Set");
    ver_fn ver = (ver_fn) dlsym(ha, "Unisound_MicArray_Version");

    // HAL wrappers (map HAL id -> algorithm id via internal mapper 0x38dc)
    get_fn hget = (get_fn) dlsym(hh, "uni_hal_4mic_array_get");
    set_fn hset = (set_fn) dlsym(hh, "uni_hal_4mic_array_set");
    printf("algo=%s  hget=%p hset=%p\n", ver(), (void*)hget, (void*)hset);

    void* p = init("/system/usr/uni_4mic_config/");
    if (!p) { printf("init failed\n"); return 3; }
    printf("handle=%p\n", p);

    printf("\n[A] algorithm ids directly:\n");
    int ids[] = {10, 21, 22, 201, 202};
    for (unsigned i = 0; i < sizeof(ids)/sizeof(ids[0]); i++) {
        int v = -12345, r = g_get(p, ids[i], &v);
        printf("  Get(alg %3d)=ret %d value %d\n", ids[i], r, v);
    }

    printf("\n[B] via HAL wrapper (HAL ids 0x1001..0x100d):\n");
    for (int id = 0x1001; id <= 0x100d; id++) show("before:", p, id);

    printf("\n[C] emulate HAL init: uni_hal_4mic_array_set(0x1002, 1):\n");
    int one = 1;
    hset(p, 0x1002, &one);
    for (int id = 0x1001; id <= 0x100d; id++) show("after :", p, id);

    printf("\n[D] explicitly set AEC ON via HAL id 0x1001 and via alg id 10:\n");
    hset(p, 0x1001, &one);
    int v = -1; g_get(p, 10, &v);
    printf("  after hset(0x1001,1): alg Get(10)=%d\n", v);
    hset(p, 0x1001, (int[]){0});
    g_get(p, 10, &v);
    printf("  after hset(0x1001,0): alg Get(10)=%d\n", v);

    printf("\n=== done ===\n");
    return 0;
}
