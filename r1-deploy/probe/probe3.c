// Read-only probe #3: definitively map HAL ids -> algorithm ids by observing
// which HAL id toggles algorithm AEC_ON (id 10). Loads libs in this process only.
#include <stdio.h>
#include <dlfcn.h>

typedef void* (*init_fn)(const char*);
typedef int   (*get_fn)(void*, int, int*);
typedef int   (*set_fn)(void*, int, int*);

static get_fn g_get;
static set_fn g_set;

int main(void) {
    void* ha = dlopen("/system/lib/libUniMicArray.so", RTLD_NOW);
    void* hh = dlopen("/system/lib/libuni4michal.so", RTLD_NOW);
    init_fn init = (init_fn) dlsym(ha, "Unisound_MicArray_Init");
    g_get = (get_fn) dlsym(ha, "Unisound_MicArray_Get");
    g_set = (set_fn) dlsym(ha, "Unisound_MicArray_Set");
    set_fn hset = (set_fn) dlsym(hh, "uni_hal_4mic_array_set");
    get_fn hget = (get_fn) dlsym(hh, "uni_hal_4mic_array_get");
    int* gflag = (int*) dlsym(hh, "g_flag_codec_id");
    void* p = init("/system/usr/uni_4mic_config/");
    printf("handle=%p hset=%p hget=%p g_flag_codec_id=%p",
           p, (void*)hset, (void*)hget, (void*)gflag);
    if (gflag) printf(" (value=%d)", *gflag);
    printf("\n");

    int zero = 0, one = 1;
    printf("\nalg Get(10) before any set = ");
    { int v=-1; g_get(p,10,&v); printf("%d\n", v); }

    printf("\n-- toggle each HAL id and watch alg AEC_ON (id 10) --\n");
    for (int id = 0x1000; id <= 0x1010; id++) {
        g_set(p, 10, &zero);          // AEC_ON=0
        g_set(p, 0,  &zero);          // verbose=0
        hset(p, id, &one);            // try HAL set
        int aec = -1; g_get(p, 10, &aec);
        printf("hset(HAL 0x%04x, 1) -> alg AEC_ON = %d %s\n",
               id, aec, aec == 1 ? "  <== enables AEC" : "");
    }

    printf("\n-- read back each HAL id via hget (after AEC_ON=1, verbose=1) --\n");
    g_set(p, 10, &one);
    for (int id = 0x1000; id <= 0x1010; id++) {
        int v = -777;
        int r = hget(p, id, &v);
        printf("hget(0x%04x) ret=%d value=%d\n", id, r, v);
    }
    return 0;
}
