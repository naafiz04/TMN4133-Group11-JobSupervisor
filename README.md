# JobSupervisor
 
A Linux terminal tool that starts short jobs, reports their state, and lets the operator pause, resume or stop them.
On exit, every job it started is terminated and reaped. Built in C with `fork()`, `exec`, `waitpid()`, `kill()` and `sigaction()`.
 
TMN4133 System Programming, Group 11 (LU3 Process Management, LU4 Signals).
| | |
|---|---|
| Repository | https://github.com/naafiz04/TMN4133-Group11-JobSupervisor (private) |
| Members | Chrisler Clarens Anak Candder
|   |Ameer Haeqal bin Mohd Zaky
|   |Mohd Naafiz bin Mohammad Idris
|   |Kamarul bin Buang
|   |Sylvester Sam Sibar
 
## Requirements
 
- Linux (tested on Fedora Workstation 44, GCC 16.2.1)
- `gcc`; `make` is optional
- `ps` and Python 3, only for the test suite
 
Install the toolchain if needed: `sudo dnf install gcc make` (Fedora) or `sudo apt install build-essential` (Ubuntu/Debian).

## Open a terminal in the project root
 
JobSupervisor is a terminal program. Build and run it from a terminal, not from an editor's Run button.
Open a terminal and go to the project root, the folder that contains `supervisor.c`:
 
```
cd path/to/JobSupervisor
ls
```
 
`ls` should list `supervisor.c`, `jobs.c`, `demo.jobs` and the `workloads` folder. In VS Code, open the project folder
(File > Open Folder) and press Ctrl+`; the integrated terminal opens in the project root. Every command in this README
is run from that terminal in that folder.

## Build
 
Run from the project root:
 
```
make
```
 
Equivalent commands without `make`:
 
```
gcc -Wall -Wextra -O2 -o jobsupervisor supervisor.c jobs.c logger.c
gcc -Wall -Wextra -O2 -o workloads/backup workloads/backup.c
gcc -Wall -Wextra -O2 -o workloads/report workloads/report.c
```
 
The build produces no warnings. Run `make clean` to remove the binaries.
 
## Usage
 
Run the program from the project root; workloads are loaded from `./workloads`.
 
```
./jobsupervisor                    # interactive menu
./jobsupervisor --script FILE      # non-interactive script
```
 
### Menu mode
 
| Option | Action | Input |
|--------|--------|-------|
| 1 Start | Start a job | `workload [seconds] [exit-code] [stubborn]`, e.g. `backup 20` |
| 2 List | Show all jobs | none |
| 3 Pause | Send SIGSTOP | job ID |
| 4 Resume | Send SIGCONT | job ID |
| 5 Stop | Send SIGTERM | job ID |
| 6 Exit | Clean up and quit | none |
 
Ctrl+C and Ctrl+D (end of input) also run the cleanup before exiting.
 
### Script mode
 
One command per line. Blank lines and lines starting with `#` are ignored.
 
| Command | Description |
|---------|-------------|
| `start <backup\|report> [seconds] [exit-code] [stubborn]` | Start a job; prints its job ID and PID |
| `list` | Show job ID, PID, workload, state and outcome |
| `pause N` / `resume N` / `stop N` | Control job N |
| `wait S` | Wait S seconds (0-300) while child events are still collected |
| `exit` | Clean up and end; end of file does the same |
 
An invalid line is reported and skipped; the script continues.
 
Example (`demo.jobs`):
 
```
start backup
list
pause 1
wait 1
list
resume 1
wait 1
stop 1
wait 1
list
exit
```
 
### Workloads
 
| Name | Default length | Simulates |
|------|----------------|-----------|
| `backup` | 12 s | File backup |
| `report` | 8 s | Report generation |
 
Optional arguments: `seconds` (1-600), `exit-code` (0-255, the status returned when the job ends), and `stubborn`
(ignore SIGTERM, for testing the shutdown fallback).
 
### Job states
 
| State | Meaning |
|-------|---------|
| Running / Paused | The job is alive |
| Exited | Finished normally; outcome shows `code=N` (`127` means exec failed) |
| Terminated | Ended by a signal; outcome shows the signal |
 
At most four jobs run at once. A fifth start is rejected; a finished job frees its slot.
 
## Shutdown behaviour
 
Menu Exit, script `exit` or end of file, end of input, and Ctrl+C all follow the same sequence:
 
1. Stop accepting new jobs.
2. Send SIGTERM to every live job (paused jobs also receive SIGCONT).
3. Wait up to 3 seconds.
4. Send SIGKILL only to jobs that are still alive.
5. Reap all children, then write the final `SHUTDOWN` log entry.
 
## Log
 
Events are appended to `jobs.log` in the working directory:
 
```
2026-12-08 10:30:01 CLI START job=1 pid=4120 workload=backup secs=12 exit=0
2026-12-08 10:30:04 CLI PAUSE_REQ job=1 pid=4120 request signal=SIGSTOP
2026-12-08 10:30:04 CLI PAUSED job=1 pid=4120 confirmed signal=SIGSTOP
2026-12-08 10:30:05 CLI SHUTDOWN remaining=0
```
 
Format: `date time MODE EVENT [job=N] [pid=P] detail`, where MODE is `MENU` or `CLI`. Events ending in `_REQ` are signal
requests; `PAUSED`, `RESUMED`, `EXIT` and `TERMINATED` are state changes confirmed through `waitpid()`.
 
Environment variables: `JOBSUP_LOG` (log path) and `JOBSUP_WORKLOAD_DIR` (workload directory).
 
## Verifying a job from a second terminal
 
```
ps -o pid,ppid,pgid,stat,cmd -p PID
```
 
`S` running, `T` paused, `Z` terminated but not reaped, no row means reaped.
 
## Tests
 
```
python3 tests/run_tests.py
```
 
Runs T1-T7b (about 90 seconds) and writes captures and logs to `evidence/`. Expected last line: `TOTAL: 18 / 18 passed`.
 
## Troubleshooting
 
| Symptom | Cause and fix |
|---------|---------------|
| `make: *** No targets specified and no makefile found` | Not in the project root, or `Makefile` missing. Use the `gcc` commands above. |
| Job exits at once with code 127 | Workloads not built or not in `./workloads`. Rebuild and run from the project root. |
| `Error: capacity reached` | Four jobs are already alive. Stop one or wait for one to finish. |
| `cannot open log` | Directory not writable. Set `JOBSUP_LOG` to a writable path. |
 
## Known limitations
 
- `stop` sends SIGTERM only. A job that ignores it is killed at shutdown by the fallback.
- Job history is limited to 32 records in memory.
- Workload output shares the terminal and can appear between menu prompts.
- Signals are sent to the job's own process; the workloads do not create child processes.
- A second Ctrl+C during cleanup is ignored.
- `fork()` failure is handled in code but was not exercised by the tests.
 
## Project layout
 
```
supervisor.c        main loop, signals, commands, shutdown
jobs.c, jobs.h      job table
logger.c, logger.h  timestamped log
workloads/          backup and report workloads
demo.jobs           example script
Makefile            build rules
tests/              test harness and report builder
```
