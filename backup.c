/* backup - simulated file backup: default 12 one-second "file copies" */
#include "workload_common.h"
int main(int argc, char **argv) { return run_workload("backup", "file copy", 12, argc, argv); }
