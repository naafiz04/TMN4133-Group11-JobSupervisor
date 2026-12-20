/* logger.h - timestamped, append-only event log (jobs.log) */
#ifndef LOGGER_H
#define LOGGER_H

#include <sys/types.h>

int  log_open(const char *path);
void log_set_mode(const char *mode);   /* "MENU" or "CLI" */
/* job <= 0 / pid <= 0 omit those fields. detail is mandatory. */
void log_event(const char *event, int job, pid_t pid, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
void log_close(void);

#endif
