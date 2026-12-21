/* supervisor.c - JobSupervisor: Linux process management (LU3) and signals (LU4)
 *
 * Design summary
 *  - SIGCHLD and SIGINT are BLOCKED during normal execution. Their handlers only
 *    set a volatile sig_atomic_t flag. The main loop waits in pselect(), which
 *    atomically unblocks them, so a signal can never be lost between "check flag"
 *    and "go to sleep". pselect() returns EINTR and the main loop does the work.
 *  - All printing, logging and waitpid() happen in the main loop, never in a handler.
 *  - Children get their own process group (Ctrl+C does not reach them), stdin from
 *    /dev/null, and the original signal mask restored before exec.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "jobs.h"
#include "logger.h"

#define GRACE_MS     3000   /* SIGTERM grace period at shutdown                 */
#define KILL_WAIT_MS 2000   /* time allowed to reap after the SIGKILL fallback  */
#define CONFIRM_MS   1000   /* wait for a state change to be confirmed          */
#define MAX_SECS     600

static volatile sig_atomic_t got_chld;
static volatile sig_atomic_t got_int;
static sigset_t   orig_mask;          /* mask before we blocked SIGCHLD/SIGINT */
static int        shutting_down;
static int        prompt_active;      /* a prompt is on screen without newline  */
static int        quiet_events;       /* suppress [event] lines during awaits   */
static int        stdin_is_tty;
static const char *workload_dir = "./workloads";

/* ------------------------------------------------------------------ handlers */
static void on_sigchld(int sig) { (void)sig; got_chld = 1; }
static void on_sigint(int sig)  { (void)sig; got_int = 1; }

static void setup_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;                   /* no SA_RESTART: blocking calls see EINTR */

    sa.sa_handler = on_sigchld;
    if (sigaction(SIGCHLD, &sa, NULL) < 0) { perror("sigaction(SIGCHLD)"); exit(1); }
    sa.sa_handler = on_sigint;
    if (sigaction(SIGINT, &sa, NULL) < 0)  { perror("sigaction(SIGINT)");  exit(1); }

    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigaddset(&block, SIGINT);
    if (sigprocmask(SIG_BLOCK, &block, &orig_mask) < 0) { perror("sigprocmask"); exit(1); }
}

/* ------------------------------------------------------------------- helpers */
static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Sleep until fd is readable (fd >= 0), a signal arrives, or ms elapses (ms < 0:
 * no timeout). The signal mask is swapped atomically inside pselect().
 * Returns 1 readable, 0 timeout, -1 interrupted by a signal, -2 error.        */
static int wait_for(int fd, long ms)
{
    fd_set rfds;
    struct timespec ts, *tsp = NULL;
    FD_ZERO(&rfds);
    if (fd >= 0) FD_SET(fd, &rfds);
    if (ms >= 0) {
        ts.tv_sec = ms / 1000;
        ts.tv_nsec = (ms % 1000) * 1000000L;
        tsp = &ts;
    }
    int r = pselect(fd >= 0 ? fd + 1 : 0, fd >= 0 ? &rfds : NULL, NULL, NULL, tsp, &orig_mask);
    if (r < 0)
        return errno == EINTR ? -1 : (perror("pselect"), -2);
    return r > 0 ? 1 : 0;
}

static void async_print(const char *fmt, ...)
{
    if (quiet_events) return;
    va_list ap;
    if (prompt_active) putchar('\n');
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static void reject(const char *what, const char *fmt, ...)
{
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    printf("Error: %s\n", msg);
    log_event("ERROR", 0, 0, "cmd=\"%s\" reason=\"%s\"", what, msg);
}

static int parse_int(const char *s, long lo, long hi, int *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end != '\0' || v < lo || v > hi)
        return -1;
    *out = (int)v;
    return 0;
}

static int tokenize(char *s, char **tok, int max)
{
    int n = 0;
    char *save = NULL;
    for (char *t = strtok_r(s, " \t", &save); t && n < max; t = strtok_r(NULL, " \t", &save))
        tok[n++] = t;
    return n;
}

