#include "sio.h"

#include <string.h>

#define BYTE_US 510u
#define PERIOD_US 549u
#define ACK_US 400u
#define COMPLETE_US 250u
#define DATA_ACK_US 850u
#define FORMAT_TIMEOUT 0xE0u

uint8_t rl_a8_sio_checksum(const uint8_t *data, size_t n)
{
    unsigned sum = 0;
    for (size_t i = 0; i < n; i++) {
        sum += data[i];
        if (sum > 0xFFu)
            sum = (sum & 0xFFu) + 1u;
    }
    return (uint8_t)sum;
}

uint64_t rl_a8_sio_us(const rl_a8_sio *s, uint64_t us) { return us * s->clock_num / (s->clock_den * 1000000u); }

void rl_a8_sio_reset(rl_a8_sio *s, rl_pokey *pokey, rl_atari_region region)
{
    memset(s, 0, sizeof *s);
    s->pokey = pokey;
    s->clock_num = rl_atari_clock_hz_numerator(region);
    s->clock_den = rl_atari_clock_hz_denominator(region);
    s->command = false;
}

bool rl_a8_sio_mount(rl_a8_sio *s, unsigned unit, uint8_t *data, size_t size, uint16_t sector_size, bool write_protect)
{
    if (unit < 1 || unit > RL_A8_SIO_DRIVES || !data)
        return false;
    uint32_t sectors;
    if (sector_size == 128) {
        if (size == 0 || size % 128u)
            return false;
        sectors = (uint32_t)(size / 128u);
    } else if (sector_size == 256) {
        if (size < 384 || (size - 384) % 256u)
            return false;
        sectors = (uint32_t)(3u + (size - 384) / 256u);
    } else {
        return false;
    }
    if (sectors > 65535u)
        return false;
    rl_a8_disk *d = &s->disk[unit - 1];
    memset(d, 0, sizeof *d);
    d->data = data;
    d->size = size;
    d->sector_size = sector_size;
    d->sectors = sectors;
    d->write_protect = write_protect;
    d->mounted = true;
    d->status[1] = 0xFF;
    d->status[2] = FORMAT_TIMEOUT;
    return true;
}

void rl_a8_sio_unmount(rl_a8_sio *s, unsigned unit)
{
    if (unit >= 1 && unit <= RL_A8_SIO_DRIVES)
        memset(&s->disk[unit - 1], 0, sizeof s->disk[unit - 1]);
}

bool rl_a8_disk_sector(const rl_a8_disk *d, uint32_t sector, size_t *offset, size_t *length)
{
    if (!d->mounted || sector < 1 || sector > d->sectors)
        return false;
    if (d->sector_size == 256 && sector > 3) {
        *offset = 384u + (size_t)(sector - 4) * 256u;
        *length = 256;
    } else {
        *offset = (size_t)(sector - 1) * 128u;
        *length = 128;
    }
    return true;
}

static uint64_t emit(rl_a8_sio *s, uint64_t at, uint8_t byte)
{
    uint64_t start = at;
    if (s->any_sent) {
        uint64_t earliest = s->last_start + rl_a8_sio_us(s, PERIOD_US);
        if (start < earliest)
            start = earliest;
    }
    if (s->q_len < RL_A8_SIO_QUEUE) {
        size_t i = (s->q_head + s->q_len) % RL_A8_SIO_QUEUE;
        s->q_cycle[i] = start + rl_a8_sio_us(s, BYTE_US);
        s->q_byte[i] = byte;
        s->q_len++;
    }
    s->last_start = start;
    s->any_sent = true;
    return start + rl_a8_sio_us(s, BYTE_US);
}

static uint64_t emit_frame(rl_a8_sio *s, uint64_t at, const uint8_t *data, size_t n)
{
    uint64_t end = at;
    for (size_t i = 0; i < n; i++)
        end = emit(s, i ? end : at, data[i]);
    return emit(s, end, rl_a8_sio_checksum(data, n));
}

