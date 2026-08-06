// led_probe - tiny test client: connect to the led_driver daemon and send one
// payload. Exits 0 on success. Used to verify SELinux allows the app domain to
// reach the daemon over loopback TCP.
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(17482);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "connect failed: %s\n", strerror(errno));
        return 1;
    }
    const char* payload = "7fff 00ff00\n";
    ssize_t w = write(fd, payload, strlen(payload));
    fprintf(stderr, "sent %zd bytes\n", w);
    close(fd);
    return 0;
}
