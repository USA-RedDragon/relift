/* The fourth test DOL: a libogc program, linked with libogc's start-up
 * (crt0, SYS_Init, the exception vectors, the threads), that prints
 * through SYS_STDIO_Report (stdout to the IPL chip's debug UART) and
 * stops in `b .`. No video: VIDEO_Init is never called. Built by build.sh. */

#include <gccore.h>
#include <stdio.h>

int main(void)
{
	int i;
	SYS_STDIO_Report(true);
	printf("relift gc libogc hello\n");
	for (i = 1; i <= 3; i++)
		printf("line %d of 3\n", i);
	printf("the end\n");
	for (;;)
		__asm__ volatile("b .");
}