static uint8_t drive_status(const rl_a8_disk *d, uint8_t flags)
{
    uint8_t v = flags;
    if (d->sector_size == 256)
        v |= 0x20u;
    else if (d->sectors == 1040)
        v |= 0x80u;
    return v;
}

static void percom(const rl_a8_disk *d, uint8_t out[12])
{
    uint32_t tracks = 1, spt = d->sectors;
    if (d->sectors == 720 || d->sectors == 1040) {
        tracks = 40;
        spt = d->sectors / 40u;
    }
    memset(out, 0, 12);
    out[0] = (uint8_t)tracks;
    out[2] = (uint8_t)(spt >> 8);
    out[3] = (uint8_t)spt;
    out[5] = (d->sector_size == 256 || d->sectors == 1040) ? 4u : 0u;
    out[6] = (uint8_t)(d->sector_size >> 8);
    out[7] = (uint8_t)d->sector_size;
    out[8] = 0xFF;
}

static size_t format_length(const rl_a8_disk *d) { return d->sector_size; }

static void nak(rl_a8_sio *s, rl_a8_disk *d, uint64_t cycle)
{
    d->status[0] = drive_status(d, 0x01u);
    emit(s, cycle + rl_a8_sio_us(s, ACK_US), RL_A8_SIO_NAK);
}

static void command(rl_a8_sio *s, uint64_t cycle)
{
    if (s->frame_len != 5)
        return;
    if (rl_a8_sio_checksum(s->frame, 4) != s->frame[4])
        return;
    uint8_t id = s->frame[0];
    if (id < 0x31u || id > 0x30u + RL_A8_SIO_DRIVES)
        return;
    unsigned unit = (unsigned)(id - 0x30u);
    rl_a8_disk *d = &s->disk[unit - 1];
    if (!d->mounted)
        return;
    uint8_t cmd = s->frame[1];
    uint32_t sector = (uint32_t)s->frame[2] | ((uint32_t)s->frame[3] << 8);
    uint64_t ack_at = cycle + rl_a8_sio_us(s, ACK_US);
    uint64_t gap = rl_a8_sio_us(s, COMPLETE_US);
    size_t off = 0, len = 0;
    uint8_t buf[256];
/// coverage:region a8/sio kind=cases prefix=disk:
    switch (cmd) {
    case 0x53: {
        uint8_t st[4];
        memcpy(st, d->status, 4);
        d->status[0] = drive_status(d, 0);
        d->status[1] = 0xFF;
        uint64_t end = emit(s, ack_at, RL_A8_SIO_ACK);
        end = emit(s, end + gap, RL_A8_SIO_COMPLETE);
        emit_frame(s, end, st, 4);
        return;
    }
    case 0x52: {
        if (!rl_a8_disk_sector(d, sector, &off, &len) || off + len > d->size) {
            nak(s, d, cycle);
            return;
        }
        d->status[0] = drive_status(d, 0);
        d->status[1] = 0xFF;
        uint64_t end = emit(s, ack_at, RL_A8_SIO_ACK);
        end = emit(s, end + gap, RL_A8_SIO_COMPLETE);
        emit_frame(s, end, d->data + off, len);
        return;
    }
    case 0x50:
    case 0x57:
        if (!rl_a8_disk_sector(d, sector, &off, &len) || off + len > d->size) {
            nak(s, d, cycle);
            return;
        }
        emit(s, ack_at, RL_A8_SIO_ACK);
        s->receiving = true;
        s->unit = unit;
        s->cmd = cmd;
        s->sector = sector;
        s->need = (unsigned)len + 1u;
        s->got = 0;
        return;
    case 0x4F:
        emit(s, ack_at, RL_A8_SIO_ACK);
        s->receiving = true;
        s->unit = unit;
        s->cmd = cmd;
        s->sector = 0;
        s->need = 13;
        s->got = 0;
        return;
    case 0x4E: {
        uint8_t pb[12];
        percom(d, pb);
        d->status[0] = drive_status(d, 0);
        uint64_t end = emit(s, ack_at, RL_A8_SIO_ACK);
        end = emit(s, end + gap, RL_A8_SIO_COMPLETE);
        emit_frame(s, end, pb, 12);
        return;
    }
    case 0x21:
    case 0x22: {
        if (cmd == 0x22 && !(d->sector_size == 128 && d->sectors == 1040)) {
            nak(s, d, cycle);
            return;
        }
        size_t n = format_length(d);
        memset(buf, 0xFF, sizeof buf);
        bool ok = !d->write_protect;
        if (ok)
            memset(d->data, 0, d->size);
        d->status[0] = drive_status(d, ok ? 0 : 0x0Cu);
        d->status[1] = ok ? 0xFF : 0xBF;
        uint64_t end = emit(s, ack_at, RL_A8_SIO_ACK);
        end = emit(s, end + gap, ok ? RL_A8_SIO_COMPLETE : RL_A8_SIO_ERROR);
        emit_frame(s, end, buf, n);
        return;
    }
    default:
        nak(s, d, cycle);
        return;
    }
/// coverage:end
}

