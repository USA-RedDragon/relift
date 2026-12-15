/* Native provider for the same events.dll import the ELF host services. */
#include <stdint.h>
static unsigned n;
static uint64_t log_[32];
static int refuse = 1;
__declspec(dllexport) uint64_t event(uint64_t value)
{
    if (n < 32)
        log_[n] = value;
    ++n;
    return !(refuse && value / 100 == 201);
}
__declspec(dllexport) unsigned take_events(uint64_t *out)
{
    unsigned count = n;
    for (unsigned i = 0; i < n && i < 32; ++i)
        out[i] = log_[i];
    n = 0;
    refuse = 0;
    return count;
}
