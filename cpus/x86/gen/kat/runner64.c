/*
 * The native side of the x86-64 known-answer tests: runs one instruction per
 * record from stdin on this machine's CPU in 64-bit mode and writes the state
 * after it to stdout. Built for x86-64 Linux (zig cc -target
 * x86_64-linux-musl) and run by relift-cpu-x86-gen kat64; see
 * cpus/x86/gen/README.md.
 *
 * As runner.c, with sixteen 64-bit registers: a record is struct in, the
 * answer struct out. The instruction is copied to the executable page at
 * CODE_BASE and followed by an absolute jump back, so it must not branch.
 * The 4 KiB data page at MEM_BASE is the memory it may touch.
 */
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define MEM_BASE 0x10000000u
#define MEM_SIZE 256u
#define CODE_BASE 0x20000000u

struct in {
	uint8_t code[16];
	uint64_t len;
	uint64_t regs[16];
	uint64_t rflags;
	uint8_t mem[MEM_SIZE];
};

struct out {
	uint64_t regs[16];
	uint64_t rflags;
	uint64_t sig;
	uint8_t mem[MEM_SIZE];
};

uint64_t g_in[17];
uint64_t g_out[17];
uint64_t g_host_rsp;
uint64_t g_code = CODE_BASE;

void enter(void);
void trailer(void);

__asm__(
	".text\n"
	".globl enter\n"
	"enter:\n"
	"  pushq %rbx\n"
	"  pushq %rbp\n"
	"  pushq %r12\n"
	"  pushq %r13\n"
	"  pushq %r14\n"
	"  pushq %r15\n"
	"  movq %rsp, g_host_rsp(%rip)\n"
	"  pushq g_in+128(%rip)\n"
	"  popfq\n"
	"  movq g_in+0(%rip), %rax\n"
	"  movq g_in+8(%rip), %rcx\n"
	"  movq g_in+16(%rip), %rdx\n"
	"  movq g_in+24(%rip), %rbx\n"
	"  movq g_in+40(%rip), %rbp\n"
	"  movq g_in+48(%rip), %rsi\n"
	"  movq g_in+56(%rip), %rdi\n"
	"  movq g_in+64(%rip), %r8\n"
	"  movq g_in+72(%rip), %r9\n"
	"  movq g_in+80(%rip), %r10\n"
	"  movq g_in+88(%rip), %r11\n"
	"  movq g_in+96(%rip), %r12\n"
	"  movq g_in+104(%rip), %r13\n"
	"  movq g_in+112(%rip), %r14\n"
	"  movq g_in+120(%rip), %r15\n"
	"  movq g_in+32(%rip), %rsp\n"
	"  jmp *g_code(%rip)\n"
	".globl trailer\n"
	"trailer:\n"
	"  movq %rax, g_out+0(%rip)\n"
	"  movq %rcx, g_out+8(%rip)\n"
	"  movq %rdx, g_out+16(%rip)\n"
	"  movq %rbx, g_out+24(%rip)\n"
	"  movq %rsp, g_out+32(%rip)\n"
	"  movq %rbp, g_out+40(%rip)\n"
	"  movq %rsi, g_out+48(%rip)\n"
	"  movq %rdi, g_out+56(%rip)\n"
	"  movq %r8, g_out+64(%rip)\n"
	"  movq %r9, g_out+72(%rip)\n"
	"  movq %r10, g_out+80(%rip)\n"
	"  movq %r11, g_out+88(%rip)\n"
	"  movq %r12, g_out+96(%rip)\n"
	"  movq %r13, g_out+104(%rip)\n"
	"  movq %r14, g_out+112(%rip)\n"
	"  movq %r15, g_out+120(%rip)\n"
	"  movq g_host_rsp(%rip), %rsp\n"
	"  pushfq\n"
	"  popq g_out+128(%rip)\n"
	"  cld\n"
	"  popq %r15\n"
	"  popq %r14\n"
	"  popq %r13\n"
	"  popq %r12\n"
	"  popq %rbp\n"
	"  popq %rbx\n"
	"  ret\n");

static sigjmp_buf g_jmp;
static volatile int g_sig;

static void on_signal(int sig)
{
	g_sig = sig;
	siglongjmp(g_jmp, 1);
}

int main(void)
{
	static uint8_t altstack[65536];
	stack_t ss = {.ss_sp = altstack, .ss_size = sizeof altstack, .ss_flags = 0};
	sigaltstack(&ss, 0);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_signal;
	sa.sa_flags = SA_ONSTACK | SA_NODEFER;
	sigaction(SIGFPE, &sa, 0);
	sigaction(SIGSEGV, &sa, 0);
	sigaction(SIGILL, &sa, 0);
	sigaction(SIGBUS, &sa, 0);
	sigaction(SIGTRAP, &sa, 0);
	uint8_t *mem = mmap((void *)(uintptr_t)MEM_BASE, 4096, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	uint8_t *code = mmap((void *)(uintptr_t)CODE_BASE, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
			     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (mem == MAP_FAILED || code == MAP_FAILED)
		return 2;
	struct in r;
	while (fread(&r, sizeof r, 1, stdin) == 1) {
		struct out o;
		memset(code, 0xCC, 64);
		memcpy(code, r.code, r.len);
		uint8_t *j = code + r.len;
		uint64_t back = (uint64_t)(uintptr_t)trailer;
		j[0] = 0xFF;
		j[1] = 0x25;
		memset(j + 2, 0, 4);
		memcpy(j + 6, &back, 8);
		memset(mem, 0, 4096);
		memcpy(mem, r.mem, MEM_SIZE);
		memcpy(g_in, r.regs, 128);
		g_in[16] = r.rflags;
		g_sig = 0;
		if (sigsetjmp(g_jmp, 1) == 0) {
			enter();
			memcpy(o.regs, g_out, 128);
			o.rflags = g_out[16];
		} else {
			memcpy(o.regs, r.regs, 128);
			o.rflags = r.rflags;
		}
		o.sig = (uint64_t)g_sig;
		memcpy(o.mem, mem, MEM_SIZE);
		fwrite(&o, sizeof o, 1, stdout);
	}
	return 0;
}
