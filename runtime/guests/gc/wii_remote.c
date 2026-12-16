/** @file wii_remote.c
 * @brief WiiBrew Wiimote data reporting and output reports.
 */
#include "wii_remote.h"
#include <string.h>

void rl_wii_remote_init(rl_wii_remote *r, enum rl_wii_extension ext)
{
    *r = (rl_wii_remote){
        .mode = 0x30,
        .extension = ext,
        .input = {.lx = 128, .ly = 128, .rx = 128, .ry = 128, .accel = {512, 512, 616}, .nunchuk = {512, 512, 616}}};
    for (int j = 0; j < 2; j++) {
        uint8_t *c = r->eeprom + 0x16 + j * 10;
        memcpy(c, (uint8_t[]){128, 128, 128, 0, 154, 154, 154, 0, 0}, 9);
        c[9] = 0x55;
        for (int i = 0; i < 9; i++)
            c[9] += c[i];
        uint8_t *e = r->ext + 0x20 + 16 * j;
        if (ext == RL_WII_CLASSIC)
            memcpy(e, (uint8_t[]){252, 0, 128, 252, 0, 128, 248, 0, 128, 248, 0, 128, 0, 0}, 14);
        else
            memcpy(e, (uint8_t[]){128, 128, 128, 0, 154, 154, 154, 0, 255, 0, 128, 255, 0, 128}, 14);
        e[14] = 0x55;
        for (int i = 0; i < 14; i++)
            e[14] += e[i];
        e[15] = e[14] + 0x55;
    }
    r->ext[0xfc] = 0xa4;
    r->ext[0xfd] = 0x20;
    r->ext[0xfe] = r->ext[0xff] = ext == RL_WII_CLASSIC;
}

static void buttons(const rl_wii_remote *r, uint8_t *b)
{
    b[1] = r->input.buttons >> 8;
    b[2] = r->input.buttons;
}

static void extension(const rl_wii_remote *r, uint8_t *b, size_t n)
{
    const rl_wii_input *s = &r->input;
    memset(b, 0xff, n);
    if (r->extension == RL_WII_NUNCHUK) {
        b[0] = s->lx;
        b[1] = s->ly;
        b[5] = ~s->cz & 3;
        for (unsigned i = 0; i < 3; i++) {
            b[i + 2] = s->nunchuk[i] >> 2;
            b[5] |= (s->nunchuk[i] & 3) << (2 * i + 2);
        }
    } else if (r->extension == RL_WII_CLASSIC) {
        b[0] = (s->lx >> 2) | (s->rx & 192);
        b[1] = (s->ly >> 2) | ((s->rx & 48) << 2);
        b[2] = (s->ry >> 3) | ((s->rx & 8) << 4) | ((s->lt & 192) >> 1);
        b[3] = (s->rt >> 3) | ((s->lt & 56) << 2);
        b[4] = ~(s->classic >> 8);
        b[5] = ~s->classic;
    }
}

static void encode(uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        b[i] = (b[i] - 0x17) ^ 0x17;
}

static uint8_t *region(rl_wii_remote *r, uint8_t bank, unsigned addr, unsigned n)
{
    if (!bank)
        return addr + n <= sizeof r->eeprom ? r->eeprom + addr : NULL;
    if (addr + n > 256)
        return NULL;
    switch (bank) {
    case 0xa4:
        return r->extension ? r->ext + addr : NULL;
    case 0xb0:
        return r->camera + addr;
    case 0xa2:
        return r->sound + addr;
    default:
        return NULL;
    }
}

static size_t read_chunk(rl_wii_remote *r, uint8_t *b)
{
    unsigned n = r->remaining > 16 ? 16 : r->remaining;
    uint8_t *src = region(r, r->bank, r->address, r->remaining);
    memset(b, 0, 22);
    buttons(r, b);
    b[0] = 0x21;
    b[4] = r->address >> 8;
    b[5] = r->address;
    if (!src || !n) {
        b[3] = r->bank ? 7 : 8;
        r->remaining = 0;
        return 22;
    }
    if (r->bank == 0xa4)
        extension(r, r->ext, 6);
    b[3] = (n - 1) << 4;
    memcpy(b + 6, src, n);
    if (r->bank == 0xa4 && r->legacy)
        encode(b + 6, n);
    r->address += n;
    r->remaining -= n;
    return 22;
}

static void dots(const rl_wii_remote *r, uint8_t data[36])
{
    memset(data, 255, 36);
    if (!r->ir || !(r->camera[0x30] & 8) || !r->input.visible)
        return;
    unsigned mode = r->camera[0x33];
    if (mode != 1 && mode != 3 && mode != 5)
        return;
    for (unsigned i = 0; i < 2; i++) {
        int x = r->input.x + (i ? 64 : -64), y = r->input.y;
        if (x < 0 || x >= 1024 || y < 0 || y >= 768)
            continue;
        unsigned high = (x >> 8) | (y >> 8) << 2;
        if (mode == 1) {
            data[i * 3] = x;
            data[i * 3 + 1] = y;
            data[2] = i ? (data[2] & 240) | high : (high << 4) | 15;
        } else {
            uint8_t *d = data + i * (mode == 3 ? 3 : 9);
            d[0] = x;
            d[1] = y;
            d[2] = (high << 4) | 5;
            if (mode == 5) {
                d[3] = (x - 3) / 8;
                d[4] = (y - 3) / 8;
                d[5] = (x + 3) / 8;
                d[6] = (y + 3) / 8;
                d[7] = 0;
                d[8] = 100;
            }
        }
    }
}

