/** @file camera.c
 * @brief DSi dual MT9V113 sensors and camera port. GBATEK: DSi I2C Devices, Aptina Camera Initialization,
 * SYSCTL, XDMA, MODE and Camera Interface. The source is two vertical grey bars unless supplied an image, never a host camera.
 */
#include "nds_int.h"

#include "core.h"

#include <ctype.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

enum { FRAME = RL_NDS_TICK_HZ / 30, ENABLE = 0x8000, CTRL_ERROR = 16, EXT_CAMERA = 1u << 17 };

static void scan(rl_sched *sched, rl_event *event, uint64_t when);

/**
 * @brief Documented reset values and writable fields from GBATEK MT9V113 SYSCTL, RX_SS, CORE, SOC1 and SOC2.
 * coverage: nds/dsi i2c.camera.soc1 i2c.camera.soc2
 */
static const struct {
    uint16_t addr, initial, mask;
} sensor_fields[] = {
    {0x0000, 0x2280, 0},
    {0x0010, 0x0366, 0x3FFF},
    {0x001E, 0x0400, 0x0777},
    {0x0022, 0x0438, 0xFFFF},
    {0x0024, 0, 0},
    {0x0028, 1, 1},
    {0x0102, 0x01FF, 0x03FF},
    {0x0104, 0x01FF, 0x03FF},
    {0x0106, 0x01FF, 0x03FF},
    {0x0108, 0x01FF, 0x03FF},
    {0x3000, 0x2280, 0},
    {0x3002, 0x0004, 0x07FF},
    {0x3004, 0x0004, 0x07FF},
    {0x3006, 0x04BB, 0x07FF},
    {0x3008, 0x064B, 0x07FF},
    {0x300A, 0x0512, 0xFFFF},
    {0x300C, 0x0886, 0xFFFF},
    {0x3012, 0x0010, 0xFFFF},
    {0x3014, 0x00F6, 0xFFFF},
    {0x3028, 0x000B, 0x007F},
    {0x302A, 0x000B, 0x007F},
    {0x302C, 0x000B, 0x007F},
    {0x302E, 0x000B, 0x007F},
    {0x3030, 0x000B, 0x007F},
    {0x3032, 0x0100, 0x0700},
    {0x3034, 0x0100, 0x0700},
    {0x3036, 0x0100, 0x0700},
    {0x3038, 0x0100, 0x0700},
    {0x3056, 0x022C, 0x0FFF},
    {0x3058, 0x022C, 0x0FFF},
    {0x305A, 0x022C, 0x0FFF},
    {0x305C, 0x022C, 0x0FFF},
    {0x3210, 0x01B0, 0x05B8},
    {0x322C, 0x0800, 0x0FFF},
    {0x322E, 0x0800, 0x0FFF},
    {0x326C, 0x0A08, 0x7FFF},
    {0x3580, 0x1300, 0xFFFF},
    {0x3582, 0x0E00, 0xFFFF},
    {0x3642, 0x025C, 0x07FF},
    {0x3644, 0x0324, 0x07FF},
};

static uint16_t get(const nds_sensor *s, unsigned a)
{
    return (uint16_t)(s->mcu[a & 0x7FFF] << 8 | s->mcu[(a + 1) & 0x7FFF]);
}

static void put(nds_sensor *s, unsigned a, uint16_t word)
{
    s->mcu[a & 0x7FFF] = (uint8_t)(word >> 8);
    s->mcu[(a + 1) & 0x7FFF] = (uint8_t)word;
}

void nds_camera_reset(rl_nds *m)
{
    nds_camera *c = &m->dd.camera;
    if (m->sched && c->event.fire)
        rl_sched_cancel(m->sched, &c->event);
    memset(c, 0, offsetof(nds_camera, image));
    c->event = (rl_event){.fire = scan, .opaque = m};
    for (unsigned i = 0; i < 2; i++) {
        nds_sensor *s = &c->sensor[i];
        for (size_t j = 0; j < sizeof sensor_fields / sizeof sensor_fields[0]; j++)
            s->reg[sensor_fields[j].addr / 2] = sensor_fields[j].initial;
        s->reg[9] = 0xF5;
        s->reg[10] = 0x21F9;
        s->reg[12] = 0x4029;
        s->reg[13] = 0x50;
        put(s, 0x2703, 256);
        put(s, 0x2705, 192);
        put(s, 0x2707, 640);
        put(s, 0x2709, 480);
        s->mcu[0x2104] = 3;
    }
}

/**
 * coverage: nds/dsi i2c.camera.inner i2c.camera.outer i2c.camera.detect i2c.camera.standby camera.clock
 */
