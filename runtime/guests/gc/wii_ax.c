/** @file wii_ax.c
 * @brief Wii AX command list decoding.
 */
#include "wii_ax.h"
#include "gc_int.h"

enum ax_wire_format { AX_UNKNOWN, AX_SPLIT_PB, AX_INLINE_PB_FIXED_VOLUME, AX_INLINE_PB };

static enum ax_wire_format ax_format(uint32_t hash)
{
    switch (hash) {
    case 0xfa450138:
    case 0x7699af32:
        return AX_SPLIT_PB;
    case 0xd9c4bf34:
        return AX_INLINE_PB_FIXED_VOLUME;
    case 0xadbc06bd:
    case 0x347112ba:
    case 0x4cc52064:
        return AX_INLINE_PB;
    default:
        return AX_UNKNOWN;
    }
}

bool rl_wii_ax_known(uint32_t hash)
{
    return ax_format(hash) != AX_UNKNOWN;
}

static bool ax_walk(rl_gc *m, rl_wii_ax *ax, enum ax_wire_format format,
                    const uint16_t *list, unsigned words, unsigned *replies)
{
    static const uint8_t width[] = {
        [0] = 2, [1] = 2, [2] = 2, [3] = 2, [4] = 2, /* Address only. */
        [5] = 5, [6] = 5, [7] = 5,                     /* Volume and two addresses. */
        [8] = 13, [9] = 13,                            /* Volume and six addresses. */
        [10] = 4,                                      /* Threshold, release, table address. */
        [11] = 5, [12] = 5,                            /* Volume, surround, stereo. */
        [13] = 8,                                      /* Four remote output addresses. */
    };
    enum { PROCESS = 4, OUTPUT = 11, OUTPUT_DPL2 = 12, END = 14 };
    bool split_pb = format == AX_SPLIT_PB;
    uint32_t pb = 0;
    for (unsigned i = 0; i < words;) {
        unsigned wire_op = list[i++];
        bool set_pb = split_pb && wire_op == PROCESS;
        unsigned op = wire_op - (split_pb && wire_op > PROCESS);
        if (op == END)
            return true;
        if (op >= sizeof width / sizeof *width)
            return false;
        bool fixed_volume = format != AX_INLINE_PB && (op == OUTPUT || op == OUTPUT_DPL2);
        unsigned n = split_pb && op == PROCESS && !set_pb ? 0 : width[op] - fixed_volume;
        if (n > words - i)
            return false;
        const uint16_t *args = list + i;
        i += n;
        if (replies) {
            if (op == OUTPUT || op == OUTPUT_DPL2)
                ++*replies;
            continue;
        }

        if (op == PROCESS) {
            if (n)
                pb = ((uint32_t)args[0] << 16) | args[1];
            if (!set_pb && !rl_wii_ax_voices(m, ax, pb))
                return false;
        } else if (fixed_volume) {
            const uint16_t expanded[] = {0x8000, args[0], args[1], args[2], args[3]};
            if (!rl_wii_ax_command(m, ax, op, expanded, n + 1))
                return false;
        } else if (!rl_wii_ax_command(m, ax, op, args, n)) {
            return false;
        }
    }
    return false;
}

bool rl_wii_ax_list(rl_gc *m, rl_wii_ax *ax, uint32_t address, unsigned words)
{
    enum ax_wire_format format = ax_format(m->dsp_hash);
    uint16_t list[512];
    if (format == AX_UNKNOWN || !words || words > sizeof list / sizeof *list || (address & 1))
        return false;
    const uint8_t *src = rl_gc_ram(m, address, words * 2);
    if (!src)
        return false;
    /* Mixer DMA can write to the original command buffer. Read it once and
     * reject structural errors before dispatching even the first command. */
    for (unsigned i = 0; i < words; i++)
        list[i] = (uint16_t)((src[2 * i] << 8) | src[2 * i + 1]);
    unsigned replies = 1; /* YIELD, plus a SYNC for each output. */
    if (!ax_walk(m, ax, format, list, words, &replies))
        return false;
    /* Dispatch and enqueue run synchronously, so no other writer can spend
     * these slots between the check and the task's replies. */
    if (replies > RL_WII_AX_MAIL_CAPACITY - ax->mail_count + !m->dsp_mail)
        return false;
    return ax_walk(m, ax, format, list, words, NULL);
}
