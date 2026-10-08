// ReSpeaker/librespeaker real-time scheduling tolerance shim.
//
// librespeaker's BaseNode::RecursivelyStartThread() treats a failed
// pthread_setschedparam() (SCHED_FIFO) as fatal: it prints "Failed to
// setschedparam: Operation not permitted" and aborts the whole processing chain,
// so the microphone array never starts unless the process holds an RT priority
// rlimit (CAP_SYS_NICE).
//
// On the ReSpeaker image that privilege is granted to the dedicated `respeaker`
// user (and by systemd's LimitRTPRIO=99 for the respeakerd unit), but a plain
// SSH/login shell for another user has rtprio 0. To let the engine run in both
// cases we interpose pthread_setschedparam: we still call the real one (so true
// RT scheduling is used whenever the process is allowed to have it) and only
// swallow EPERM, degrading gracefully to normal scheduling instead of aborting.
//
// A definition in the main executable takes precedence over libc for all
// shared libraries in the process (librespeaker calls it through the PLT), so
// no LD_PRELOAD is required.
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>

extern "C" int pthread_setschedparam(pthread_t thread, int policy,
                                     const struct sched_param* param) {
    typedef int (*fn_t)(pthread_t, int, const struct sched_param*);
    static fn_t real = nullptr;
    if (real == nullptr) {
        real = reinterpret_cast<fn_t>(dlsym(RTLD_NEXT, "pthread_setschedparam"));
    }
    if (real == nullptr) return 0;
    const int rc = real(thread, policy, param);
    if (rc == EPERM) return 0;  // no RT privilege: run at normal priority
    return rc;
}