/* ------------------------------------------------- child status collection */
static void handle_status(pid_t pid, int st)
{
    job_t *j = jobs_find_pid(pid);
    if (!j) {
        log_event("UNKNOWN_CHILD", 0, pid, "reaped a child that is not in the job table");
        return;
    }
    if (WIFEXITED(st)) {
        j->state = JOB_EXITED;
        j->exit_code = WEXITSTATUS(st);
        log_event("EXIT", j->id, j->pid, "code=%d%s", j->exit_code,
                  j->exit_code == 127 ? " (exec failure or shell-style 127)" : "");
        async_print("[event] Job %d (PID %d) exited with code %d\n", j->id, (int)j->pid, j->exit_code);
    } else if (WIFSIGNALED(st)) {
        j->state = JOB_SIGNALED;
        j->term_sig = WTERMSIG(st);
        log_event("TERMINATED", j->id, j->pid, "signal=%s(%d)", sig_name(j->term_sig), j->term_sig);
        async_print("[event] Job %d (PID %d) terminated by %s\n", j->id, (int)j->pid, sig_name(j->term_sig));
    } else if (WIFSTOPPED(st)) {
        j->state = JOB_PAUSED;
        log_event("PAUSED", j->id, j->pid, "confirmed signal=%s", sig_name(WSTOPSIG(st)));
        async_print("[event] Job %d (PID %d) is paused\n", j->id, (int)j->pid);
    } else if (WIFCONTINUED(st)) {
        j->state = JOB_RUNNING;
        log_event("RESUMED", j->id, j->pid, "confirmed signal=SIGCONT");
        async_print("[event] Job %d (PID %d) is running again\n", j->id, (int)j->pid);
    }
}

/* One SIGCHLD can stand for several events, so loop until waitpid() says none. */
static void drain_children(void)
{
    for (;;) {
        int st;
        pid_t p = waitpid(-1, &st, WNOHANG | WUNTRACED | WCONTINUED);
        if (p > 0)
            handle_status(p, st);
        else if (p == 0)
            break;
        else if (errno == EINTR)
            continue;
        else {
            if (errno != ECHILD)
                perror("waitpid");
            break;
        }
    }
}

/* ------------------------------------------------------------------ shutdown */
static void shutdown_all(const char *reason)
{
    if (shutting_down) return;
    shutting_down = 1;            /* stop accepting new jobs */
    prompt_active = 0;
    drain_children();
    int live = jobs_live_count();
    log_event("SHUTDOWN_BEGIN", 0, 0, "reason=\"%s\" live=%d", reason, live);
    printf("Shutting down (%s): %d live job(s)\n", reason, live);

    for (int i = 0; i < jobs_count(); i++) {
        job_t *j = jobs_at(i);
        if (!jobs_is_live(j)) continue;
        int was_paused = (j->state == JOB_PAUSED);
        log_event("STOP_REQ", j->id, j->pid, "shutdown signal=SIGTERM%s", was_paused ? "+SIGCONT" : "");
        if (kill(j->pid, SIGTERM) < 0 && errno != ESRCH)
            log_event("FAILURE", j->id, j->pid, "kill(SIGTERM) failed: %s", strerror(errno));
        if (was_paused && kill(j->pid, SIGCONT) < 0 && errno != ESRCH)
            log_event("FAILURE", j->id, j->pid, "kill(SIGCONT) failed: %s", strerror(errno));
    }

    long deadline = now_ms() + GRACE_MS;
    while (jobs_live_count() > 0 && now_ms() < deadline) {
        long left = deadline - now_ms();
        wait_for(-1, left < 100 ? left : 100);
        got_int = 0;              /* repeated Ctrl+C is ignored while cleaning up */
        got_chld = 0;
        drain_children();
    }

    if (jobs_live_count() > 0) {  /* documented fallback: SIGKILL, only our own children */
        for (int i = 0; i < jobs_count(); i++) {
            job_t *j = jobs_at(i);
            if (!jobs_is_live(j)) continue;
            printf("Grace period over: sending SIGKILL to job %d (PID %d)\n", j->id, (int)j->pid);
            log_event("FALLBACK_KILL", j->id, j->pid, "ignored SIGTERM for %d ms; sending SIGKILL", GRACE_MS);
            if (kill(j->pid, SIGKILL) < 0 && errno != ESRCH)
                log_event("FAILURE", j->id, j->pid, "kill(SIGKILL) failed: %s", strerror(errno));
        }
        deadline = now_ms() + KILL_WAIT_MS;
        while (jobs_live_count() > 0 && now_ms() < deadline) {
            long left = deadline - now_ms();
            wait_for(-1, left < 100 ? left : 100);
            got_int = 0;
            got_chld = 0;
            drain_children();
        }
    }
    int remaining = jobs_live_count();
    log_event("SHUTDOWN", 0, 0, "remaining=%d", remaining);
    printf("Shutdown complete. Remaining jobs: %d.\n", remaining);
    fflush(stdout);
}