size_t rl_wii_remote_poll(rl_wii_remote *r, uint8_t b[22])
{
    if (r->remaining)
        return read_chunk(r, b);
    if (!r->mode)
        return 0;
    const uint16_t *a = r->input.accel;
    b[0] = r->mode;
    buttons(r, b);
    size_t n = 3;
    unsigned m = r->mode;
    if (m == 0x3d)
        n = 1;
    if (m == 0x31 || m == 0x33 || m == 0x35 || m == 0x37) {
        b[1] |= (a[0] & 3) << 5;
        b[2] |= (a[1] & 2) << 4 | (a[2] & 2) << 5;
        for (unsigned i = 0; i < 3; i++)
            b[n++] = a[i] >> 2;
    }
    if (m == 0x33 || m == 0x36 || m == 0x37 || m >= 0x3e) {
        uint8_t data[36];
        dots(r, data);
        unsigned len = m == 0x33 ? 12 : 10, offset = 0;
        if (m >= 0x3e) {
            unsigned z = a[2] >> (m == 0x3e ? 6 : 2);
            b[1] |= (z & 3) << 5;
            b[2] |= (z & 12) << 3;
            b[n++] = a[m - 0x3e] >> 2;
            offset = m == 0x3e ? 0 : 18;
            len = 18;
            r->mode ^= 1;
        }
        memcpy(b + n, data + offset, len);
        n += len;
    }
    if (m == 0x32 || (m >= 0x34 && m <= 0x37) || m == 0x3d) {
        unsigned end = m == 0x32 ? 11 : 22;
        extension(r, b + n, end - n);
        if (r->legacy)
            encode(b + n, end - n);
        n = end;
    }
    if (!r->continuous && !memcmp(r->last, b, n))
        return 0;
    memcpy(r->last, b, n);
    return n;
}

static int decode(rl_wii_remote *r, unsigned code)
{
    static const int scales[] = {230, 230, 230, 230, 307, 409, 512, 614};
    if (!r->step)
        r->step = 127;
    int delta = (2 * (int)(code & 7) + 1) * r->step / 8;
    r->predictor += (code & 8) ? -delta : delta;
    if (r->predictor > 32767)
        r->predictor = 32767;
    if (r->predictor < -32768)
        r->predictor = -32768;
    r->step = r->step * scales[code & 7] / 256;
    if (r->step < 127)
        r->step = 127;
    if (r->step > 24576)
        r->step = 24576;
    return r->predictor;
}

static void speaker(rl_wii_remote *r, const uint8_t *p, size_t n)
{
    unsigned bytes = p[1] >> 3;
    unsigned divisor = r->sound[3] + 256u * r->sound[4];
    bool pcm = r->sound[2] == 0x40;
    if (!r->speaker || r->muted || !divisor || bytes > 20 || bytes + 2 > n || (!pcm && r->sound[2]))
        return;
    r->rate = (pcm ? 12000000u : 6000000u) / divisor;
    if (r->rate < 1000 || r->rate > 48000)
        return;
    int max = pcm ? 255 : 127, volume = r->sound[5];
    if (volume > max)
        volume = max;
    r->frames = pcm ? bytes : bytes * 2;
    for (unsigned i = 0; i < r->frames; i++) {
        int sample = pcm ? (int8_t)p[2 + i] * 256 : decode(r, p[2 + i / 2] >> (i % 2 ? 0 : 4));
        r->samples[i] = (int16_t)(sample * volume / max);
    }
}

size_t rl_wii_remote_output(rl_wii_remote *r, const uint8_t *p, size_t n, uint8_t b[22])
{
    r->frames = 0;
    if (n < 2)
        return 0;
    r->rumble = p[1] & 1;
    buttons(r, b);
    b[0] = 0x22;
    b[3] = p[0];
    b[4] = 0;
    switch (p[0]) {
    case 0x11:
        r->leds = p[1] & 0xf0;
        break;
    case 0x12:
        if (n < 3 || p[2] < 0x30 || p[2] > 0x3f || (p[2] > 0x37 && p[2] < 0x3d))
            return 0;
        r->continuous = p[1] & 4;
        r->mode = p[2];
        r->last[0] = 0;
        return 5;
    case 0x13:
    case 0x1a:
        r->ir = p[1] & 4;
        break;
    case 0x14:
        r->speaker = p[1] & 4;
        if (!r->speaker)
            r->predictor = r->step = 0;
        break;
    case 0x18:
        speaker(r, p, n);
        return 0;
    case 0x19:
        r->muted = p[1] & 4;
        break;
    case 0x16:
    case 0x17: {
        if (n < 7) {
            b[4] = 7;
            return 5;
        }
        uint8_t bank = (p[1] & 0xc) ? p[2] & 0xfe : (p[2] ? 255 : 0);
        if ((p[1] & 0xc) && !bank)
            bank = 255;
        unsigned addr = p[3] * 256 + p[4];
        if (p[0] == 0x17) {
            r->address = addr;
            r->remaining = p[5] * 256 + p[6];
            r->bank = bank;
            return read_chunk(r, b);
        }
        unsigned len = p[5];
        uint8_t *dest = region(r, bank, addr, len);
        if (!dest || !len || len > 16 || len + 6 > n)
            b[4] = bank ? 7 : 8;
        else {
            memcpy(dest, p + 6, len);
            if (bank == 0xa4 && (addr == 0x40 || addr == 0xf0))
                r->legacy = p[6] == 0 || p[6] == 0xaa;
        }
        return 5;
    }
    case 0x15:
        b[0] = 0x20;
        b[3] = r->leds | (r->extension ? 2 : 0) | (r->speaker ? 4 : 0) | (r->ir ? 8 : 0);
        b[4] = b[5] = 0;
        b[6] = 0xc0;
        return 7;
    default:
        return 0;
    }
    return p[1] & 2 ? 5 : 0;
}