bool nds_camera_select(rl_nds *m, uint8_t device)
{
    nds_camera *c = &m->dd.camera;
    c->device = 0;
    if ((device & 0xFC) != 0x78 || !(c->module & 32) || !(m->dsi.clk9 & 0x100))
        return false;
    c->device = device;
    c->sensor[(device >> 1) & 1].phase = 0;
    return true;
}

static bool accessible(const nds_sensor *s, unsigned a)
{
    return a < 0x4000 && !(a & 1) && (!(s->reg[12] & 1) || a < 0x52 || (a >= 0x3000 && a < 0x3200));
}

/**
 * coverage: nds/dsi i2c.camera.sysctl i2c.camera.core i2c.camera.xdma i2c.camera.mcu i2c.camera.init
 */
static uint16_t access_word(nds_sensor *s, bool write, uint16_t v)
{
    unsigned a = s->addr;
    if (!accessible(s, a))
        return 0xFFFF;
    if (a >= 0x990 && a <= 0x99E) {
        unsigned base = s->reg[0x98C / 2], index = (base + a - 0x990) & 0x7FFF;
        if (!write)
            return base & 0x8000 ? s->mcu[index] : get(s, index);
        if (base & 0x8000)
            s->mcu[index] = (uint8_t)v;
        else
            put(s, index, v);
        if (index == 0x2103) {
            uint8_t cmd = s->mcu[index];
            if (cmd >= 1 && cmd <= 3)
                s->mcu[0x2104] = cmd == 1 ? 3 : cmd == 2 ? 7 : 9;
            s->mcu[index] = 0;
        }
        return 0;
    }
    if (write && a) {
        if (a == 0x301A || a == 0x3022) {
            uint16_t status = s->reg[0x301A / 2];
            uint16_t flags = a == 0x3022 ? v & 0x101 : (uint16_t)((v >> 9 & 1) | (v >> 7 & 0x100));
            if (a == 0x301A)
                status = (uint16_t)((v & 0x55FB) | (status & 4));
            s->reg[0x3022 / 2] = flags;
            s->reg[0x301A / 2] = (uint16_t)((status & ~0x8200) | (flags & 1) << 9 | (flags & 0x100) << 7);
            return s->reg[a / 2];
        }
        for (size_t i = 0; i < sizeof sensor_fields / sizeof sensor_fields[0]; i++) {
            if (a == sensor_fields[i].addr) {
                unsigned mask = sensor_fields[i].mask;
                v = (uint16_t)((s->reg[a / 2] & ~mask) | (v & mask));
                break;
            }
        }
        if (a == 0x18) {
            v = (uint16_t)((v & 0x3F) | ((v & 1) << 14));
            s->reg[0x301A / 2] = (uint16_t)((s->reg[0x301A / 2] & ~4) | (v & 1 ? 0 : 4));
        }
        if (a == 0x14)
            v = (uint16_t)((v & 0x3FFF) | (v & 2 ? 0x8000 : 0));
        s->reg[a / 2] = v;
    }
    return s->reg[a / 2];
}

uint8_t nds_camera_byte(rl_nds *m, bool read, uint8_t data)
{
    nds_camera *c = &m->dd.camera;
    nds_sensor *s = &c->sensor[c->device >> 1 & 1];
    if (!(m->dsi.clk9 & 0x100) || !(c->module & 32))
        return 0xFF;
    if (read) {
        if (!s->phase) {
            s->word = access_word(s, false, 0);
            s->phase = 1;
            return (uint8_t)(s->word >> 8);
        }
        s->phase = 0;
        s->addr += 2;
        return (uint8_t)s->word;
    }
    s->word = (uint16_t)(s->word << 8 | data);
    if (++s->phase == 2)
        s->addr = s->word;
    else if (s->phase == 4) {
        access_word(s, true, s->word);
        s->addr += 2;
        s->phase = 2;
    }
    return data;
}

static FILE *open_image(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > NDS_CAMERA_WIDTH * NDS_CAMERA_HEIGHT * 3 + 4096)
        return NULL;
#ifdef _WIN32
    return fopen(path, "rb");
#else
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return NULL;
    FILE *file = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) ? fdopen(fd, "rb") : NULL;
    if (!file)
        close(fd);
    return file;
#endif
}

static int header_byte(FILE *file, unsigned *left)
{
    if (!*left)
        return EOF;
    --*left;
    return fgetc(file);
}