static void data_frame_done(rl_a8_sio *s, uint64_t cycle)
{
    rl_a8_disk *d = &s->disk[s->unit - 1];
    s->receiving = false;
    unsigned n = s->need - 1u;
    uint64_t ack_at = cycle + rl_a8_sio_us(s, DATA_ACK_US);
    if (!d->mounted)
        return;
    if (rl_a8_sio_checksum(s->buf, n) != s->buf[n]) {
        d->status[0] = drive_status(d, 0x02u);
        emit(s, ack_at, RL_A8_SIO_NAK);
        return;
    }
    uint64_t end = emit(s, ack_at, RL_A8_SIO_ACK);
    uint64_t gap = rl_a8_sio_us(s, COMPLETE_US);
    bool ok;
    if (s->cmd == 0x4F) {
        uint8_t pb[12];
        percom(d, pb);
        ok = s->buf[6] == pb[6] && s->buf[7] == pb[7] &&
             (uint32_t)s->buf[0] * (((uint32_t)s->buf[2] << 8) | s->buf[3]) * (s->buf[4] + 1u) == d->sectors;
        d->status[0] = drive_status(d, ok ? 0 : 0x01u);
    } else {
        size_t off = 0, len = 0;
        ok = !d->write_protect && rl_a8_disk_sector(d, s->sector, &off, &len);
        if (ok)
            memcpy(d->data + off, s->buf, len);
        d->status[0] = drive_status(d, ok ? 0 : (d->write_protect ? 0x0Cu : 0x04u));
        d->status[1] = d->write_protect ? 0xBF : 0xFF;
    }
    emit(s, end + gap, ok ? RL_A8_SIO_COMPLETE : RL_A8_SIO_ERROR);
}

static void tape_skip_empty(rl_a8_sio *s);

static uint8_t direct_tape(rl_a8_sio *s, uint8_t *buf, size_t len, uint64_t *cycles)
{
    rl_a8_tape *t = &s->tape;
    if (!t->records || t->record >= t->count)
        return 0x8A;
    const rl_a8_tape_record *r = &t->records[t->record];
    uint32_t baud = r->baud ? r->baud : 600u;
    *cycles += rl_a8_sio_us(s, (uint64_t)r->gap_ms * 1000u) + 10u * s->clock_num / (s->clock_den * baud) * r->length;
    const uint8_t *b = t->bytes + r->offset;
    size_t n = r->length ? r->length - 1u : 0u;
    uint8_t status = 1;
    if (n < len)
        status = 0x8C;
    else if (rl_a8_sio_checksum(b, len) != b[len])
        status = 0x8F;
    memcpy(buf, b, n < len ? n : len);
    t->record++;
    t->index = 0;
    tape_skip_empty(s);
    return status;
}