/* Called after every wake-up from pselect(). Handlers only set flags. */
static void poll_signals(void)
{
    if (got_chld) {
        got_chld = 0;
        drain_children();
    }
    if (got_int && !shutting_down) {
        got_int = 0;
        log_event("INTERRUPT", 0, 0, "SIGINT received");
        if (prompt_active) putchar('\n');
        printf("SIGINT received.\n");
        shutdown_all("SIGINT");
        log_close();
        exit(130);
    }
}

/* Deliver anything already pending, without waiting. */
static void poll_now(void)
{
    wait_for(-1, 0);
    poll_signals();
    drain_children();
}

/* Wait until a job leaves from_state (or dies if until_dead) or ms elapses. */
static void await_job(const job_t *j, job_state_t from, int until_dead, long ms)
{
    long deadline = now_ms() + ms;
    quiet_events = 1;
    for (;;) {
        int done = until_dead ? !jobs_is_live(j) : j->state != from;
        long left = deadline - now_ms();
        if (done || left <= 0) break;
        wait_for(-1, left);
        poll_signals();
    }
    quiet_events = 0;
}

/* --------------------------------------------------------------- line input */
static char   inbuf[1024];
static size_t inlen;
static int    stdin_eof;

/* Returns 1 with a line, 0 on end-of-file. A SIGINT never returns: poll_signals() exits. */
static int read_line(const char *prompt, char *out, size_t outsz)
{
    int prompted = 0;
    for (;;) {
        char *nl = memchr(inbuf, '\n', inlen);
        if (nl || (stdin_eof && inlen > 0)) {
            size_t n = nl ? (size_t)(nl - inbuf) : inlen;
            size_t c = n < outsz - 1 ? n : outsz - 1;
            memcpy(out, inbuf, c);
            out[c] = '\0';
            size_t used = nl ? n + 1 : n;
            memmove(inbuf, inbuf + used, inlen - used);
            inlen -= used;
            prompt_active = 0;
            if (!stdin_is_tty) printf("%s\n", out);   /* echo piped input for readable evidence */
            return 1;
        }
        if (inlen == sizeof inbuf) inlen = 0;          /* over-long line: discard */
        if (stdin_eof) { prompt_active = 0; if (!stdin_is_tty) putchar('\n'); return 0; }
        if (!prompted) {
            fputs(prompt, stdout);
            fflush(stdout);
            prompted = 1;
            prompt_active = 1;
        }
        int r = wait_for(0, -1);
        int had_chld = got_chld;
        poll_signals();                                 /* reap + print async events */
        if (had_chld && !quiet_events) prompted = 0;    /* redraw prompt after an event */
        if (r == 1) {
            ssize_t k = read(0, inbuf + inlen, sizeof inbuf - inlen);
            if (k < 0) {
                if (errno != EINTR) { perror("read"); stdin_eof = 1; }
            } else if (k == 0) {
                stdin_eof = 1;
            } else {
                inlen += (size_t)k;
            }
        }
    }
}

