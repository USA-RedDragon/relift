/* coverage: windows/runtime exc.raiseexception */
/* Structured exception handling: __try/__except and __finally around RaiseException, nested, and through a callback. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#define MY_CODE 0xE0001234u

static int filter(unsigned code, int want)
{
    printf("filter sees %08x\n", code);
    return code == (unsigned)want ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static void raise_it(int depth)
{
    if (depth == 0)
        RaiseException(MY_CODE, 0, 0, NULL);
    raise_it(depth - 1);
}

static int finally_runs;

static void with_finally(void)
{
    __try {
        raise_it(3);
    } __finally {
        finally_runs++;
        printf("finally ran\n");
    }
}

/* coverage: windows/runtime exc.throw-through-callback */
static int cmp_raise(const void *a, const void *b)
{
    (void)a;
    (void)b;
    RaiseException(MY_CODE + 1, 0, 0, NULL);
    return 0;
}

int main(void)
{
    __try {
        raise_it(5);
        printf("not reached\n");
    } __except (filter(GetExceptionCode(), MY_CODE)) {
        printf("caught %08lx\n", GetExceptionCode());
    }
    __try {
        __try {
            with_finally();
        } __except (filter(GetExceptionCode(), 0)) {
            printf("wrong handler\n");
        }
    } __except (filter(GetExceptionCode(), MY_CODE)) {
        printf("outer caught, finally runs %d\n", finally_runs);
    }
    int v[4] = { 3, 1, 2, 0 };
    __try {
        qsort(v, 4, sizeof v[0], cmp_raise);
    } __except (filter(GetExceptionCode(), MY_CODE + 1)) {
        printf("caught across qsort\n");
    }
    ULONG_PTR args[2] = { 7, 9 };
    __try {
        RaiseException(MY_CODE + 2, 0, 2, args);
    } __except (GetExceptionInformation()->ExceptionRecord->NumberParameters == 2 ? EXCEPTION_EXECUTE_HANDLER
                                                                                   : EXCEPTION_CONTINUE_SEARCH) {
        printf("parameters passed\n");
    }
    printf("done\n");
    return 0;
}
