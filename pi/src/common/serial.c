#include "serial.h"

#include <fcntl.h>
#include <stdio.h>
#include <termios.h>
#include <unistd.h>

int serial_open(const char *dev)
{
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        perror(dev);
        return -1;
    }
    if (isatty(fd)) {
        /* Raw 8N1, no echo: echo would bounce NMEA back into the receiver. */
        struct termios t = {0};
        t.c_cflag = CS8 | CREAD | CLOCAL;
        cfsetispeed(&t, B115200);
        cfsetospeed(&t, B115200);
        tcsetattr(fd, TCSANOW, &t);
        tcflush(fd, TCIOFLUSH);
    }
    fcntl(fd, F_SETFL, 0); /* reads are gated by poll(); writes must not be partial */
    return fd;
}
