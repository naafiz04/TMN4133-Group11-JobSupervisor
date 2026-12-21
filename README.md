**JobSupervisor (TMN4133 System Programming - Group Project)**  
A Linux terminal tool that starts small lab jobs (simulated backup and report workloads),  
   
 shows their state, and lets staff pause, resume or stop them. It uses fork(), execv(),  
   
 waitpid(), kill(), sigaction() and pselect(). Every job it starts is reaped before exit.  
 **Repository:** 
 https://github.com/naafiz04/TMN4133-Group11-JobSupervisor
 **Group:11**   
 **Submitted commit / tag:**   
**Requirements**  
Linux (tested on Fedora Workstation 44, GCC 13.3.0), GCC, make (optional), ps (for the tests), Python 3 (only for tests/run_tests.py).  
**Build**  
Exact commands (the Makefile runs the same three):  
gcc -Wall -Wextra -O2 -o jobsupervisor supervisor.c jobs.c logger.c  
 gcc -Wall -Wextra -O2 -o workloads/backup workloads/backup.c  
 gcc -Wall -Wextra -O2 -o workloads/report workloads/report.c  
   
or make (and make clean). The build produces no warnings.  
**Run**  
Run everything from the project directory (the workloads are looked up in ./workloads).  

| **Mode** | **Command** |   
| Interactive menu | ./jobsupervisor |   
| Non-interactive script | ./jobsupervisor --script demo.jobs |   
   
**Menu**  
1) Start  2) List  3) Pause  4) Resume  5) Stop  6) Exit  
- **Start** asks for workload [seconds] [exit-code] [stubborn], for example backup 20 or report 5 3.  
- **Pause / Resume / Stop** ask for a job ID.  
- Typing Ctrl+C or end-of-file (Ctrl+D) also shuts down cleanly.  
**Script syntax (**--script FILE **, one command per line)**  
| | |  
|-|-|  
| **Command** | **Meaning** |   
| start <backup\|report> [seconds] [exit-code] [stubborn] | Start a job. Prints job ID and PID. |   
| list | Show ID, PID, workload, state and outcome (exit code or terminating signal). |   
| pause N / resume N / stop N | SIGSTOP / SIGCONT / SIGTERM to live job N. |   
| wait S | Wait S whole seconds (0-300) while child events are still collected. Ctrl+C interrupts it. |   
| exit | Clean up and end. End-of-file does the same. |   
   
Blank lines and lines starting with # are ignored. **An invalid line is reported and skipped; the script continues.**  
**Workloads (deterministic, finite)**  
| | | |  
|-|-|-|  
| **Name** | **Default length** | **Purpose** |   
| backup | 12 one-second steps | Simulated file backup |   
| report | 8 one-second steps | Simulated report generation |   
   
Optional arguments: seconds (1-600), final exit-code (0-255), and stubborn (ignore SIGTERM, to test the shutdown fallback).  
**Shutdown behaviour**  
Menu Exit, script exit/end-of-file, input end-of-file and Ctrl+C all do the same: stop accepting jobs, send SIGTERM  
   
 (plus SIGCONT for paused jobs) to live children, wait a **3 s grace period**, send  **SIGKILL only to the remaining children**,  
   
 reap everything, then write the final SHUTDOWN log line. Ctrl+C exits with status 130.  
**Log (**jobs.log **)**  
Appended across runs: YYYY-MM-DD HH:MM:SS MODE EVENT [job=N] [pid=P] detail. *_REQ events are signal **requests**;  
   
 PAUSED, RESUMED, EXIT, TERMINATED are **confirmed** state changes seen through waitpid().  
Environment variables: JOBSUP_LOG (log path, default jobs.log), JOBSUP_WORKLOAD_DIR (default ./workloads).  
**Tests**  
python3 tests/run_tests.py runs T1-T7 (plus T7b), acts as the "second terminal" (ps, SIGINT to the supervisor's process  
   
 group) and writes evidence/Txx.txt, evidence/Txx.log and evidence/results.json. Takes about 90 seconds.  
**Files**  
supervisor.c (main loop, signals, commands, shutdown) - jobs.c/.h (job table) - logger.c/.h (log) -  
   
 workloads/ (backup, report) - demo.jobs - Makefile - tests/.  
**Known limitations**  
- stop sends SIGTERM only; a job that ignores it is killed at shutdown (documented fallback), not by stop.  
- History is bounded to 32 job records; completed records free their active slot (max 4 live jobs).  
- Workload output shares the terminal, so it can appear between menu prompts.  
- Signals go to the child PID only (workloads do not fork). Fork failure is handled in code but was not exercised in the tests.  
- A second Ctrl+C during cleanup is ignored.  
