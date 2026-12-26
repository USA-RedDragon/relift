extern int sceClibPrintf(const char *fmt, ...);
extern int sceCtrlPeekBufferPositive(int port, void *data, int count);
extern int sceKernelExitProcess(int status);

static unsigned int pad[4];

int module_start(unsigned int args, void *argp)
{
    (void)args;
    (void)argp;
    sceClibPrintf("before the missing import\n");
    sceCtrlPeekBufferPositive(0, pad, 1);
    sceClibPrintf("after the missing import\n");
    return sceKernelExitProcess(0);
}
