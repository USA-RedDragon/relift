extern void (*exit_result)(int);
volatile unsigned initial=1, limit=23;
__attribute__((noinline)) unsigned mix(unsigned a,unsigned b) {
    switch(a&7){
    case 0:return b+9;case 1:return b*b;case 2:return b-13;case 3:return b*7;
    case 4:return (b<<3)^19;case 5:return b^90;case 6:return b>>3;default:return b%3;
    }
}
void entry(void){
    unsigned x=initial;
    for(unsigned i=0;i<limit;i++)x=mix(i,x);
    exit_result((int)(x&63)+1);
    __builtin_unreachable();
}