uint8_t rl_a8_sio_direct(rl_a8_sio *s, uint8_t device, uint8_t cmd, uint16_t aux, uint8_t *buf, size_t len, bool write,
                         uint64_t *cycles)
{
    uint64_t period = rl_a8_sio_us(s, PERIOD_US);
    *cycles = 5u * period + rl_a8_sio_us(s, ACK_US);
    if (device == 0x60)
        return write ? 0x8A : direct_tape(s, buf, len, cycles);
    if (device < 0x31u || device > 0x30u + RL_A8_SIO_DRIVES)
        return 0x8A;
    rl_a8_disk *d = &s->disk[device - 0x31u];
    if (!d->mounted)
        return 0x8A;
    *cycles += rl_a8_sio_us(s, BYTE_US);
    size_t off = 0, n = 0;
    switch (cmd) {
    case 0x53: {
        uint8_t st[4];
        memcpy(st, d->status, 4);
        d->status[0] = drive_status(d, 0);
        d->status[1] = 0xFF;
        memcpy(buf, st, len < 4 ? len : 4);
        *cycles += rl_a8_sio_us(s, COMPLETE_US) + 6u * period;
        return 1;
    }
    case 0x52:
        if (!rl_a8_disk_sector(d, aux, &off, &n) || off + n > d->size) {
            d->status[0] = drive_status(d, 0x01u);
            return 0x8B;
        }
        d->status[0] = drive_status(d, 0);
        d->status[1] = 0xFF;
        memcpy(buf, d->data + off, len < n ? len : n);
        *cycles += rl_a8_sio_us(s, COMPLETE_US) + (n + 2u) * period;
        return 1;
    case 0x50:
    case 0x57: {
        if (!rl_a8_disk_sector(d, aux, &off, &n) || off + n > d->size) {
            d->status[0] = drive_status(d, 0x01u);
            return 0x8B;
        }
        *cycles += (n + 1u) * period + rl_a8_sio_us(s, DATA_ACK_US + COMPLETE_US) + 2u * period;
        bool ok = write && !d->write_protect;
        if (ok) {
            memset(d->data + off, 0, n);
            memcpy(d->data + off, buf, len < n ? len : n);
        }
        d->status[0] = drive_status(d, ok ? 0 : (d->write_protect ? 0x0Cu : 0x04u));
        d->status[1] = d->write_protect ? 0xBF : 0xFF;
        return ok ? 1 : 0x90;
    }
    case 0x4E: {
        uint8_t pb[12];
        percom(d, pb);
        d->status[0] = drive_status(d, 0);
        memcpy(buf, pb, len < 12 ? len : 12);
        *cycles += rl_a8_sio_us(s, COMPLETE_US) + 14u * period;
        return 1;
    }
    case 0x21: {
        bool ok = !d->write_protect;
        if (ok)
            memset(d->data, 0, d->size);
        memset(buf, 0xFF, len);
        d->status[0] = drive_status(d, ok ? 0 : 0x0Cu);
        d->status[1] = ok ? 0xFF : 0xBF;
        *cycles += rl_a8_sio_us(s, 1000000u) + (format_length(d) + 1u) * period;
        return ok ? 1 : 0x90;
    }
    default:
        d->status[0] = drive_status(d, 0x01u);
        return 0x8B;
    }
}

void rl_a8_sio_command_line(rl_a8_sio *s, bool level, uint64_t cycle)
{
    bool low = !level;
    if (low == s->command)
        return;
    s->command = low;
    if (low) {
        s->frame_len = 0;
        s->receiving = false;
    } else {
        command(s, cycle);
    }
}

void rl_a8_sio_serial_out(rl_a8_sio *s, uint8_t byte, uint64_t cycle)
{
    if (s->command) {
        if (s->frame_len < 5)
            s->frame[s->frame_len] = byte;
        s->frame_len++;
        return;
    }
    if (!s->receiving)
        return;
    s->buf[s->got++] = byte;
    if (s->got == s->need)
        data_frame_done(s, cycle);
}

