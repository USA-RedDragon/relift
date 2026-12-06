/* A program that runs its own language handler's unwind, as a statically linked CRT's __C_specific_handler
 * does (Unity's Mono): it reads the __except target from its own scope table and unwinds to it with
 * RtlUnwindEx. Lifted, the scope table holds the target's landing stub, which the runtime must take as the
 * guest address it stands for. */
#include <stdio.h>
#include <windows.h>

typedef struct {
    ULONG count;
    struct {
        ULONG begin, end, handler, target;
    } rec[1];
} scope_table;

static volatile int reached;

/* Unwinds from here to the __except block of the function that called it. */
static __declspec(noinline) void unwind_to_caller_except(void)
{
    CONTEXT ctx;
    RtlCaptureContext(&ctx);
    ULONG64 base;
    PVOID data;
    ULONG64 frame;
    PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, f, &ctx, &data, &frame, NULL);
    f = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
    data = NULL;
    RtlVirtualUnwind(UNW_FLAG_EHANDLER, base, ctx.Rip, f, &ctx, &data, &frame, NULL);
    if (!data) {
        printf("no handler data\n");
        return;
    }
    const scope_table *st = data;
    PVOID target = (PVOID)(base + st->rec[0].target);
    CONTEXT scratch;
    RtlUnwindEx((PVOID)frame, target, NULL, (PVOID)77, &scratch, NULL);
    printf("RtlUnwindEx returned\n");
}

static __declspec(noinline) int guarded(int n)
{
    int r = 0;
    __try {
        reached = n;
        unwind_to_caller_except();
        r = -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        r = 100 + reached;
    }
    return r;
}

int main(void)
{
    for (int i = 1; i <= 3; i++)
        printf("own unwind %d: %d\n", i, guarded(i));
    return 0;
}
