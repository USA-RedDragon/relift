#include "pair.h"
#include <stdio.h>
int main(void)
{
    pair_config cfg = {.size = sizeof cfg, .version = PAIR_ABI};
    pair_instance *p;
    uint64_t result = 0;
    int rc = pair_open(&cfg, &p);
    if (rc)
        return rc;
    rc = pair_call_run(p, &result);
    printf("two DLLs: status %d result %llu\n", rc, (unsigned long long)result);
    return pair_close(p) || rc || result != 42;
}
