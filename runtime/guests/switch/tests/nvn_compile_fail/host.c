#include "nvn_memory.h"
#include "nvn_priv.h"

void host_destination(uint8_t *host)
{
    nvn_st8(host, 0, 1);
}
