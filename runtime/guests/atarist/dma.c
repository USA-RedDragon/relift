/**
 * @file dma.c
 * @brief The ST's DMA chip between the WD1772 and RAM, and the floppy wiring
 * behind YM port A.
 *
 * The mode register ($FF8606 write): bits 1 and 2 are A0 and A1 of the FDC
 * register, bit 3 selects the hard disk controller (there is none: its
 * accesses read $FF and are dropped), bit 4 the sector count register, bit
 * 6 turns DMA off, bit 8 is the direction (1 writes to the disk). Writing the
 * mode with bit 8 changed resets the FIFO and the error status. The status
 * ($FF8606 read): bit 0 is 1 while no error was seen, bit 1 is 1 while the
 * sector count is not zero, bit 2 follows the controller's DRQ.
 *
 * The 16-byte FIFO moves 16 bytes at a time between the controller's data
 * register and RAM at the DMA address; the sector count drops by one every
 * 512 bytes moved. A block that finds the count at zero sets the error
 * status and moves nothing.
 */
#include "st.h"

#define MODE_SECTOR 0x10u
#define MODE_HDC 0x08u
#define MODE_OFF 0x40u
#define MODE_WRITE 0x100u

static bool dma_active(const rl_st *m)
{
    return !(m->dma.mode & (MODE_OFF | MODE_HDC));
}

static void flush_read(rl_st *m)
{
    rl_st_dma *d = &m->dma;
    if (d->count == 0) {
        d->error = true;
    } else {
        for (unsigned i = 0; i < 16; i++) {
            uint8_t *p = rl_st_ram_ptr(m, (d->addr + i) & RL_ST_ADDR_MASK);
            if (p)
                *p = d->fifo[i];
        }
        d->addr = (d->addr + 16u) & RL_ST_ADDR_MASK;
        d->sector_bytes = (uint16_t)(d->sector_bytes + 16u);
        if (d->sector_bytes >= 512u) {
            d->sector_bytes = (uint16_t)(d->sector_bytes - 512u);
            d->count--;
        }
    }
    d->fifo_n = 0;
}

/// coverage: atarist/hardware dma.fifo
static void refill(rl_st *m)
{
    rl_st_dma *d = &m->dma;
    if (d->count == 0) {
        d->error = true;
        memset(d->fifo, 0, sizeof d->fifo);
    } else {
        for (unsigned i = 0; i < 16; i++) {
            const uint8_t *p = rl_st_ram_ptr(m, (d->addr + i) & RL_ST_ADDR_MASK);
            d->fifo[i] = p ? *p : 0xFFu;
        }
        d->addr = (d->addr + 16u) & RL_ST_ADDR_MASK;
        d->sector_bytes = (uint16_t)(d->sector_bytes + 16u);
        if (d->sector_bytes >= 512u) {
            d->sector_bytes = (uint16_t)(d->sector_bytes - 512u);
            d->count--;
        }
    }
    d->fifo_n = 16;
    d->fifo_pos = 0;
}

static void service(rl_st *m, uint64_t ns)
{
    rl_st_dma *d = &m->dma;
    for (unsigned guard = 0; guard < 4 && d->drq && dma_active(m); guard++) {
        if (d->mode & MODE_WRITE) {
            if (d->fifo_pos >= d->fifo_n)
                refill(m);
            rl_wd_write(m->wd, ns, RL_WD_DATA, d->fifo[d->fifo_pos++]);
            if (d->fifo_pos >= 16) {
                d->fifo_n = 0;
                d->fifo_pos = 0;
            }
        } else {
            d->fifo[d->fifo_n++] = rl_wd_read(m->wd, ns, RL_WD_DATA);
            if (d->fifo_n == 16)
                flush_read(m);
        }
    }
}

/// coverage: atarist/hardware fdc.wd1772
void rl_st_fdc_run(rl_st *m, uint64_t ns)
{
    rl_wd_run(m->wd, ns);
    service(m, ns);
}

void rl_st_dma_reset(rl_st *m)
{
    rl_st_dma *d = &m->dma;
    d->count = 0;
    d->mode = 0;
    d->error = false;
    d->fifo_n = d->fifo_pos = 0;
    d->sector_bytes = 0;
}

uint16_t rl_st_dma_status(const rl_st *m)
{
    const rl_st_dma *d = &m->dma;
    return (uint16_t)((d->error ? 0u : 1u) | (d->count ? 2u : 0u) | (d->drq ? 4u : 0u));
}

uint16_t rl_st_dma_read16(rl_st *m, uint64_t ns, uint32_t reg)
{
    rl_st_dma *d = &m->dma;
    if (reg & 2u)
        return rl_st_dma_status(m);
    if (d->mode & MODE_SECTOR)
        return d->count;
    if (d->mode & MODE_HDC)
        return 0xFFu;
    uint8_t v = rl_wd_read(m->wd, ns, (d->mode >> 1) & 3u);
    service(m, ns);
    return v;
}

/// coverage: atarist/hardware dma.regs
void rl_st_dma_write16(rl_st *m, uint64_t ns, uint32_t reg, uint16_t value)
{
    rl_st_dma *d = &m->dma;
    if (reg & 2u) {
        if ((d->mode ^ value) & MODE_WRITE) {
            d->fifo_n = d->fifo_pos = 0;
            d->error = false;
            d->sector_bytes = 0;
        }
        d->mode = value;
        return;
    }
    if (d->mode & MODE_SECTOR) {
        d->count = value;
        d->sector_bytes = 0;
        d->fifo_n = d->fifo_pos = 0;
        if ((d->mode & MODE_WRITE) && dma_active(m) && d->count)
            refill(m);
        return;
    }
    if (d->mode & MODE_HDC)
        return;
    rl_wd_write(m->wd, ns, (d->mode >> 1) & 3u, (uint8_t)value);
    service(m, ns);
}

uint8_t rl_st_dma_addr_read(const rl_st *m, unsigned idx)
{
    return (uint8_t)(m->dma.addr >> (16u - 8u * idx));
}

void rl_st_dma_addr_write(rl_st *m, unsigned idx, uint8_t value)
{
    rl_st_dma *d = &m->dma;
    unsigned sh = 16u - 8u * idx;
    d->addr = (d->addr & ~(0xFFu << sh)) | (uint32_t)value << sh;
    d->addr &= RL_ST_ADDR_MASK & ~1u;
}

/// coverage: atarist/hardware fdc.select
void rl_st_floppy_select(rl_st *m, uint64_t ns, uint8_t porta)
{
    unsigned side = (porta & 1u) ? 0u : 1u;
    int sel = !(porta & 2u) ? 0 : !(porta & 4u) ? 1 : -1;
    if (side != m->side) {
        m->side = side;
        for (unsigned i = 0; i < RL_ST_DRIVES; i++)
            rl_floppy_ss_w(&m->drives[i], ns, side);
        rl_wd_set_side(m->wd, ns, side);
    }
    if (sel != m->drive_sel) {
        m->drive_sel = sel;
        rl_wd_set_drive(m->wd, ns, sel < 0 ? NULL : &m->drives[sel]);
    }
}
