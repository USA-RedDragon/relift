/**
 * @file vdp.h
 * @brief The Mega Drive's video display processor (315-5313), sharing the
 * Master System's planar renderer in Mode 4. In Mode 5 it implements
 * the data, control and H/V counter ports and the debug registers, the
 * command words, VRAM, CRAM and VSRAM, the registers, the four-slot write
 * FIFO and the read prefetch, DMA (68000 to VDP with the 68000 held off
 * the bus, fill and copy) on the access slots, the H/V counters in H32,
 * H40 and interlace, the H, V and external interrupts at IPL 4, 6 and 2
 * and the Z80's interrupt line, and the renderer: planes A and B with
 * their scroll modes, the window, sprites with the per-line object and
 * pixel limits and masking, priority and shadow/highlight.
 *
 * The chip runs in slots on the master clock as ares runs it: a line is
 * 171 slots in H32 (20 master clocks each) and 210 in H40 (16, or the
 * EDCLK pattern over the sync), 3420 master clocks per line. Each slot
 * does a fixed job (a fetch, a refresh or an external access slot for
 * the FIFO, the prefetch and DMA); with the display off every fetch slot
 * is an external slot. The work of a slot is done once the master clock
 * reaches the slot's end. md_vdp_run catches the chip up; the port
 * functions catch it up first and move the caller's clock forward by
 * whole 68000 clocks while the chip makes it wait (a full FIFO, a read
 * not yet fetched, a 68000-to-VDP DMA holding the bus).
 *
 * The picture is the active area only, one word per pixel: bit 11 the
 * backdrop, bits 9-10 the shadow/highlight mode (0 shadow, 1 normal, 2
 * highlight), bits 0-8 the CRAM colour (3 bits each of red, green, blue
 * from bit 0); md_vdp_rgb turns one into RGB. An H32 row holds 256 pixels
 * and the backdrop border to column 320, so a frame that switches width
 * part way down is a full 320-wide picture.
 */
#ifndef RELIFT_GENESIS_VDP_H
#define RELIFT_GENESIS_VDP_H

#include "../sms/vdp.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief Master clocks per line. */
#define MD_VDP_LINE_MCLK 3420u
/** @brief Interlace mode 2 doubles the PAL picture, including both opened borders. */
#define MD_VDP_W 320u
#define MD_VDP_H 588u

/** @brief Called when a frame's picture is complete, at the end of the last line before the vertical blank's jump. */
typedef void md_vdp_frame_fn(void *user);
/** @brief Called when the interrupt level the chip asks of the 68000 changes: 6, 4, 2 or 0. */
typedef void md_vdp_irq_fn(void *user, uint32_t level);
/** @brief Called when the Z80's interrupt line changes (asserted for one line from the start of the vertical blank). */
typedef void md_vdp_z80_int_fn(void *user, bool line);
/** @brief A DMA source read: the 68000 bus word at addr, at master clock now. */
typedef uint16_t md_vdp_dma_read_fn(void *user, uint64_t now, uint32_t addr);

/** @brief Supply 0xRRGGBB at an active-area coordinate where /YS is low; false preserves console RGB. */
typedef struct md_vdp_underlay {
    void *opaque;
    bool (*pixel)(void *opaque, uint32_t x, uint32_t y, uint32_t *rgb);
} md_vdp_underlay;

/** @brief A FIFO entry or the prefetch. */
typedef struct md_vdp_slot {
    uint8_t target;
    uint32_t address;
    uint16_t data;
    bool upper, lower;
    uint8_t latency;
} md_vdp_slot;

/** @brief A pixel a layer or the sprite unit gives the colour unit. */
typedef struct md_vdp_pixel {
    uint8_t color;
    uint8_t priority;
    uint8_t backdrop;
} md_vdp_pixel;

/** @brief Plane A or B. */
typedef struct md_vdp_layer {
    uint16_t hscroll, vscroll;
    uint16_t generator, nametable;
    struct {
        uint16_t address, hmask, vmask, hscroll, vscroll;
    } attr;
    md_vdp_pixel pixels[352];
    uint32_t colors[4], extras[4];
    bool windowed[2];
    struct {
        uint16_t address;
        uint8_t hflip, palette, priority;
    } map[2];
} md_vdp_layer;

/** @brief A sprite attribute cache entry. */
typedef struct md_vdp_object {
    uint16_t y;
    uint8_t link, height, width;
} md_vdp_object;

/** @brief A sprite the line draws. */
typedef struct md_vdp_sprite_map {
    bool valid;
    uint8_t width, height;
    uint16_t address;
    uint8_t hflip, palette, priority;
    uint16_t x;
} md_vdp_sprite_map;