/* ------------------------------------------------------------------ commands */
static void cmd_start(char **tok, int ntok)
{
    char cmdline[64];
    snprintf(cmdline, sizeof cmdline, "start %s", ntok > 0 ? tok[0] : "");
    drain_children();
    if (shutting_down) { reject(cmdline, "shutting down; no new jobs"); return; }
    if (ntok < 1) { reject("start", "usage: start <backup|report> [seconds] [exit-code] [stubborn]"); return; }
    if (ntok > 4) { reject(cmdline, "too many arguments"); return; }
    if (strcmp(tok[0], "backup") != 0 && strcmp(tok[0], "report") != 0) {
        reject(cmdline, "unknown workload '%s' (use backup or report)", tok[0]);
        return;
    }
    int secs = strcmp(tok[0], "backup") == 0 ? 12 : 8, code = 0, stubborn = 0;
    if (ntok > 1 && parse_int(tok[1], 1, MAX_SECS, &secs) < 0) {
        reject(cmdline, "seconds must be an integer 1-%d", MAX_SECS); return;
    }
    if (ntok > 2 && parse_int(tok[2], 0, 255, &code) < 0) {
        reject(cmdline, "exit-code must be an integer 0-255"); return;
    }
    if (ntok > 3) {
        if (strcmp(tok[3], "stubborn") != 0) { reject(cmdline, "unknown option '%s'", tok[3]); return; }
        stubborn = 1;
    }
    if (jobs_live_count() >= MAX_ACTIVE) {
        reject(cmdline, "capacity reached: %d jobs already active", MAX_ACTIVE);
        return;
    }

    char path[256], s_secs[16], s_code[16];
    snprintf(path, sizeof path, "%s/%s", workload_dir, tok[0]);
    snprintf(s_secs, sizeof s_secs, "%d", secs);
    snprintf(s_code, sizeof s_code, "%d", code);
    char *argv[] = { path, s_secs, s_code, stubborn ? "stubborn" : NULL, NULL };

    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {                       /* check fork failure BEFORE registering */
        printf("Error: fork failed: %s\n", strerror(errno));
        log_event("FAILURE", 0, 0, "fork failed: %s", strerror(errno));
        return;
    }
    if (pid == 0) {                      /* ---- child ---- */
        setpgid(0, 0);                   /* own process group: immune to terminal Ctrl+C */
        sigprocmask(SIG_SETMASK, &orig_mask, NULL);   /* the mask survives exec: restore it */
        int nullfd = open("/dev/null", O_RDONLY);
        if (nullfd >= 0) { dup2(nullfd, 0); if (nullfd > 2) close(nullfd); }
        execv(path, argv);
        char msg[300];
        int n = snprintf(msg, sizeof msg, "jobsupervisor child: exec '%s' failed: %s\n", path, strerror(errno));
        if (n > 0) { ssize_t w = write(2, msg, (size_t)n); (void)w; }
        _exit(127);                      /* _exit: do not flush the parent's stdio copies */
    }
    /* ---- parent ---- */
    setpgid(pid, pid);                   /* also set here to avoid a race with the child */
    job_t *j = jobs_add(pid, tok[0]);    /* registered before SIGCHLD can be processed */
    if (!j) { reject(cmdline, "job table full"); return; }
    printf("Started job %d (PID %d) workload=%s\n", j->id, (int)pid, j->workload);
    log_event("START", j->id, pid, "workload=%s secs=%d exit=%d%s", j->workload, secs, code,
              stubborn ? " stubborn" : "");
}

static void cmd_list(void)
{
    drain_children();
    printf("%-3s %-7s %-9s %-11s %s\n", "ID", "PID", "WORKLOAD", "STATE", "OUTCOME");
    if (jobs_count() == 0) printf("(no jobs this session)\n");
    for (int i = 0; i < jobs_count(); i++) {
        const job_t *j = jobs_at(i);
        char out[32];
        jobs_outcome(j, out, sizeof out);
        printf("%-3d %-7d %-9s %-11s %s\n", j->id, (int)j->pid, j->workload, jobs_state_name(j->state), out);
    }
}

typedef enum { OP_PAUSE, OP_RESUME, OP_STOP } op_t;

