/* Integer instructions without a generated template: RET imm16, PUSHA, POPA, XLAT, LES, LDS, SHLD, SHRD, string ops. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

__attribute__((stdcall)) int callee_pops_8(int a, int b);
__asm__(".text\n.globl callee_pops_8\n.type callee_pops_8,@function\ncallee_pops_8:\n\tmovl 4(%esp), %eax\n\taddl 8(%esp), %eax\n\tret $8\n");

static uint32_t out[8];

static uint32_t pusha_popa(void)
{
    __asm__ volatile("movl $1, %%eax\n\tmovl $2, %%ecx\n\tmovl $3, %%edx\n\tmovl $4, %%ebx\n\tmovl $7, %%esi\n\tmovl $8, %%edi\n\t"
                     "pushal\n\tmovl $0, %%eax\n\tmovl $0, %%ecx\n\tmovl $0, %%edx\n\tmovl $0, %%ebx\n\tmovl $0, %%esi\n\tmovl $0, %%edi\n\tpopal\n\t"
                     "movl %%eax, %0\n\tmovl %%ecx, %1\n\tmovl %%edx, %2\n\tmovl %%ebx, %3\n\tmovl %%esi, %4\n\tmovl %%edi, %5"
                     : "=m"(out[0]), "=m"(out[1]), "=m"(out[2]), "=m"(out[3]), "=m"(out[4]), "=m"(out[5])
                     :
                     : "eax", "ecx", "edx", "ebx", "esi", "edi", "memory");
    uint32_t sum = 0;
    for (int i = 0; i < 6; i++)
        sum = sum * 10 + out[i];
    return sum;
}

int main(void)
{
    printf("ret imm16: %d\n", callee_pops_8(30, 12));
    printf("pusha/popa: %u\n", pusha_popa());
    static const unsigned char table[256] = { [3] = 77, [10] = 200, [255] = 9 };
    unsigned char al;
    __asm__ volatile("xlatb" : "=a"(al) : "0"(10), "b"(table));
    unsigned char al2;
    __asm__ volatile("xlatb" : "=a"(al2) : "0"(255), "b"(table));
    printf("xlat: %u %u\n", al, al2);
    struct {
        uint32_t off;
        uint16_t sel;
    } __attribute__((packed)) fp = { 0x12345678u, 0x2b };
    uint32_t reg;
    uint16_t before, after;
    __asm__ volatile("movw %%ds, %0" : "=r"(before));
    __asm__ volatile("ldsl %2, %1\n\tmovw %%ds, %0" : "=r"(after), "=r"(reg) : "m"(fp));
    printf("lds: %08x ds same %d\n", reg, before == after);
    __asm__ volatile("lesl %1, %0" : "=r"(reg) : "m"(fp));
    printf("les: %08x\n", reg);
    uint32_t hi = 0xdeadbeef, lo = 0x12345678, r1, r2, r3, r4;
    __asm__ volatile("movl %2, %0\n\tshldl $5, %3, %0" : "=&r"(r1) : "0"(hi), "r"(hi), "r"(lo));
    __asm__ volatile("movl %2, %0\n\tshrdl $9, %3, %0" : "=&r"(r2) : "0"(hi), "r"(hi), "r"(lo));
    __asm__ volatile("movb $13, %%cl\n\tmovl %2, %0\n\tshldl %%cl, %3, %0" : "=&r"(r3) : "0"(hi), "r"(hi), "r"(lo) : "ecx");
    __asm__ volatile("movb $27, %%cl\n\tmovl %2, %0\n\tshrdl %%cl, %3, %0" : "=&r"(r4) : "0"(hi), "r"(hi), "r"(lo) : "ecx");
    printf("shld/shrd: %08x %08x %08x %08x\n", r1, r2, r3, r4);
    char a[40] = "the quick brown fox jumps over", b[40];
    memset(b, 0, sizeof b);
    memcpy(b, a, 31);
    printf("strings: %s %d %d\n", b, memcmp(a, b, 31), (int)strlen(b));
    char c[16];
    memset(c, 'z', 15);
    c[15] = 0;
    memmove(c + 1, c, 8);
    printf("%s %d\n", c, strcmp("abc", "abd") < 0);
    return 0;
}
