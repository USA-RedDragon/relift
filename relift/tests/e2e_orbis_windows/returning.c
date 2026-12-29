extern unsigned long long (*frequency)(void);
extern void (*exit_result)(int);
volatile unsigned expected[16] = {1000000000};
void entry(void)
{
    unsigned long long actual = frequency();
    exit_result(actual == expected[0] ? 43 : 87);
    __builtin_trap();
}
