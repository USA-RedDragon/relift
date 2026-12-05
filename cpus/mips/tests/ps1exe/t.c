typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
static u32 gte_sqr(u32 a, u32 b, u32 c) {
    register u32 r10 __asm__("$8");
    __asm__ volatile(
        ".set noreorder\n"
        "mtc2 %1, $9\n"
        "mtc2 %2, $10\n"
        "mtc2 %3, $11\n"
        "nop\n"
        "nop\n"
        ".word 0x4a000028\n"
        "nop\n"
        "nop\n"
        "mfc2 %0, $25\n"
        "nop\n"
        ".set reorder\n"
        : "=r"(r10) : "r"(a), "r"(b), "r"(c));
    return r10;
}
static u32 sum_list(u32 *p) {
    u32 s = 0;
    while (p) { s += p[1]; p = (u32 *)p[0]; }
    return s;
}
u32 n[6];
int main(void) {
    n[0] = (u32)&n[2]; n[1] = 5;
    n[2] = (u32)&n[4]; n[3] = 7;
    n[4] = 0; n[5] = 11;
    u32 a = sum_list(n);
    u32 b = gte_sqr(30, 4, 9);
    OUT[0] = a;
    OUT[1] = b;
    OUT[2] = 0xC0FFEE;
    for (;;) {}
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
