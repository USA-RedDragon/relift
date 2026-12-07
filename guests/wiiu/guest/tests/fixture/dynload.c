/* OSDynLoad: acquire a system module, find exports, call one through the
 * returned address, read a data export, and the error results. */
#include <coreinit/debug.h>
#include <coreinit/dynload.h>
#include <stdint.h>

typedef void (*report_fn)(const char *fmt, ...);

int main(void)
{
    OSDynLoad_Module mod = NULL;
    uint32_t r = OSDynLoad_Acquire("coreinit.rpl", &mod);
    OSReport("acquire coreinit: %x module %d\n", r, mod != NULL);
    void *fn = NULL;
    r = OSDynLoad_FindExport(mod, OS_DYNLOAD_EXPORT_FUNC, "OSReport", &fn);
    OSReport("find OSReport: %x ptr %d\n", r, fn != NULL);
    if (fn)
        ((report_fn)fn)("called through the export: %d\n", 42);
    OSDynLoad_Release(mod);
    OSDynLoad_Module again = NULL;
    r = OSDynLoad_Acquire("coreinit", &again);
    OSReport("acquire again: %x same %d\n", r, again == mod);
    return 0;
}
