/* report - simulated report generation: default 8 one-second "sections" */
#include "workload_common.h"
int main(int argc, char **argv) { return run_workload("report", "section", 8, argc, argv); }
