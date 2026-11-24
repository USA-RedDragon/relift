/*
 * The native side of the IA-32 known-answer tests: runs one instruction per
 * record from stdin on this machine's CPU and writes the state after it to
 * stdout. Built for i386 Linux (zig cc -target x86-linux-musl) and run by
 * relift-cpu-x86-gen kat; see cpus/x86/gen/README.md.
 *
 * A record is struct in; the answer struct out. The instruction is copied to
 * an executable page and followed by a jump back, so it must not branch. The
 * 4 KiB data page at MEM_BASE is the memory the instruction may touch; its
 * first MEM_SIZE bytes are given and returned. A signal the instruction
 * raises (SIGFPE, SIGSEGV, SIGILL, SIGBUS, SIGTRAP) is returned as sig, with the
 * state as it was before the instruction.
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
	uint32_t len;
	uint32_t regs[8];
	uint32_t eflags;
	uint8_t mem[MEM_SIZE];
};

struct out {
	uint32_t regs[8];
	uint32_t eflags;
	uint32_t sig;
	uint8_t mem[MEM_SIZE];
};

uint32_t g_in[9];
uint32_t g_out[9];
uint32_t g_host_esp;
uint32_t g_code = CODE_BASE;

void enter(void);
void trailer(void);

__asm__(
	".text\n"
	".globl enter\n"
	"enter:\n"
	"  pushal\n"
	"  movl %esp, g_host_esp\n"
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
	struct in r;
	while (fread(&r, sizeof r, 1, stdin) == 1) {
		struct out o;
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
		g_sig = 0;
		if (sigsetjmp(g_jmp, 1) == 0) {
			enter();
			memcpy(o.regs, g_out, 32);
			o.eflags = g_out[8];
		} else {
			memcpy(o.regs, r.regs, 32);
			o.eflags = r.eflags;
		}
		o.sig = (uint32_t)g_sig;
		memcpy(o.mem, mem, MEM_SIZE);
		fwrite(&o, sizeof o, 1, stdout);
	}
	return 0;
}
