#include "dma.h"

static int page_channel(uint16_t port)
{
    switch (port) {
    case 0x27:
        return 0;
    case 0x21:
        return 1;
    case 0x23:
        return 2;
    case 0x25:
        return 3;
    default:
        return -1;
    }
}

bool rl_pc98_dma_read(rl_pc98_dma *d, uint16_t port, uint8_t *value)
{
    if (port <= 0x1F && (port & 1)) {
        *value = rl_i8237_read(d, (port >> 1) & 15u);
        return true;
    }
    if (page_channel(port) >= 0 || port == 0x29) {
        *value = 0xFF;
        return true;
    }
    return false;
}

bool rl_pc98_dma_write(rl_pc98_dma *d, uint16_t port, uint8_t v)
{
    if (port <= 0x1F && (port & 1)) {
        rl_i8237_write(d, (port >> 1) & 15u, v);
        return true;
    }
    int pc = page_channel(port);
    if (pc >= 0) {
        rl_i8237_set_page(d, (unsigned)pc, v);
        return true;
    }
    if (d->has_ext_pages && port >= 0x0E05 && port <= 0x0E0B && (port & 1)) {
        rl_i8237_set_ext_page(d, (port - 0x0E05u) >> 1, v);
        return true;
    }
    if (port == 0x29) {
        rl_i8237_set_bound(d, v & 3u, (uint8_t)((v >> 2) & 3));
        return true;
    }
    return false;
}
