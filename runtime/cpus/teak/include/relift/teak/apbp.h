/** @file Teak APBP, word offsets relative to 0xc0 (Teakra APBP notes).
 * Both ends run under the guest's own serialization. A full send or empty
 * receive fails without changing the latch. The guest delivers interrupts.
 */
#ifndef RELIFT_TEAK_APBP_H
#define RELIFT_TEAK_APBP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t data[3], semaphore, mask;
    uint8_t full, irq_disable;
    bool signaled, replace_semaphore;
} rl_teak_mailbox;

typedef struct {
    rl_teak_mailbox to_dsp, to_host;
} rl_teak_apbp;

static inline bool rl_teak_mailbox_send(rl_teak_mailbox *box, unsigned slot, uint16_t value)
{
    if (slot >= 3 || (box->full & (1u << slot))) return false;
    box->data[slot] = value;
    box->full |= (uint8_t)(1u << slot);
    return true;
}

static inline bool rl_teak_mailbox_recv(rl_teak_mailbox *box, unsigned slot, uint16_t *value)
{
    if (slot >= 3 || !(box->full & (1u << slot))) return false;
    *value = box->data[slot];
    box->full &= (uint8_t)~(1u << slot);
    return true;
}

static inline bool rl_teak_mailbox_signal(rl_teak_mailbox *box, uint16_t bits)
{
    if (box->replace_semaphore) {
        box->semaphore = bits;
        box->signaled = (bits & ~box->mask) != 0;
        return box->signaled;
    }
    box->semaphore |= bits;
    bool raise = (box->semaphore & ~box->mask) != 0;
    box->signaled |= raise;
    return raise;
}

static inline void rl_teak_mailbox_clear(rl_teak_mailbox *box, uint16_t bits)
{
    box->semaphore &= (uint16_t)~bits;
    box->signaled = (box->semaphore & ~box->mask) != 0;
}

static inline uint16_t rl_teak_apbp_channels(unsigned bits)
{
    return (uint16_t)(((bits & 1) << 8) | ((bits & 6) << 11));
}

static inline bool rl_teak_apbp_mmio(rl_teak_apbp *p, uint16_t offset, bool write, uint16_t *value)
{
    rl_teak_mailbox *in = &p->to_dsp, *out = &p->to_host;
    if (offset & 1) return false;
    if (offset < 12) {
        unsigned slot = offset / 4;
        if (offset & 2) return !write && rl_teak_mailbox_recv(in, slot, value);
        if (write) return rl_teak_mailbox_send(out, slot, *value);
        *value = out->data[slot];
        return true;
    }
    if (write) {
        switch (offset) {
        case 0x0c: rl_teak_mailbox_signal(out, *value); break;
        case 0x0e: in->mask = *value; break;
        case 0x10: rl_teak_mailbox_clear(in, *value); break;
        case 0x14:
            if (*value & ~0x3100u) return false;
            in->irq_disable = (uint8_t)(((*value >> 8) & 1) | ((*value >> 11) & 6));
            break;
        default: return false;
        }
    } else {
        unsigned irq = in->signaled ? 0x200 : 0;
        switch (offset) {
        case 0x0c: *value = out->semaphore; break;
        case 0x0e: *value = in->mask; break;
        case 0x10: *value = 0; break;
        case 0x12: *value = in->semaphore; break;
        case 0x14: *value = rl_teak_apbp_channels(in->irq_disable); break;
        case 0x16:
            *value = (uint16_t)(irq | (unsigned)out->full << 5 | rl_teak_apbp_channels(in->full));
            break;
        case 0x18:
            *value = (uint16_t)(irq | (unsigned)out->full << 10 | (unsigned)in->full << 13);
            break;
        default: return false;
        }
    }
    return true;
}

#endif
