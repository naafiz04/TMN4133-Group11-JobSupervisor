/* jobs.c - job table: records survive completion (bounded history) */
#define _GNU_SOURCE
#include "jobs.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

static job_t table[MAX_HISTORY];
static int   count;
static int   next_id = 1;

void jobs_init(void)
{
    memset(table, 0, sizeof table);
    count = 0;
    next_id = 1;
}

int jobs_is_live(const job_t *j)
{
    return j->state == JOB_RUNNING || j->state == JOB_PAUSED;
}

/* Drop the oldest completed record to make room. Live jobs are never
 * dropped; at most MAX_ACTIVE (4) are live so a completed one exists. */
static void drop_oldest_completed(void)
{
    for (int i = 0; i < count; i++) {
        if (!jobs_is_live(&table[i])) {
            memmove(&table[i], &table[i + 1],
                    (size_t)(count - i - 1) * sizeof table[0]);
            count--;
            return;
        }
    }
}

job_t *jobs_add(pid_t pid, const char *workload)
{
    if (count == MAX_HISTORY)
        drop_oldest_completed();
    if (count == MAX_HISTORY)
        return NULL;
    job_t *j = &table[count++];
    memset(j, 0, sizeof *j);
    j->id = next_id++;           /* only consumed after a successful fork */
    j->pid = pid;
    snprintf(j->workload, sizeof j->workload, "%s", workload);
    j->state = JOB_RUNNING;
    return j;
}

job_t *jobs_find_id(int id)
{
    for (int i = 0; i < count; i++)
        if (table[i].id == id)
            return &table[i];
    return NULL;
}

job_t *jobs_find_pid(pid_t pid)
{
    for (int i = 0; i < count; i++)
        if (table[i].pid == pid)
            return &table[i];
      return NULL;
}

int jobs_count(void) { return count; }

job_t *jobs_at(int index)
{
    return (index >= 0 && index < count) ? &table[index] : NULL;
}

int jobs_live_count(void)
{
    int n = 0;
    for (int i = 0; i < count; i++)
        if (jobs_is_live(&table[i]))
            n++;
    return n;
}

const char *jobs_state_name(job_state_t s)
{
    switch (s) {
    case JOB_RUNNING:  return "Running";
    case JOB_PAUSED:   return "Paused";
    case JOB_EXITED:   return "Exited";
    case JOB_SIGNALED: return "Terminated";
    }
    return "?";
}

const char *sig_name(int sig)
{
    static char buf[16];
    const char *a = sigabbrev_np(sig);
    if (a) {
        snprintf(buf, sizeof buf, "SIG%s", a);
        return buf;
    }
    snprintf(buf, sizeof buf, "signal %d", sig);
    return buf;
}

void jobs_outcome(const job_t *j, char *buf, size_t n)
{
    switch (j->state) {
    case JOB_EXITED:   snprintf(buf, n, "code=%d", j->exit_code); break;
    case JOB_SIGNALED: snprintf(buf, n, "%s", sig_name(j->term_sig)); break;
    default:           snprintf(buf, n, "-"); break;
    }
}
