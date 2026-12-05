#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int __mac_syscall(const char *policy, int call, void *arg);
int sandbox_check(int pid, const char *operation, int type, ...);
int amfi_check_dyld_policy_self(uint64_t input_flags, uint64_t *output_flags);

int main(void)
{
    uint64_t out = 0xdeadbeef;
    int r = amfi_check_dyld_policy_self(0x0, &out);
    printf("amfi_check_dyld_policy_self(0) = %d, flags 0x%llx\n", r, (unsigned long long)out);
    out = 0xdeadbeef;
    r = amfi_check_dyld_policy_self(0xffffffffull, &out);
    printf("amfi_check_dyld_policy_self(ffffffff) = %d, flags 0x%llx\n", r, (unsigned long long)out);
    uint64_t args[4] = { 0xffffffffull, (uint64_t)(uintptr_t)&out, 0, 0 };
    out = 0xdeadbeef;
    errno = 0;
    r = __mac_syscall("AMFI", 0x5a, args);
    printf("__mac_syscall(AMFI, 0x5a) = %d errno %d, flags 0x%llx\n", r, errno, (unsigned long long)out);
    errno = 0;
    r = sandbox_check(0, NULL, 0);
    printf("sandbox_check(self, NULL) = %d errno %d\n", r, errno);
    return 0;
}
