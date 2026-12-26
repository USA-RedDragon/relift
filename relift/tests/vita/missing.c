extern int sceClibPrintf(const char *fmt, ...);
extern int sceGxmInitialize(const void *params);
extern int sceKernelExitProcess(int status);

static unsigned int params[5];

int module_start(unsigned int args, void *argp)
{
    (void)args;
    (void)argp;
    sceClibPrintf("before the missing import\n");
    sceGxmInitialize(params);
    sceClibPrintf("after the missing import\n");
    return sceKernelExitProcess(0);
}
