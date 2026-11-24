/*
 * The native side of the IA-32 floating-point and SIMD known-answer tests:
 * as kat/runner.c, with the x87, MMX and SSE state of each record loaded by
 * FXRSTOR before the instruction and stored by FXSAVE after it, and the x87
 * environment by FNSTENV (whose last-instruction pointers and opcode
 * FXSAVE may leave out). Built for i386 Linux (zig cc -target
 * x86-linux-musl) and run by relift-cpu-x86-gen kat; see
 * cpus/x86/gen/README.md.
 */
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define MEM_BASE 0x10000000u
#define MEM_SIZE 1024u
#define CODE_BASE 0x20000000u

struct in {
	uint8_t code[16];
	uint32_t len;
	uint32_t regs[8];
	uint32_t eflags;
	uint8_t fx[512];
	uint8_t mem[MEM_SIZE];
};

struct out {
	uint32_t regs[8];
	uint32_t eflags;
	uint32_t sig;
	uint8_t fx[512];
	uint8_t env[28];
	uint8_t mem[MEM_SIZE];
};

uint32_t g_in[9];
uint32_t g_out[9];
uint32_t g_host_esp;
uint32_t g_code = CODE_BASE;
uint8_t g_fx_in[512] __attribute__((aligned(16)));
uint8_t g_fx_out[512] __attribute__((aligned(16)));
uint8_t g_env[28];

void enter(void);
void trailer(void);

__asm__(
	".text\n"
	".globl enter\n"
	"enter:\n"
	"  pushal\n"
	"  movl %esp, g_host_esp\n"
	"  fxrstor g_fx_in\n"
	"  pushl g_in+32\n"
	"  popfl\n"
	"  movl g_in+0, %eax\n"
	"  movl g_in+4, %ecx\n"
	"  movl g_in+8, %edx\n"
	"  movl g_in+12, %ebx\n"
	"  movl g_in+20, %ebp\n"
	"  movl g_in+24, %esi\n"
	"  movl g_in+28, %edi\n"
	"  movl g_in+16, %esp\n"
	"  jmp *g_code\n"
	".globl trailer\n"
	"trailer:\n"
	"  movl %eax, g_out+0\n"
	"  movl %ecx, g_out+4\n"
	"  movl %edx, g_out+8\n"
	"  movl %ebx, g_out+12\n"
	"  movl %esp, g_out+16\n"
	"  movl %ebp, g_out+20\n"
	"  movl %esi, g_out+24\n"
	"  movl %edi, g_out+28\n"
	"  movl g_host_esp, %esp\n"
	"  pushfl\n"
	"  popl g_out+32\n"
	"  fxsave g_fx_out\n"
	"  fnstenv g_env\n"
	"  fninit\n"
	"  cld\n"
	"  popal\n"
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
	uint8_t *mem = mmap((void *)MEM_BASE, 4096, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	uint8_t *code = mmap((void *)CODE_BASE, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
			     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (mem == MAP_FAILED || code == MAP_FAILED)
		return 2;
	static struct in r;
	while (fread(&r, sizeof r, 1, stdin) == 1) {
		static struct out o, prev;
		/* A context switch between the instruction and FNSTENV can clear
		 * the x87 pointers (the kernel's XRSTOR restores them as 0 while
		 * FSW.ES is 0 on AMD), so a record runs until two runs in a row
		 * agree. */
		for (int tries = 0; tries < 8; tries++) {
		memset(&o, 0, sizeof o);
		memset(code, 0xCC, 64);
		memcpy(code, r.code, r.len);
		uint8_t *j = code + r.len;
		int32_t rel = (int32_t)((uint32_t)(uintptr_t)trailer - ((uint32_t)(uintptr_t)j + 5));
		j[0] = 0xE9;
		memcpy(j + 1, &rel, 4);
		memset(mem, 0, 4096);
		memcpy(mem, r.mem, MEM_SIZE);
		memcpy(g_in, r.regs, 32);
		g_in[8] = r.eflags;
		memcpy(g_fx_in, r.fx, 512);
		g_sig = 0;
		if (sigsetjmp(g_jmp, 1) == 0) {
			enter();
			memcpy(o.regs, g_out, 32);
			o.eflags = g_out[8];
			memcpy(o.fx, g_fx_out, 512);
			memcpy(o.env, g_env, 28);
		} else {
			__asm__ volatile("fninit");
			memcpy(o.regs, r.regs, 32);
			o.eflags = r.eflags;
			memcpy(o.fx, r.fx, 512);
		}
		o.sig = (uint32_t)g_sig;
		memcpy(o.mem, mem, MEM_SIZE);
		if (tries > 0 && memcmp(&o, &prev, sizeof o) == 0)
			break;
		prev = o;
		}
		fwrite(&o, sizeof o, 1, stdout);
	}
	return 0;
}
