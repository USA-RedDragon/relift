#include "scalar.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
uint64_t scalar(unsigned, uint64_t, uint64_t);
int main(void)
{
    scalar_config cfg = {.size=sizeof cfg, .version=SCALAR_ABI};
    scalar_instance *s;
    assert(!scalar_open(&cfg,&s));
    double cases[]={0, -0.0, 8, -2.5, 0.5, 384, 192, 128};
    for (unsigned op=0;op<6;op++) {
        for (size_t i=0;i<sizeof cases/sizeof *cases;i++) {
            union { double d; uint64_t u; } x={.d=cases[i]};
            union { float f; uint32_t u; } a={.f=(float)cases[i]};
            uint64_t bits=op<2?x.u:a.u;
            for (unsigned j=0;j<2;j++) {
                uint64_t other=j?UINT64_MAX:0x3fc00000, got;
                uint64_t ref=scalar(op,bits,other);
                errno=123;
                assert(!scalar_call_scalar(s,op,bits,other,&got) && errno==123);
                if (ref!=got) fprintf(stderr,"op=%u case=%zu errno=%u ref=%#lx got=%#lx\n",op,i,j,ref,got);
                assert(ref==got);
            }
        }
    }
    assert(!scalar_close(s));
    puts("SysV: scalar libm results and guest errno match native calls");
}
