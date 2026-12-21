/* workload_common.h - shared driver for the two supplied, deterministic workloads.
 * Usage: <workload> [seconds] [exit_code] [stubborn]
 *   seconds    finite run length in 1-second steps (default per workload)
 *   exit_code  value returned at the end (default 0)
 *   stubborn   ignore SIGTERM (used to test the shutdown fallback)       */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void one_second(void)
{
    struct timespec ts = { 1, 0 };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

static int run_workload(const char *name, const char *unit, int default_secs,
                        int argc, char **argv)
{
    int secs = default_secs, code = 0, stubborn = 0;
    if (argc > 1) secs = atoi(argv[1]);
    if (argc > 2) code = atoi(argv[2]);
    if (argc > 3 && strcmp(argv[3], "stubborn") == 0) stubborn = 1;
    if (secs < 1) secs = 1;

    if (stubborn) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_IGN;
        sigaction(SIGTERM, &sa, NULL);
    }
    printf("[%s pid=%d] started: %d %s(s), final exit code %d%s\n",
           name, (int)getpid(), secs, unit, code, stubborn ? ", ignoring SIGTERM" : "");
    fflush(stdout);
    for (int i = 1; i <= secs; i++) {
        one_second();
        if (i == secs / 2 && secs > 1) {
            printf("[%s pid=%d] progress: %d/%d %s(s)\n", name, (int)getpid(), i, secs, unit);
            fflush(stdout);
        }
    }
    printf("[%s pid=%d] finished\n", name, (int)getpid());
    fflush(stdout);
    return code;
}