static unsigned image_number(FILE *file, unsigned *left, unsigned max)
{
    int ch;
    do {
        ch = header_byte(file, left);
        if (ch == '#')
            do {
                ch = header_byte(file, left);
            } while (ch != '\n' && ch != EOF);
    } while (isspace(ch));
    unsigned n = 0;
    while (ch >= '0' && ch <= '9') {
        n = n * 10 + (unsigned)(ch - '0');
        if (n > max)
            return 0;
        ch = header_byte(file, left);
    }
    return isspace(ch) ? n : 0;
}

void rl_nds_dsi_camera_image(rl_nds *m, const char *path)
{
    nds_camera *c = &m->dd.camera;
    c->image.width = c->image.height = 0;
    if (!path || !*path)
        return;
    FILE *file = open_image(path);
    if (!file) {
        rl_log(RL_LOG_WARN, "nds", "DSi camera image: could not open a readable, bounded file; using grey bars");
        return;
    }
    if (fgetc(file) == 'P' && fgetc(file) == '6' && isspace(fgetc(file))) {
        unsigned left = 4093;
        unsigned w = image_number(file, &left, NDS_CAMERA_WIDTH);
        unsigned h = image_number(file, &left, NDS_CAMERA_HEIGHT);
        unsigned max = image_number(file, &left, 255);
        if (w && h && max == 255 && fread(c->image.rgb, 3 * w, h, file) == h && fgetc(file) == EOF && !ferror(file)) {
            c->image.width = w;
            c->image.height = h;
        }
    }
    fclose(file);
    if (!c->image.width)
        rl_log(RL_LOG_WARN, "nds", "DSi camera image: malformed P6 PPM (expected 8-bit RGB, up to 640x480); using grey bars");
}

static bool begin_frame(nds_camera *c)
{
    for (unsigned i = 0; i < 2; i++) {
        nds_sensor *s = &c->sensor[i];
        if ((s->reg[12] & 5) || !(s->reg[13] & 0x200) || s->mcu[0x2104] == 9)
            continue;
        bool capture = s->mcu[0x2104] == 7;
        unsigned width = get(s, capture ? 0x2707 : 0x2703) & ~1u;
        unsigned height = get(s, capture ? 0x2709 : 0x2705);
        if (!width || width > NDS_CAMERA_WIDTH || !height || height > NDS_CAMERA_HEIGHT)
            return false;
        unsigned first = 0, last = width - 2, top = 0, bottom = height - 1;
        if (c->ctrl & 0x4000) {
            first = c->start & 0x3FE;
            last = c->end & 0x3FE;
            top = c->start >> 16;
            bottom = c->end >> 16;
            if (last < first || last >= width || bottom < top || bottom >= height)
                return false;
        }
        c->width = width;
        c->height = height;
        c->top = top;
        c->mirror = get(s, capture ? 0x272D : 0x2717) & 1;
        c->first = first;
        c->last = last;
        c->rows = bottom + 1 - top;
        return true;
    }
    return false;
}

/**
 * @brief One DMA request per group of scanlines. The virtual sensor runs at 30 frames per second.
 * coverage: nds/dsi camera.sensor.inner camera.sensor.outer camera.cnt.lines camera.cnt.irq camera.ndma camera.irq
 * coverage: nds/dsi ndma.start.arm9.camera irq.ie.camera camera.cnt.error camera.cnt.trim
 */
static void scan(rl_sched *sched, rl_event *event, uint64_t when)
{
    rl_nds *m = event->opaque;
    nds_camera *c = &m->dd.camera;
    if (!(c->ctrl & ENABLE))
        return;
    unsigned delay = FRAME;
    if ((m->dsi.clk9 & 0x104) == 0x104 && (c->module & 0x22) == 0x22 && (c->line || begin_frame(c))) {
        if (!c->line && (c->ctrl & 0x800))
            nds_irq_set(m, RL_NDS_ARM9, 1u << 25, when);
        if (c->words != c->pos)
            c->ctrl |= CTRL_ERROR;
        unsigned lines = (c->ctrl & 15u) + 1;
        if (lines > c->rows - c->line)
            lines = c->rows - c->line;
        c->words = lines * ((c->last - c->first) / 2 + 1);
        c->pos = 0;
        c->batch_y = c->top + c->line;
        unsigned before = FRAME * c->line / c->rows;
        c->line += lines;
        delay = FRAME * c->line / c->rows - before;
        if (c->line == c->rows)
            c->line = 0;
        nds_ndma_start(m, RL_NDS_ARM9, 0xB, when);
    }
    rl_sched_post(sched, event, when + delay);
}

static unsigned rgb_lane(int value)
{
    return value < 0 ? 0 : value >= 255000 ? 31 : (unsigned)value / 8000;
}

