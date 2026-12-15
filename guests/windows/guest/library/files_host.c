#include "fileprobe.h"
#include <stdio.h>
int main(void)
{
    fileprobe_config cfg = {.size = sizeof cfg, .version = FILEPROBE_ABI};
    fileprobe_instance *inst;
    uint64_t result = 0;
    cfg.drive_c = "missing";
    if (fileprobe_open(&cfg, &inst) != FILEPROBE_ARGUMENT)
        return 1;
    cfg.drive_c = NULL;
    if (fileprobe_open(&cfg, &inst) || fileprobe_call_run(inst, &result) || result != 1 || fileprobe_close(inst))
        return 1;
    cfg.drive_c = "drive";
    int rc = fileprobe_open(&cfg, &inst);
    if (!rc) {
        rc = fileprobe_call_run(inst, &result);
        rc |= fileprobe_close(inst);
    }
    printf("Win64 files: status %d result %llu\n", rc, (unsigned long long)result);
    return rc || result != 42;
}
