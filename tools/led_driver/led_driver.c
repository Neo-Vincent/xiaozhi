/*
 * led_driver - minimal root helper for the Phicomm R1 multi-color LED.
 *
 * The R1's LED sysfs node (/sys/class/leds/multi_leds0/led_color) is 0666 but
 * SELinux (Enforcing) forbids the app domain (untrusted_app) from writing it.
 * This daemon runs as root (deployed/started via su) and owns the sysfs write;
 * the app talks to it over a loopback TCP socket and never needs root.
 *
 * Protocol: each line is the 11-byte payload written to led_color, e.g.
 *   "7fff rrggbb\n"   (mode + space + RGB, 000000 = off)
 * The daemon validates the payload and writes it to the sysfs node. Any other
 * client may also drive the LED, which is the point (test tool).
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define LED_PATH "/sys/class/leds/multi_leds0/led_color"
#define LED_PORT 17482

static int WriteLed(const char* line) {
    char payload[12];  // "7fff rrggbb" (11 bytes) + NUL
    size_t n = 0;
    // Copy the raw payload verbatim (11 bytes, including the mode/color space)
    // so it matches exactly what the sysfs node expects.
    for (const char* p = line; *p && *p != '\n' && n < 11; p++) {
        payload[n++] = *p;
    }
    if (n != 11) {
        fprintf(stderr, "led_driver: bad payload (%zu bytes): %s", n, line);
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        char c = payload[i];
        int ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                 (c >= 'A' && c <= 'F') || c == ' ';
        if (!ok) {
            fprintf(stderr, "led_driver: non-hex payload: %s", line);
            return -1;
        }
    }
    payload[n] = '\0';
    int fd = open(LED_PATH, O_WRONLY);
    if (fd < 0) {
        fprintf(stderr, "led_driver: open %s: %s\n", LED_PATH, strerror(errno));
        return -1;
    }
    ssize_t w = write(fd, payload, n);
    close(fd);
    if (w != (ssize_t)n) {
        fprintf(stderr, "led_driver: short write (%zd/%zu): %s\n", w, n, strerror(errno));
        return -1;
    }
    return 0;
}

static void HandleClient(int cfd) {
    char buf[256];
    ssize_t got;
    size_t used = 0;
    while ((got = read(cfd, buf + used, sizeof(buf) - used - 1)) > 0) {
        used += (size_t)got;
        char* start = buf;
        for (;;) {
            char* nl = (char*)memchr(start, '\n', (buf + used) - start);
            if (nl == NULL) break;
            *nl = '\0';
            WriteLed(start);
            start = nl + 1;
        }
        size_t remaining = (size_t)((buf + used) - start);
        if (remaining > 0) memmove(buf, start, remaining);
        used = remaining;
        if (used >= sizeof(buf) - 1) used = 0;  // drop oversized garbage
    }
}

int main(void) {
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        fprintf(stderr, "led_driver: socket: %s\n", strerror(errno));
        return 1;
    }
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // loopback only
    addr.sin_port = htons(LED_PORT);
    if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "led_driver: bind 127.0.0.1:%d: %s\n", LED_PORT, strerror(errno));
        return 1;
    }
    if (listen(lfd, 4) < 0) {
        fprintf(stderr, "led_driver: listen: %s\n", strerror(errno));
        return 1;
    }
    fprintf(stderr, "led_driver: ready on 127.0.0.1:%d -> %s\n", LED_PORT, LED_PATH);

    for (;;) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "led_driver: accept: %s\n", strerror(errno));
            break;
        }
        HandleClient(cfd);
        close(cfd);
    }
    close(lfd);
    return 0;
}