static unsigned rgb555(unsigned y, unsigned cb, unsigned cr)
{
    int luma = (int)y * 1000, u = (int)cb - 128, v = (int)cr - 128;
    return 0x8000 | rgb_lane(luma + 1402 * v) | rgb_lane(luma - 344 * u - 714 * v) << 5 |
           rgb_lane(luma + 1772 * u) << 10;
}

static uint32_t image_word(const nds_camera *c, unsigned x, unsigned y)
{
    unsigned luma[2], cb = 0, cr = 0;
    unsigned row = y * c->image.height / c->height;
    for (unsigned i = 0; i < 2; i++) {
        unsigned col = (c->mirror ? c->width - 1 - (x + i) : x + i) * c->image.width / c->width;
        const uint8_t *p = c->image.rgb + (row * c->image.width + col) * 3;
        luma[i] = (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) / 256;
        cb += 32768 + 128u * p[2] - 43u * p[0] - 85u * p[1];
        cr += 32768 + 128u * p[0] - 107u * p[1] - 21u * p[2];
    }
    cb = (cb + 256) / 512;
    cr = (cr + 256) / 512;
    if (cb > 255)
        cb = 255;
    if (cr > 255)
        cr = 255;
    if (c->ctrl & 0x2000)
        return rgb555(luma[0], cb, cr) | rgb555(luma[1], cb, cr) << 16;
    return luma[0] | cb << 8 | luma[1] << 16 | cr << 24;
}

/**
 * coverage: nds/dsi camera.dat.yuv camera.dat.rgb camera.cnt.format camera.source.test camera.mirror
 * coverage: nds/registers arm9:0x04004200 arm9:0x04004202 arm9:0x04004204 arm9:0x04004210 arm9:0x04004214
 */
uint32_t nds_camera_read(rl_nds *m, uint32_t off, bool peek)
{
    nds_camera *c = &m->dd.camera;
    if (!(m->dsi.ext9 & EXT_CAMERA))
        return 0;
    if (off == 0x4200)
        return c->module | (uint32_t)c->ctrl << 16;
    if (off == 0x4210 || off == 0x4214)
        return off == 0x4210 ? c->start : c->end;
    if (off != 0x4204)
        return 0;
    if (c->pos == c->words) {
        if (!peek && (c->ctrl & ENABLE))
            c->ctrl |= CTRL_ERROR;
        return 0;
    }
    unsigned row_words = (c->last - c->first) / 2 + 1;
    unsigned x = c->first + 2 * (c->pos % row_words);
    unsigned y = c->batch_y + c->pos / row_words;
    if (!peek)
        c->pos++;
    if (c->image.width)
        return image_word(c, x, y);
    uint32_t out = 0;
    for (unsigned i = 0; i < 2; i++) {
        unsigned grey = ((x + i >= c->width / 2) != c->mirror) ? 192 : 64;
        unsigned pixel = (c->ctrl & 0x2000) ? 0x8000 | (grey >> 3) * 0x421 : 0x8000 | grey;
        out |= pixel << (16 * i);
    }
    return out;
}

/**
 * coverage: nds/dsi camera.mcnt camera.cnt.enable camera.cnt.flush camera.writeprotect camera.trim.sofs camera.trim.eofs
 */
void nds_camera_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    nds_camera *c = &m->dd.camera;
    if (!(m->dsi.ext9 & EXT_CAMERA))
        return;
    bool on = (c->ctrl & ENABLE) != 0;
    if (off == 0x4210 || off == 0x4214) {
        uint32_t *reg = off == 0x4210 ? &c->start : &c->end;
        if (!on)
            *reg = (*reg & ~mask) | (v & mask & 0x01FF03FE);
        return;
    }
    if (off != 0x4200)
        return;
    if (!on && (mask & 0xFF)) {
        if (!(v & 32))
            nds_camera_reset(m);
        c->module = (uint16_t)(v & 0x7F);
    }
    unsigned bits = (mask >> 16) & (on ? 0x8F00 : 0xEF0F);
    c->ctrl = (uint16_t)((c->ctrl & ~bits) | ((v >> 16) & bits));
    if (v & mask & (32u << 16)) {
        c->ctrl &= (uint16_t)~CTRL_ERROR;
        c->words = c->pos = 0;
    }
    if (on != ((c->ctrl & ENABLE) != 0)) {
        c->line = 0;
        if (m->sched) {
            if (on)
                rl_sched_cancel(m->sched, &c->event);
            else
                rl_sched_post(m->sched, &c->event, now + FRAME);
        }
    }
}
