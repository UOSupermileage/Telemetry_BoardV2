/* Small helpers shared by every program: env config, time, I/O, logging. */
#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>
#include <stdio.h>

/* One line per call, flushed (stdout is line-buffered under systemd). */
#define log_msg(...) (printf(__VA_ARGS__), putchar('\n'))

const char *env_str(const char *name, const char *def);
int env_int(const char *name, int def);
double env_double(const char *name, double def);

double now(void);                              /* monotonic seconds */
int write_all(int fd, const void *buf, size_t n);

#endif