static void cmd_job_op(op_t op, const char *idstr)
{
    const char *name = op == OP_PAUSE ? "pause" : op == OP_RESUME ? "resume" : "stop";
    char cmdline[64];
    snprintf(cmdline, sizeof cmdline, "%s %s", name, idstr ? idstr : "");
    int id;
    if (!idstr || parse_int(idstr, 1, 1000000, &id) < 0) {
        reject(cmdline, "%s needs a numeric job ID (e.g. %s 1)", name, name);
        return;
    }
    drain_children();                    /* reconcile: the child may have exited already */
    job_t *j = jobs_find_id(id);
    if (!j) { reject(cmdline, "no such job %d", id); return; }
    if (!jobs_is_live(j)) {
        char out[32];
        jobs_outcome(j, out, sizeof out);
        reject(cmdline, "job %d already completed (%s %s)", id, jobs_state_name(j->state), out);
        return;
    }
    if (op == OP_PAUSE && j->state != JOB_RUNNING) {
        reject(cmdline, "job %d is not running (state: %s)", id, jobs_state_name(j->state)); return;
    }
    if (op == OP_RESUME && j->state != JOB_PAUSED) {
        reject(cmdline, "job %d is not paused (state: %s)", id, jobs_state_name(j->state)); return;
    }

    int sig = op == OP_PAUSE ? SIGSTOP : op == OP_RESUME ? SIGCONT : SIGTERM;
    int was_paused = (j->state == JOB_PAUSED);
    log_event(op == OP_PAUSE ? "PAUSE_REQ" : op == OP_RESUME ? "RESUME_REQ" : "STOP_REQ",
              j->id, j->pid, "request signal=%s", sig_name(sig));
/* negative pid = signal the job's whole process group (set by setpgid at start) */
    if (kill(-j->pid, sig) < 0) {
    int e = errno;
        printf("Error: kill(%d, %s) failed: %s\n", (int)j->pid, sig_name(sig), strerror(e));
        log_event("FAILURE", j->id, j->pid, "kill(%s) failed: %s", sig_name(sig), strerror(e));
        drain_children();
        return;
    }
    if (op == OP_STOP && was_paused && kill(-j->pid, SIGCONT) < 0 && errno != ESRCH) {
        /* a stopped process only acts on SIGTERM after it is continued */
        log_event("FAILURE", j->id, j->pid, "kill(SIGCONT) failed: %s", strerror(errno));
    }
    printf("%s requested for job %d (%s sent)\n",
           op == OP_PAUSE ? "Pause" : op == OP_RESUME ? "Resume" : "Stop", j->id, sig_name(sig));

    char out[32];
    switch (op) {
    case OP_PAUSE:
        await_job(j, JOB_RUNNING, 0, CONFIRM_MS);
        if (j->state == JOB_PAUSED) printf("Job %d paused (confirmed by waitpid)\n", j->id);
        else if (!jobs_is_live(j)) printf("Job %d finished before the pause took effect\n", j->id);
        else printf("Job %d: pause not yet confirmed\n", j->id);
        break;
    case OP_RESUME:
        await_job(j, JOB_PAUSED, 0, CONFIRM_MS);
        if (j->state == JOB_RUNNING) printf("Job %d continued (confirmed by waitpid)\n", j->id);
        else if (!jobs_is_live(j)) printf("Job %d finished before the resume was observed\n", j->id);
        else printf("Job %d: resume not yet confirmed\n", j->id);
        break;
    case OP_STOP:
        await_job(j, JOB_RUNNING, 1, CONFIRM_MS);
        if (!jobs_is_live(j)) {
            jobs_outcome(j, out, sizeof out);
            printf("Job %d is gone: %s %s\n", j->id, jobs_state_name(j->state), out);
        } else {
            printf("Job %d still alive after SIGTERM (it may be ignoring it); it will be killed at shutdown\n", j->id);
        }
        break;
    }
}

static void cmd_wait(const char *arg)
{
    int secs;
    char cmdline[64];
    snprintf(cmdline, sizeof cmdline, "wait %s", arg ? arg : "");
    if (!arg || parse_int(arg, 0, 300, &secs) < 0) {
        reject(cmdline, "wait needs whole seconds 0-300");
        return;
    }
    long deadline = now_ms() + secs * 1000L;
    for (;;) {                           /* events are collected while we wait */
        long left = deadline - now_ms();
        if (left <= 0) break;
        wait_for(-1, left);
        poll_signals();
    }
}

