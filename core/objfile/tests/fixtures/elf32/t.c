#include <stdio.h>
#include <stdlib.h>
__thread int tv = 5;
extern int shared_v;
int main(int argc,char**argv){ printf("%d %d\n", tv, argc); return 0; }
