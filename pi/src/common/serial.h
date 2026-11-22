/* UART access for the GNSS receiver. */
#ifndef SERIAL_H
#define SERIAL_H

/* Open dev as raw 8N1 @ 115200 with blocking writes. Returns fd or -1.
 * Non-tty paths (e.g. a FIFO for testing) are accepted as-is. */
int serial_open(const char *dev);

#endif
