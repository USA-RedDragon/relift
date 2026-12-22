/** @file wii_bt.c
 * @brief USB HCI controller and the remote ends of its HID L2CAP links.
 * Bluetooth Core v2.0, Vol 2 Part E and Vol 3 Part A. No host Bluetooth.
 */
#include "input_sample.h"
#include "wii_bt.h"
#include "wii_remote.h"
#include "wii_input.h"
#include <relift/audio.h>
#include <relift/pad_audio.h>
#include <stdlib.h>
#include <string.h>

enum { SLOTS = 4, DEPTH = 64, CONTROL = 0x40, INTERRUPT = 0x41 };
typedef struct packet {
    uint8_t bytes[260];
    unsigned len;
} packet;
typedef struct queue {
    packet items[DEPTH];
    unsigned head, count;
} queue;
typedef struct link_state {
    rl_wii_remote remote;
    rl_audio_out *audio;
    unsigned rate;
    unsigned handle, peer[2];
    bool requested, connected, incoming, configured[2], accepted[2];
    uint8_t id;
    unsigned opening;
} link_state;
struct rl_wii_bt {
    queue events, acl;
    link_state links[SLOTS];
    rl_wii_controls controls;
    bool scan;
    uint64_t now, next, discover;
};

static unsigned le(const uint8_t *p) { return p[0] + 256u * p[1]; }
static void put(uint8_t *p, unsigned v)
{
    p[0] = v;
    p[1] = v >> 8;
}
static void address(uint8_t *p, unsigned handle)
{
    memcpy(p, (uint8_t[]){handle, handle ? 1 : 0, 0, 0, 0, 2}, 6);
    if (!handle)
        p[0] = 1;
}
static void stop(link_state *l)
{
    rl_audio_close(l->audio);
    if (l->remote.rumble)
        rl_pad_haptics(l->handle - 1, 0, &(rl_haptic){0});
}

static void play(link_state *l, bool previous)
{
    rl_wii_remote *r = &l->remote;
    if (previous != r->rumble)
        rl_pad_haptics(l->handle - 1, 0, &(rl_haptic){r->rumble ? 1.0f : 0.0f, 160, 0, 320});
    if (!r->frames)
        return;
    if (l->rate != r->rate) {
        rl_audio_close(l->audio);
        l->audio = rl_audio_open(r->rate, 2);
        l->rate = r->rate;
        rl_audio_pause(l->audio, false);
    }
    int16_t stereo[80];
    for (unsigned i = 0; i < r->frames; i++)
        stereo[2 * i] = stereo[2 * i + 1] = r->samples[i];
    rl_audio_write(l->audio, stereo, r->frames);
}

static void reset(rl_wii_bt *bt)
{
    bt->events.count = bt->acl.count = 0;
    bt->scan = false;
    for (unsigned i = 0; i < SLOTS; i++) {
        link_state *l = bt->links + i;
        stop(l);
        *l = (link_state){.handle = i + 1};
        rl_wii_remote_init(&l->remote, RL_WII_NUNCHUK);
    }
}
rl_wii_bt *rl_wii_bt_create(void)
{
    rl_wii_bt *bt = calloc(1, sizeof *bt);
    if (bt) {
        rl_wii_controls_init(&bt->controls);
        reset(bt);
    }
    return bt;
}
void rl_wii_bt_destroy(rl_wii_bt *bt)
{
    if (bt)
        for (unsigned i = 0; i < SLOTS; i++)
            stop(&bt->links[i]);
    free(bt);
}

