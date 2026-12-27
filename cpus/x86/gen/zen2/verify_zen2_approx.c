#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

uint32_t rl_x86_zen2_rcp_f32(uint32_t);
uint32_t rl_x86_zen2_rsqrt_f32(uint32_t);

int main(void)
{
    char line[2048];
    uint64_t cursor[2] = {0, 0};
    while (fgets(line, sizeof line, stdin)) {
        if (line[0] == 'D' && line[1] == ' ') return 2;
        if (line[0] != 'R' || line[1] != ' ') continue;
        unsigned op, mode;
        uint64_t first, n;
        uint32_t expected, step;
        if (sscanf(line, "R %x %x %" SCNx64 " %" SCNx64 " %" SCNx32 " %" SCNx32,
                   &op, &mode, &first, &n, &expected, &step) != 6 ||
            op > 1 || mode || first != cursor[op] || n == 0 || n > (UINT64_C(1) << 32) - first) return 2;
        uint32_t (*lookup)(uint32_t) = op ? rl_x86_zen2_rsqrt_f32 : rl_x86_zen2_rcp_f32;
        for (uint64_t i = 0; i < n; ++i) {
            uint32_t x = (uint32_t)(first + i);
            uint32_t actual = lookup(x);
            if (actual != expected) {
                fprintf(stderr, "op %u input %08" PRIx32 ": got %08" PRIx32 " expected %08" PRIx32 "\n",
                        op, x, actual, expected);
                return 1;
            }
            expected += step;
        }
        cursor[op] += n;
    }
    if (ferror(stdin) || cursor[0] != (UINT64_C(1) << 32) || cursor[1] != cursor[0]) return 2;
    printf("RCP and RSQRT: %" PRIu64 " inputs checked per C helper\n", cursor[0]);
    return 0;
}
