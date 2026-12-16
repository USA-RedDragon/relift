/* Non-Apple clang installations lack Darwin compiler-rt. Clang emits this
 * call for @available; our deployment targets all have libSystem's check. */
#include <stdbool.h>
#include <stdint.h>

struct rl_build_version {
    uint32_t platform;
    uint32_t version;
};

extern bool _availability_version_check(uint32_t count, const struct rl_build_version *versions);

int __isPlatformVersionAtLeast(uint32_t platform, uint32_t major, uint32_t minor, uint32_t patch) {
    const struct rl_build_version requested = {platform, (major << 16) | ((minor & 255) << 8) | (patch & 255)};
    return _availability_version_check(1, &requested);
}