/** @brief The chip. */
typedef struct md_vdp {
    bool pal;

    sms_vdp sms;
    bool sms_dirty;
    uint8_t early_sprites, prior_sprites[16];
    uint16_t vram[0x8000];
    bool vram_mode;
    bool refreshing;
    uint16_t vsram[40];
    uint16_t cram[64];
    bool cram_bus_active;
    uint16_t cram_bus_data;

    struct {
        bool latch;
        uint8_t target;
        bool ready, pending;
        uint32_t address;
        uint8_t increment;
    } cmd;

    struct {
        bool overlay, counter_latch, mode4, left_blank, mode5, overscan, display;
        uint8_t background;
        bool width;
        uint8_t interlace;
        bool shadow_highlight, external_color, hsync, vsync, clock_select;
    } io;
    uint8_t test_address;
    struct {
        bool disable_layers;
        uint8_t force_layer;
        bool disable_phase1, disable_phase2, disable_phase3;
    } test;
    struct {
        bool interlace, overscan, width, clock_select, display;
    } latch;
    struct {
        uint16_t counter_latch;
        uint8_t hcounter;
        uint16_t vcounter;
        bool field, hblank, vblank, rambusy;
        uint8_t edclk_pos;
        uint16_t topline, bottomline;
    } st;

    struct {
        bool ext_enable, ext_pending;
        bool h_enable, h_pending;
        uint8_t h_counter, h_frequency;
        bool v_enable, v_pending, v_transitioned;
        uint8_t delay;
        /** @brief The lines the chip drives: bit 1 external, bit 2 H, bit 3 V. */
        uint8_t lines;
    } irq;

    md_vdp_slot prefetch;
    md_vdp_slot fifo[4];

    struct {
        bool active;
        uint8_t mode;
        uint32_t source;
        uint16_t length;
        uint16_t data;
        bool wait, read, enable;
        uint8_t preload;
    } dma;

    struct {
        uint8_t hscroll_mode;
        uint16_t hscroll_address;
        bool vscroll_mode;
        uint8_t width, height;
    } layers;

    struct {
        uint16_t hoffset, voffset, l_hoffset, l_voffset;
        bool hdir, vdir, l_hdir, l_vdir;
        uint16_t nametable;
    } window;

    md_vdp_layer a, b;
    uint8_t border_palette[2];
    uint16_t scroll_bus[2];

    struct {
        uint16_t generator, nametable;
        bool collision, overflow;
        md_vdp_pixel pixels[512];
        uint16_t fetch[40];
        uint8_t fetch_index;
        md_vdp_object cache[80];
        md_vdp_sprite_map map[21];
        uint8_t map_count;
        bool mask_check, mask_active;
        uint8_t pattern_index, pattern_slice;
        uint8_t visible[20];
        uint8_t visible_link, visible_count;
        bool visible_stop, visible_full;
    } spr;

    /** @brief The slot of the line the chip is at, and whether the line is H40, and the block's display enable. */
    uint16_t tick;
    /** @brief The job of that slot and whether it is a refresh slot. */
    uint8_t op;
    bool op_refresh;
    bool line_h40;
    bool block_den, line_top;
    /** @brief The picture row the line draws, or -1. */
    int32_t row;

    /** @brief The master clock of the last slot done, and the end of the next one. */
    uint64_t clock;
    uint64_t next_end;
    uint64_t frames;

    /** @brief The picture and each row's width (256 or 320); height is the rows of the last frame. */
    uint16_t pixels[MD_VDP_W * MD_VDP_H];
    uint16_t row_width[MD_VDP_H];
    /** @brief The normally cropped raster 511, visible when a debug layer overrides the border. */
    uint16_t top_border[MD_VDP_W];
    uint16_t left_border[MD_VDP_H][14], right_border[MD_VDP_H][14];
    uint32_t height;
    /** @brief Picture rows drawn in the frame in progress, and in the last complete frame. A frame with none (a short frame after a V28/V30 switch) is blank: outside the active rows the VDP outputs only border, blanking and sync (the V28/V30 switch moves only the lines where those start; kabuto's hardware notes, plutiedev.com/mirror/kabuto-hardware-notes, "V28/V30 tricks"). */
    uint32_t rows_drawn, last_rows_drawn, upper_rows;

    md_vdp_frame_fn *on_frame;
    md_vdp_irq_fn *on_irq;
    md_vdp_z80_int_fn *on_z80_int;
    md_vdp_dma_read_fn *dma_read;
    const md_vdp_underlay *underlay;
    void *user;
} md_vdp;

/** @brief Power on (the callbacks set beforehand are kept). */
void md_vdp_reset(md_vdp *v, bool pal);
/** @brief Does the work of every slot that ends by master clock until. */
void md_vdp_run(md_vdp *v, uint64_t until);
/**
 * @brief A read of port (address bits 0-4: 0 data, 4 control, 8 H/V counter) at *now; open is the 68000's open
 * bus. Catches up first and moves *now on while the read waits.
 */
uint16_t md_vdp_read(md_vdp *v, uint64_t *now, uint32_t port, uint16_t open);
/** @brief A write of port at *now (0x18 the debug address, 0x1C the debug data); moves *now on while it waits. */
void md_vdp_write(md_vdp *v, uint64_t *now, uint32_t port, uint16_t data);
/** @brief The 68000 acknowledges interrupt level (2, 4 or 6). */
void md_vdp_ack(md_vdp *v, uint32_t level);
/** @brief The external interrupt input (TH of a port with its interrupt enabled). */
void md_vdp_external(md_vdp *v, bool pending);
/** @brief The interrupt level the chip asks for now: 6, 4, 2 or 0. */
uint32_t md_vdp_irq_level(const md_vdp *v);
/** @brief A master clock at or before the next slot whose work can change the interrupt outputs (a sync deadline). */
uint64_t md_vdp_next_event(const md_vdp *v);
/** @brief Whether a 68000-to-VDP DMA holds the 68000's bus. */
static inline bool md_vdp_dma_busy(const md_vdp *v) { return v->dma.active; }
/** @brief 0xRRGGBB of a picture word. */
uint32_t md_vdp_rgb(uint16_t pixel);
/** @brief The H/V counter as the port reads it. */
uint16_t md_vdp_hv(const md_vdp *v);

#endif
