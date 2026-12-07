/* OSDynLoad error results: a module that does not exist (Cemu answers
 * 0xFFFCFFE9; decaf-emu stops on this call, so only Cemu checks it). */
#include <coreinit/debug.h>
#include <coreinit/dynload.h>

int main(void)
{
    OSDynLoad_Module bad = NULL;
    uint32_t r = OSDynLoad_Acquire("nosuchmodule", &bad);
    OSReport("acquire missing: %x module %d\n", r, bad != NULL);
    return 0;
}
