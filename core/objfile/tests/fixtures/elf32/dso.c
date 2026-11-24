#include <stdio.h>
__thread int tv = 5;
int counter = 1;
int (*fp)(const char*,...) = printf;
static int local_fn(int x){ return x+counter; }
int (*lp)(int) = local_fn;
int api(int a){ printf("%d\n", lp(a)+tv); return a; }