/* -------------------------------------------------------------------- modes */
static void run_menu(void)
{
    char line[128], arg[128], *tok[8];
    for (;;) {
        printf("\n=== JobSupervisor ===\n1) Start  2) List  3) Pause  4) Resume  5) Stop  6) Exit\n");
        if (!read_line("Choice: ", line, sizeof line)) { shutdown_all("end of input"); return; }
        int ntok = tokenize(line, tok, 1), c;
        if (ntok == 0) continue;
        if (parse_int(tok[0], 1, 6, &c) < 0) {
            reject("menu", "invalid choice '%s' (enter 1-6)", tok[0]);
            continue;
        }
        switch (c) {
        case 1:
            if (!read_line("Workload [backup|report] [seconds] [exit-code] [stubborn]: ", arg, sizeof arg)) {
                shutdown_all("end of input"); return;
            }
            ntok = tokenize(arg, tok, 6);
            cmd_start(tok, ntok);
            break;
        case 2: cmd_list(); break;
        case 3: case 4: case 5:
            if (!read_line("Job ID: ", arg, sizeof arg)) { shutdown_all("end of input"); return; }
            ntok = tokenize(arg, tok, 2);
            cmd_job_op(c == 3 ? OP_PAUSE : c == 4 ? OP_RESUME : OP_STOP, ntok > 0 ? tok[0] : NULL);
            break;
        case 6: shutdown_all("menu exit"); return;
        }
    }
}

static int run_script(const char *path)
{
    FILE *f = fopen(path, "re");
    if (!f) {
        fprintf(stderr, "jobsupervisor: cannot open script '%s': %s\n", path, strerror(errno));
        log_event("FAILURE", 0, 0, "cannot open script '%s': %s", path, strerror(errno));
        return 1;
    }
    char line[256], copy[256], *tok[8];
    while (fgets(line, sizeof line, f)) {
        poll_now();                       /* deliver pending SIGCHLD / SIGINT */
        size_t len = strlen(line);
        if (len == sizeof line - 1 && line[len - 1] != '\n') {   /* over-long line */
            int ch;
            while ((ch = fgetc(f)) != '\n' && ch != EOF) ;
            reject("script", "line too long (skipped)");
            continue;
        }
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t'))
            line[--len] = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#') continue;
        printf("> %s\n", p);
        snprintf(copy, sizeof copy, "%s", p);
        int ntok = tokenize(copy, tok, 8);
        const char *v = tok[0];
        if (!strcmp(v, "start"))       cmd_start(tok + 1, ntok - 1);
        else if (!strcmp(v, "list"))   cmd_list();
        else if (!strcmp(v, "pause"))  cmd_job_op(OP_PAUSE, ntok > 1 ? tok[1] : NULL);
        else if (!strcmp(v, "resume")) cmd_job_op(OP_RESUME, ntok > 1 ? tok[1] : NULL);
        else if (!strcmp(v, "stop"))   cmd_job_op(OP_STOP, ntok > 1 ? tok[1] : NULL);
        else if (!strcmp(v, "wait"))   cmd_wait(ntok > 1 ? tok[1] : NULL);
        else if (!strcmp(v, "exit")) { fclose(f); shutdown_all("script exit"); return 0; }
        else reject(p, "unknown command '%s' (line skipped)", v);   /* invalid lines are skipped */
    }
    fclose(f);
    shutdown_all("end of script");        /* end-of-file triggers cleanup too */
    return 0;
}

int main(int argc, char **argv)
{
    const char *script = NULL;
    if (argc == 3 && strcmp(argv[1], "--script") == 0) script = argv[2];
    else if (argc != 1) {
        fprintf(stderr, "usage: %s                 (interactive menu)\n       %s --script FILE    (non-interactive session)\n", argv[0], argv[0]);
        return 2;
    }
    if (getenv("JOBSUP_WORKLOAD_DIR")) workload_dir = getenv("JOBSUP_WORKLOAD_DIR");
    const char *logpath = getenv("JOBSUP_LOG") ? getenv("JOBSUP_LOG") : "jobs.log";

    stdin_is_tty = isatty(0);
    setvbuf(stdout, NULL, _IOLBF, 0);
    log_open(logpath);                    /* failure is reported; supervision continues */
    log_set_mode(script ? "CLI" : "MENU");
    jobs_init();
    setup_signals();

    int rc = 0;
    if (script) rc = run_script(script);
    else run_menu();
    log_close();
    return rc;
}