static uint64_t tape_byte_cycles(const rl_a8_sio *s, const rl_a8_tape_record *r)
{
    uint32_t baud = r->baud ? r->baud : 600u;
    return 10u * s->clock_num / (s->clock_den * baud);
}

static uint64_t tape_next_time(const rl_a8_sio *s)
{
    const rl_a8_tape *t = &s->tape;
    if (!t->records || t->record >= t->count)
        return UINT64_MAX;
    const rl_a8_tape_record *r = &t->records[t->record];
    return t->start + (uint64_t)(t->index + 1u) * tape_byte_cycles(s, r);
}

static uint64_t tape_next_cycle(const rl_a8_sio *s)
{
    const rl_a8_tape *t = &s->tape;
    if (!t->motor)
        return UINT64_MAX;
    uint64_t when = tape_next_time(s);
    if (when == UINT64_MAX)
        return UINT64_MAX;
    return t->motor_since + (when - t->base);
}

static void tape_skip_empty(rl_a8_sio *s)
{
    rl_a8_tape *t = &s->tape;
    while (t->record < t->count && t->records[t->record].length == 0) {
        t->record++;
        if (t->record < t->count)
            t->start += rl_a8_sio_us(s, (uint64_t)t->records[t->record].gap_ms * 1000u);
    }
}

void rl_a8_sio_tape_load(rl_a8_sio *s, const uint8_t *bytes, const rl_a8_tape_record *records, size_t count)
{
    rl_a8_tape *t = &s->tape;
    bool motor = t->motor;
    uint64_t since = t->motor_since;
    memset(t, 0, sizeof *t);
    t->bytes = bytes;
    t->records = records;
    t->count = count;
    t->motor = motor;
    t->motor_since = since;
    if (count)
        t->start = rl_a8_sio_us(s, (uint64_t)records[0].gap_ms * 1000u);
    tape_skip_empty(s);
}

void rl_a8_sio_motor_line(rl_a8_sio *s, bool level, uint64_t cycle)
{
/// coverage: a8/sio cassette.motor
    rl_a8_tape *t = &s->tape;
    bool on = !level;
    if (on == t->motor)
        return;
    rl_a8_sio_catch_up(s, cycle);
    if (on) {
        t->motor_since = cycle;
    } else {
        t->base += cycle - t->motor_since;
    }
    t->motor = on;
}

static void tape_deliver(rl_a8_sio *s, uint64_t cycle)
{
/// coverage: a8/sio cassette.records
    rl_a8_tape *t = &s->tape;
    const rl_a8_tape_record *r = &t->records[t->record];
    uint8_t byte = t->bytes[r->offset + t->index];
    uint64_t when = tape_next_time(s);
    t->index++;
    if (t->index >= r->length) {
        t->record++;
        t->index = 0;
        if (t->record < t->count)
            t->start = when + rl_a8_sio_us(s, (uint64_t)t->records[t->record].gap_ms * 1000u);
        tape_skip_empty(s);
    }
    if (s->pokey)
        rl_pokey_receive(s->pokey, cycle, byte);
}

uint64_t rl_a8_sio_next(const rl_a8_sio *s)
{
    uint64_t q = s->q_len ? s->q_cycle[s->q_head] : UINT64_MAX;
    uint64_t t = tape_next_cycle(s);
    return q < t ? q : t;
}

void rl_a8_sio_catch_up(rl_a8_sio *s, uint64_t cycle)
{
    for (;;) {
        uint64_t q = s->q_len ? s->q_cycle[s->q_head] : UINT64_MAX;
        uint64_t t = tape_next_cycle(s);
        uint64_t next = q < t ? q : t;
        if (next == UINT64_MAX || next > cycle)
            return;
        if (q <= t) {
            uint8_t byte = s->q_byte[s->q_head];
            s->q_head = (s->q_head + 1) % RL_A8_SIO_QUEUE;
            s->q_len--;
            if (s->pokey)
                rl_pokey_receive(s->pokey, q, byte);
        } else {
            tape_deliver(s, t);
        }
    }
}
