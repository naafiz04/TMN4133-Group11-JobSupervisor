/* logger.c - format: "YYYY-MM-DD HH:MM:SS MODE EVENT [job=N] [pid=P] detail" */
#define _POSIX_C_SOURCE 200809L
#include "logger.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static FILE       *lf;
static const char *mode = "CLI";
static int         warned_closed;

int log_open(const char *path)
{
    lf = fopen(path, "ae");      /* append; close-on-exec so children do not inherit it */
    if (!lf) {
        fprintf(stderr, "jobsupervisor: cannot open log '%s': %s\n",
                path, strerror(errno));
        return -1;
    }
    setvbuf(lf, NULL, _IOLBF, 0);
    return 0;
}

void log_set_mode(const char *m) { mode = m; }

void log_event(const char *event, int job, pid_t pid, const char *fmt, ...)
{
    char ts[32], detail[256], line[400];
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(detail, sizeof detail, fmt, ap);
    va_end(ap);

    int n = snprintf(line, sizeof line, "%s %s %s", ts, mode, event);
    if (job > 0 && n < (int)sizeof line)
        n += snprintf(line + n, sizeof line - (size_t)n, " job=%d", job);
    if (pid > 0 && n < (int)sizeof line)
        n += snprintf(line + n, sizeof line - (size_t)n, " pid=%d", (int)pid);
    if (n < (int)sizeof line)
        snprintf(line + n, sizeof line - (size_t)n, " %s", detail);

    if (!lf) {
        if (!warned_closed) {
            fprintf(stderr, "jobsupervisor: warning: log file not open; events are not being recorded\n");
            warned_closed = 1;
        }
        return;
    }
    if (fprintf(lf, "%s\n", line) < 0 || fflush(lf) != 0) {
        fprintf(stderr, "jobsupervisor: log write failed: %s\n", strerror(errno));
        clearerr(lf);
    }
}

void log_close(void)
{
    if (lf && fclose(lf) != 0)
        fprintf(stderr, "jobsupervisor: log close failed: %s\n", strerror(errno));
    lf = NULL;
}
