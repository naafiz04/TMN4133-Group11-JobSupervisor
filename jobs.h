/* jobs.h - job table for JobSupervisor (TMN4133 group project) */
#ifndef JOBS_H
#define JOBS_H

#include <stddef.h>
#include <sys/types.h>

#define MAX_ACTIVE  4    /* concurrent live (running or paused) jobs   */
#define MAX_HISTORY 32   /* bounded history of records kept in memory  */

typedef enum {
    JOB_RUNNING,
    JOB_PAUSED,
    JOB_EXITED,    /* completed: normal exit, exit_code is valid      */
    JOB_SIGNALED   /* completed: killed by a signal, term_sig valid   */
} job_state_t;

typedef struct {
    int         id;            /* unique within the session, starts at 1 */
    pid_t       pid;
    char        workload[16];
    job_state_t state;
    int         exit_code;
    int         term_sig;
} job_t;

void        jobs_init(void);
job_t      *jobs_add(pid_t pid, const char *workload);
job_t      *jobs_find_id(int id);
job_t      *jobs_find_pid(pid_t pid);
int         jobs_count(void);
job_t      *jobs_at(int index);
int         jobs_is_live(const job_t *j);
int         jobs_live_count(void);
const char *jobs_state_name(job_state_t s);
void        jobs_outcome(const job_t *j, char *buf, size_t n);
const char *sig_name(int sig);

#endif
