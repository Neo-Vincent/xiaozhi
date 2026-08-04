// Tiny i2c register read/write tool for debugging the R1 audio codecs
// (ES7243 at 0x11/0x12/0x13, AK7755 at 0x19 on bus 1). Needs root (/dev/i2c-N).
//
//   i2creg read <bus> <addr> <reg>
//   i2creg dump <bus> <addr> <count>     dump count registers from 0
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <errno.h>

static int rd(int bus, uint16_t addr, uint8_t reg, uint8_t* val) {
    char path[32];
    snprintf(path, sizeof(path), "/dev/i2c-%d", bus);
    int fd = open(path, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "open %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (ioctl(fd, I2C_SLAVE, addr) < 0) {
        fprintf(stderr, "i2c slave %02x: %s\n", addr, strerror(errno));
        close(fd);
        return -1;
    }
    // Try SMBus read byte first (works on more kernels), fall back to raw.
    struct i2c_smbus_ioctl_data sdata;
    union i2c_smbus_data udata;
    sdata.read_write = I2C_SMBUS_READ;
    sdata.command = reg;
    sdata.size = I2C_SMBUS_BYTE_DATA;
    sdata.data = &udata;
    if (ioctl(fd, I2C_SMBUS, &sdata) == 0) {
        *val = udata.byte;
        close(fd);
        return 0;
    }
    struct i2c_rdwr_ioctl_data msgset;
    struct i2c_msg msgs[2];
    msgs[0].addr = addr;
    msgs[0].flags = 0;
    msgs[0].len = 1;
    msgs[0].buf = &reg;
    msgs[1].addr = addr;
    msgs[1].flags = I2C_M_RD;
    msgs[1].len = 1;
    msgs[1].buf = val;
    msgset.msgs = msgs;
    msgset.nmsgs = 2;
    if (ioctl(fd, I2C_RDWR, &msgset) < 0) {
        fprintf(stderr, "i2c rd %02x@%02x: %s\n", addr, reg, strerror(errno));
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s dump <bus> <addr> <count>\n", argv[0]);
        return 1;
    }
    int bus = atoi(argv[2]);
    uint16_t addr = (uint16_t)strtoul(argv[3], NULL, 16);
    if (strcmp(argv[1], "dump") == 0) {
        int count = argc >= 5 ? atoi(argv[4]) : 16;
        for (int r = 0; r < count; r++) {
            uint8_t v = 0;
            if (rd(bus, addr, (uint8_t)r, &v) == 0) {
                printf("%02x: %02x\n", r, v);
            } else {
                printf("%02x: ERR\n", r);
                break;
            }
        }
    } else {
        fprintf(stderr, "unknown op %s\n", argv[1]);
        return 1;
    }
    return 0;
}