static void push(queue *q, const uint8_t *p, unsigned n)
{
    if (q->count == DEPTH || n > sizeof q->items[0].bytes)
        return;
    packet *item = &q->items[(q->head + q->count++) % DEPTH];
    memcpy(item->bytes, p, n);
    item->len = n;
}
static int pop(queue *q, uint8_t *p, size_t n)
{
    if (!q->count)
        return 0;
    packet *item = &q->items[q->head];
    if (item->len > n)
        return -4;
    memcpy(p, item->bytes, item->len);
    q->head = (q->head + 1) % DEPTH;
    q->count--;
    return (int)item->len;
}
static void event(rl_wii_bt *bt, unsigned code, const uint8_t *bytes, unsigned n)
{
    uint8_t p[257] = {code, n};
    memcpy(p + 2, bytes, n);
    push(&bt->events, p, n + 2);
}
static void acl(rl_wii_bt *bt, link_state *l, unsigned cid, const uint8_t *bytes, unsigned n)
{
    uint8_t p[260];
    if (!cid || n > sizeof p - 8)
        return;
    put(p, 0x2000 | l->handle);
    put(p + 2, n + 4);
    put(p + 4, n);
    put(p + 6, cid);
    memcpy(p + 8, bytes, n);
    push(&bt->acl, p, n + 8);
}
static void signal_peer(rl_wii_bt *bt, link_state *l, unsigned code, unsigned id, const uint8_t *payload, unsigned n)
{
    uint8_t p[252] = {code, id};
    if (n > sizeof p - 4)
        return;
    put(p + 2, n);
    memcpy(p + 4, payload, n);
    acl(bt, l, 1, p, n + 4);
}
static void configure(rl_wii_bt *bt, link_state *l, unsigned ch, unsigned cid)
{
    if (cid < 64)
        return;
    l->peer[ch] = cid;
    uint8_t p[] = {0, 0, 0, 0, 1, 2, 185, 0};
    put(p, cid);
    signal_peer(bt, l, 4, ++l->id, p, sizeof p);
}
static void signaling(rl_wii_bt *bt, link_state *l, const uint8_t *p, unsigned len)
{
    while (len >= 4) {
        unsigned op = p[0], id = p[1], n = le(p + 2);
        if (n > len - 4)
            return;
        p += 4;
        len -= 4 + n;
        unsigned a = n >= 2 ? le(p) : 0, b = n >= 4 ? le(p + 2) : 0;
        uint8_t rsp[8] = {0};
        if (op == 2 && n == 4) {
            bool hid = a == 17 || a == 19;
            unsigned ch = a == 19;
            put(rsp, hid ? CONTROL + ch : 0);
            put(rsp + 2, b);
            rsp[4] = hid ? 0 : 2;
            signal_peer(bt, l, 3, id, rsp, 8);
            if (hid)
                configure(bt, l, ch, b);
        } else if (op == 3 && n == 8 && b >= CONTROL && b <= INTERRUPT && !le(p + 4)) {
            configure(bt, l, b - CONTROL, a);
        } else if (op == 4 && n >= 4 && a >= CONTROL && a <= INTERRUPT) {
            unsigned ch = a - CONTROL;
            put(rsp, l->peer[ch]);
            signal_peer(bt, l, 5, id, rsp, 6);
            l->accepted[ch] = true;
        } else if (op == 5 && n >= 6 && !le(p + 4)) {
            for (unsigned ch = 0; ch < 2; ch++)
                if (a == CONTROL + ch || a == l->peer[ch])
                    l->configured[ch] = true;
        } else if (op == 6 && n == 4 && a >= CONTROL && a <= INTERRUPT) {
            signal_peer(bt, l, 7, id, p, 4);
            l->peer[a - CONTROL] = 0;
        } else if (op == 8)
            signal_peer(bt, l, 9, id, p, n);
        else if (op == 10 && n == 2) {
            put(rsp, a);
            rsp[2] = 1;
            signal_peer(bt, l, 11, id, rsp, 4);
        }
        p += n;
    }
}
static void report(rl_wii_bt *bt, link_state *l, uint8_t *p, unsigned n)
{
    if (!n)
        return;
    p[0] = 0xa1;
    acl(bt, l, l->peer[1], p, n + 1);
}
static int outgoing(rl_wii_bt *bt, uint8_t *p, size_t n)
{
    if (n < 8 || le(p + 2) != n - 4 || le(p + 4) != n - 8)
        return -4;
    unsigned h = le(p) & 4095, cid = le(p + 6);
    if (!h || h > SLOTS || !bt->links[h - 1].connected)
        return -4;
    link_state *l = &bt->links[h - 1];
    if (cid == 1)
        signaling(bt, l, p + 8, n - 8);
    else if ((cid == CONTROL || cid == INTERRUPT) && n >= 11 && (p[8] == 0x52 || p[8] == 0xa2)) {
        uint8_t reply[23];
        bool previous = l->remote.rumble;
        unsigned size = rl_wii_remote_output(&l->remote, p + 9, n - 9, reply + 1);
        play(l, previous);
        if (p[8] == 0x52)
            acl(bt, l, l->peer[0], (uint8_t[]){0}, 1);
        report(bt, l, reply, size);
    }
    event(bt, 19, (uint8_t[]){1, h, 0, 1, 0}, 5);
    return (int)n;
}
static void status(rl_wii_bt *bt, unsigned op, unsigned error) { event(bt, 15, (uint8_t[]){error, 1, op, op >> 8}, 4); }
static int command(rl_wii_bt *bt, const uint8_t *p, size_t n)
{
    if (n < 3 || p[2] != n - 3)
        return -4;
    unsigned op = le(p), len = 4;
    uint8_t reply[255] = {1, p[0], p[1], 0};
    uint8_t *data = reply + 4;
    const uint8_t *arg = p + 3;
    unsigned h = n >= 5 ? le(arg) & 4095 : 0;
    static const uint8_t features[8] = {0xbf, 0xee, 0x8d, 0xfe, 0xdb, 0xff, 0x59, 0};
    switch (op) {
    case 0x0c03:
        reset(bt);
        break;
    case 0x0c1a:
        if (n != 4)
            return -4;
        /* Only turning page scan on starts the wait for a Remote; rewriting the value already set changes nothing. */
        if ((arg[0] & 2) && !bt->scan)
            bt->discover = bt->now + 100;
        bt->scan = arg[0] & 2;
        break;
    case 0x1001:
        memcpy(data, (uint8_t[]){3, 0, 0, 3, 15, 0, 0, 0}, 8);
        len += 8;
        break;
    case 0x1003:
        memcpy(data, features, 8);
        len += 8;
        break;
    case 0x1005:
        memcpy(data, (uint8_t[]){0x53, 1, 64, 10, 0, 0, 0}, 7);
        len += 7;
        break;
    case 0x1009:
        address(data, 0);
        len += 6;
        break;
    case 0x0c0d: {
        uint8_t records[1 + 22 * SLOTS] = {SLOTS};
        for (unsigned i = 0; i < SLOTS; i++)
            address(records + 1 + i * 22, i + 1);
        event(bt, 21, records, sizeof records);
        put(data, 16);
        put(data + 2, SLOTS);
        len += 4;
        break;
    }
    case 0x0c11:
        data[0] = 1;
        len++;
        break;
    case 0x0c12:
        len += 2;
        break;
    case 0x0c35:
        return (int)n;
    case 0x0401:
        status(bt, op, 0);
        for (unsigned i = 1; i <= SLOTS; i++) {
            uint8_t result[15] = {1};
            address(result + 1, i);
            result[7] = 1;
            result[10] = 4;
            result[11] = 0x25;
            event(bt, 2, result, sizeof result);
        }
        event(bt, 1, (uint8_t[]){0}, 1);
        return (int)n;
    case 0x0419: {
        if (n < 9)
            return -4;
        status(bt, op, 0);
        uint8_t name[255] = {0};
        memcpy(name + 1, arg, 6);
        memcpy(name + 7, "Nintendo RVL-CNT-01", 20);
        event(bt, 7, name, sizeof name);
        return (int)n;
    }
    case 0x0405:
    case 0x0409: {
        if (n < 9)
            return -4;
        h = arg[0];
        uint8_t connected[11] = {0, h, 0};
        address(connected + 3, h);
        if (!h || h > SLOTS || memcmp(arg, connected + 3, 6)) {
            status(bt, op, 2);
            return (int)n;
        }
        if (!rl_wii_controls_remote(h - 1)) {
            /* A Remote that is off never answers the page: Page Timeout, no handle. */
            status(bt, op, 0);
            connected[0] = 4;
            connected[1] = 0;
            event(bt, 3, connected, sizeof connected);
            return (int)n;
        }
        link_state *l = bt->links + h - 1;
        l->connected = true;
        l->incoming = op == 0x409;
        status(bt, op, 0);
        connected[9] = 1;
        event(bt, 3, connected, sizeof connected);
        return (int)n;
    }
    case 0x0406:
    case 0x0411:
    case 0x0413:
    case 0x041b:
    case 0x041d:
    case 0x0803:
    case 0x0804: {
        if (!h || h > SLOTS) {
            status(bt, op, 2);
            return (int)n;
        }
        status(bt, op, 0);
        uint8_t e[11] = {0, h, 0};
        if (op == 0x406) {
            link_state *l = bt->links + h - 1;
            stop(l);
            *l = (link_state){.handle = h};
            rl_wii_remote_init(&l->remote, RL_WII_NUNCHUK);
            e[3] = 0x16;
            event(bt, 5, e, 4);
        } else if (op == 0x411)
            event(bt, 6, e, 3);
        else if (op == 0x413) {
            e[3] = 1;
            event(bt, 8, e, 4);
        } else if (op == 0x41b) {
            memcpy(e + 3, features, 8);
            event(bt, 11, e, 11);
        } else if (op == 0x41d) {
            e[3] = 3;
            e[4] = 15;
            event(bt, 12, e, 8);
        } else {
            e[3] = op == 0x803 ? 2 : 0;
            e[4] = 8;
            event(bt, 20, e, 6);
        }
        return (int)n;
    }
    case 0x080d:
    case 0x0c37:
        put(data, h);
        len += 2;
        break;
    default:
        /* Controller configuration and vendor patch commands have no side effects. */
        if ((op >> 10) != 3 && (op >> 10) != 63 && (op >> 10) != 2)
            reply[3] = 1;
        break;
    }
    event(bt, 14, reply, len);
    return (int)n;
}
int rl_wii_bt_transfer(rl_wii_bt *bt, uint8_t ep, uint8_t *data, size_t n)
{
    if (!bt || !data || !n)
        return -4;
    switch (ep) {
    case 0:
        return command(bt, data, n);
    case 2:
        return outgoing(bt, data, n);
    case 0x81:
        return pop(&bt->events, data, n);
    case 0x82:
        return pop(&bt->acl, data, n);
    default:
        return -4;
    }
}
void rl_wii_bt_tick(rl_wii_bt *bt, uint64_t milliseconds)
{
    if (!bt || milliseconds < bt->next)
        return;
    bt->now = milliseconds;
    bt->next = milliseconds + 5;
    rl_input_snapshot snapshot;
    rl_gc_input_sample(&snapshot);
    for (unsigned i = 0; i < SLOTS; i++) {
        link_state *l = bt->links + i;
        if (!l->connected) {
            if (!l->requested && bt->scan && milliseconds >= bt->discover && bt->events.count < DEPTH &&
                rl_wii_controls_remote(i)) {
                uint8_t req[10] = {0, 0, 0, 0, 0, 0, 4, 0x25, 0, 1};
                address(req, i + 1);
                event(bt, 4, req, sizeof req);
                l->requested = true;
                bt->discover = milliseconds + 250;
            }
            continue;
        }
        if (bt->acl.count >= DEPTH - 8)
            continue;
        if (l->incoming && l->opening < 2 && (!l->opening || (l->configured[0] && l->accepted[0]))) {
            unsigned ch = l->opening++;
            signal_peer(bt, l, 2, ++l->id, (uint8_t[]){17 + 2 * ch, 0, CONTROL + ch, 0}, 4);
        }
        if (l->configured[1] && l->accepted[1]) {
            uint8_t b[23];
            enum rl_wii_extension ext = rl_wii_controls_extension(i);
            if (ext != l->remote.extension) {
                rl_wii_remote fresh;
                rl_wii_remote_init(&fresh, ext);
                memcpy(l->remote.ext, fresh.ext, sizeof fresh.ext);
                l->remote.extension = ext;
                l->remote.legacy = false;
                l->remote.mode = 0;
                uint8_t request[] = {0x15, l->remote.rumble};
                unsigned count = rl_wii_remote_output(&l->remote, request, 2, b + 1);
                report(bt, l, b, count);
            }
            rl_wii_controls_sample(&bt->controls, i, &snapshot, milliseconds, &l->remote.input);
            unsigned n = rl_wii_remote_poll(&l->remote, b + 1);
            report(bt, l, b, n);
        }
    }
}