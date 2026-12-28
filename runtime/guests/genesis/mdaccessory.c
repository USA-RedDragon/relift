#include "mdaccessory.h"

#include <relift/settings.h>
#include <string.h>

static const char *const devices[] = {"none", "pad3", "pad6", "mouse", "mouse2", "printer", "keypad",
                                     "sega-tap", "ea-tap", "keyboard", "sms-pad", "saturn-pad", "sms-paddle"};

#define CONTROLLER_CHOICES(X) \
    X(MD_IO_NONE, "none", "None") \
    X(MD_IO_PAD3, "pad3", "3-button controller") \
    X(MD_IO_PAD6, "pad6", "6-button controller") \
    X(MD_IO_SPORTS_PAD_RELATIVE, "sports-relative", "Sports Pad") \
    X(MD_IO_MOUSE, "mouse", "Mega Mouse") \
    X(MD_IO_MOUSE2, "mouse2", "Sega Mouse") \
    X(MD_IO_PRINTER, "printer", "Thermal Printer") \
    X(MD_IO_TEN_KEY, "keypad", "Ten Key Pad") \
    X(MD_IO_SEGA_TAP, "sega-tap", "Sega Team Player") \
    X(MD_IO_EA_TAP, "ea-tap", "EA 4-Way Play") \
    X(MD_IO_SATURN_KEYBOARD, "keyboard", "Saturn Keyboard") \
    X(MD_IO_SMS_PAD, "sms-pad", "Master System Control Pad") \
    X(MD_IO_SATURN_PAD, "saturn-pad", "Saturn Control Pad") \
    X(MD_IO_SMS_PADDLE, "sms-paddle", "Paddle Control")
#define AS_ID(device_, id_, label_) id_,
#define AS_LABEL(device_, id_, label_) label_,
#define AS_DEVICE(device_, id_, label_) device_,
static const char *const controller_ids[] = {CONTROLLER_CHOICES(AS_ID)};
static const char *const controller_labels[] = {CONTROLLER_CHOICES(AS_LABEL)};
static const md_io_device controller_devices[] = {CONTROLLER_CHOICES(AS_DEVICE)};
#undef AS_ID
#undef AS_LABEL
#undef AS_DEVICE
#undef CONTROLLER_CHOICES

#define CONTROLLER(key_, label_) {.key = key_, .type = RL_SETTING_ENUM, .label = label_, .page = "Controls", \
                                 .guests = "genesis", .apply = RL_APPLY_START, .def_int = 2, \
                                 .choices = controller_ids, .choice_labels = controller_labels, \
                                 .nchoices = sizeof controller_ids / sizeof controller_ids[0]}
#define DEVICE(key_, def_) {.key = key_, .type = RL_SETTING_ENUM, .label = key_, .audience = RL_AUDIENCE_DEBUG, \
                            .apply = RL_APPLY_START, .def_int = def_, .choices = devices, \
                            .nchoices = sizeof devices / sizeof devices[0]}
static const rl_setting_def options[] = {
    CONTROLLER("genesis.p1.device", "Controller 1"), CONTROLLER("genesis.p2.device", "Controller 2"),
    DEVICE("genesis.ext.device", MD_IO_NONE),
    DEVICE("genesis.p1.slot1", MD_IO_PAD6), DEVICE("genesis.p1.slot2", MD_IO_PAD6),
    DEVICE("genesis.p1.slot3", MD_IO_PAD6), DEVICE("genesis.p1.slot4", MD_IO_PAD6),
    DEVICE("genesis.p2.slot1", MD_IO_PAD6), DEVICE("genesis.p2.slot2", MD_IO_PAD6),
    DEVICE("genesis.p2.slot3", MD_IO_PAD6), DEVICE("genesis.p2.slot4", MD_IO_PAD6),
    {.key = "genesis.keyboard.japanese", .type = RL_SETTING_BOOL, .label = "Japanese Saturn keyboard",
     .apply = RL_APPLY_START, .audience = RL_AUDIENCE_DEBUG},
};
#undef DEVICE
#undef CONTROLLER

bool md_accessories_declare(void)
{
    return rl_settings_declare(options, sizeof options / sizeof options[0]) >= 0;
}

static bool printer_busy(const void *opaque)
{
    const rl_mdprinter *printer = opaque;
    return printer->failed_page || printer->allocation_failed;
}

static void printer_byte(void *printer, uint8_t data)
{
    rl_mdprinter_feed(printer, data);
}

void md_accessories_attach(md_accessories *a, md_io *io)
{
    memset(a, 0, sizeof *a);
    bool ea = false, printer = false;
    for (unsigned port = 0; port < 3; port++) {
        int selected = rl_setting_enum(options[port].key);
        md_io_device device = port < 2 ? controller_devices[selected] : (md_io_device)selected;
        if ((ea && port == 1) || (device == MD_IO_EA_TAP && port != 0) ||
            (device == MD_IO_SEGA_TAP && port == 2) || (device == MD_IO_PRINTER && printer))
            device = MD_IO_NONE;
        md_io_connect(io, port, device);
        md_io_port *p = &io->port[port];
        device = (md_io_device)p->device;
        if (device == MD_IO_SATURN_KEYBOARD)
            p->keyboard.japanese = rl_setting_bool("genesis.keyboard.japanese");
        if (device == MD_IO_PRINTER) {
            printer = true;
            p->printer_byte = printer_byte;
            p->printer_busy = printer_busy;
            p->printer_user = &a->printer;
        }
        if (device == MD_IO_SEGA_TAP || device == MD_IO_EA_TAP) {
            ea = device == MD_IO_EA_TAP;
            for (unsigned i = 0; i < 4; i++) {
                md_io_device slot = (md_io_device)rl_setting_enum(options[3 + 4 * port + i].key);
                if (slot >= MD_IO_PRINTER || (ea && (slot == MD_IO_MOUSE || slot == MD_IO_MOUSE2)))
                    slot = MD_IO_NONE;
                p->tap[i].device = slot;
            }
        }
    }
}

void md_accessories_power_on_pads(md_io *io, const uint16_t player_buttons[RL_INPUT_PADS])
{
    for (unsigned port = 0; port < 2; ++port)
        if (io->port[port].device == MD_IO_PAD6 && (player_buttons[port] & MD_PAD_MODE))
            md_io_connect(io, port, MD_IO_PAD3);
}

static bool key_down(const rl_input_snapshot *s, unsigned hid)
{
    return (s->keys[hid / 64] & (UINT64_C(1) << (hid % 64))) != 0;
}

/** @brief USB HID usages mapped to the Saturn keyboard scan codes listed by Plutiedev. */
static const uint8_t saturn[256] = {
    [4] = 0x1C, 0x32, 0x21, 0x23, 0x24, 0x2B, 0x34, 0x33, 0x43, 0x3B, 0x42, 0x4B, 0x3A,
    0x31, 0x44, 0x4D, 0x15, 0x2D, 0x1B, 0x2C, 0x3C, 0x2A, 0x1D, 0x22, 0x35, 0x1A,
    [0x1E] = 0x16, 0x1E, 0x26, 0x25, 0x2E, 0x36, 0x3D, 0x3E, 0x46, 0x45,
    [0x28] = 0x5A, 0x76, 0x66, 0x0D, 0x29, 0x4E, 0x55, 0x54, 0x5B, 0x5D,
    [0x33] = 0x4C, 0x52, 0x0E, 0x41, 0x49, 0x4A, 0x58,
    [0x3A] = 0x05, 0x06, 0x04, 0x0C, 0x03, 0x0B, 0x83, 0x0A, 0x01, 0x09, 0x78, 0x07,
    [0x46] = 0x84, 0x7E, 0x82, 0x81, 0x87, 0x8B, 0x85, 0x88, 0x8C, 0x8D, 0x86, 0x8A, 0x89,
    [0x53] = 0x77, 0x80, 0x7C, 0x7B, 0x79, 0x19, 0x69, 0x72, 0x7A, 0x6B, 0x73, 0x74,
    0x6C, 0x75, 0x7D, 0x70, 0x71,
    [0x65] = 0x2F, [0xE0] = 0x14, 0x12, 0x11, 0x1F, 0x18, 0x59, 0x17, 0x27,
};

static uint8_t keyboard_scancode(const md_io_keyboard *k, unsigned hid)
{
    if (!k->japanese)
        return saturn[hid];
    if (hid >= 0x53 && hid <= 0x63)
        return 0;
    switch (hid) {
    case 0x34: return 0x52;
    case 0x87: return 0x51;
    case 0x88: return 0x13;
    case 0x89: return 0x6a;
    case 0x8a: return 0x64;
    case 0x8b: return 0x67;
    default: return saturn[hid];
    }
}

static void keyboard_sample(md_io_keyboard *k, uint64_t old[4], const rl_input_snapshot *s)
{
    uint32_t mods = s->modifiers;
    if (!k->japanese)
        k->locks = (uint8_t)(((mods & 0x10u) >> 2) | ((mods & 0x20u) >> 4) | ((mods & 0x40u) >> 6));
    for (unsigned hid = 0; hid < sizeof saturn; hid++) {
        uint64_t bit = UINT64_C(1) << (hid % 64);
        uint64_t *word = &old[hid / 64];
        bool was = (*word & bit) != 0;
        bool down = key_down(s, hid);
        uint8_t code = keyboard_scancode(k, hid);
        if (!code || was == down)
            continue;
        if (k->count >= MD_IO_KEYS)
            return;
        unsigned slot = (k->head + k->count) % MD_IO_KEYS;
        k->event[slot] = (md_io_key_event){.code = code, .down = down};
        k->count++;
        if (down)
            *word |= bit;
        else
            *word &= ~bit;
    }
}

static void keypad_sample(uint8_t data[10], const rl_input_snapshot *s)
{
    static const struct { uint8_t hid, byte, value; } keys[] = {
        {0x2A, 0, 0x80}, {0x29, 0, 0x40}, {0x4B, 2, 0x80}, {0x3E, 2, 0x20},
        {0x58, 3, 0x80}, {0x3F, 3, 0x40}, {0x45, 3, 0x10},
        {0x62, 4, 1}, {0x59, 4, 2}, {0x5A, 4, 4}, {0x5B, 4, 8}, {0x5C, 4, 16},
        {0x5D, 4, 32}, {0x5E, 4, 64}, {0x5F, 4, 128}, {0x60, 5, 1}, {0x61, 5, 2},
        {0x57, 5, 0x80}, {0x4E, 6, 8}, {0x55, 6, 1}, {0x52, 7, 4}, {0x4F, 7, 2},
        {0x51, 9, 0x20}, {0x50, 9, 1},
    };
    memset(data, 0, 10);
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (key_down(s, keys[i].hid))
            data[keys[i].byte] |= keys[i].value;
}

static int32_t add_motion(int32_t first, int32_t second)
{
    int64_t v = (int64_t)first + second;
    return v < INT32_MIN ? INT32_MIN : v > INT32_MAX ? INT32_MAX : (int32_t)v;
}

static bool mouse_kind(md_io_device device)
{
    return device == MD_IO_MOUSE || device == MD_IO_MOUSE2;
}

void md_accessories_sample(md_accessories *a, md_io *io, const rl_input_snapshot *s,
                           const uint16_t player_buttons[RL_INPUT_PADS])
{
    int32_t dy = s->pointer.dy == INT32_MIN ? INT32_MAX : -s->pointer.dy;
    uint8_t mouse = (uint8_t)(s->pointer.buttons & 7u);
    for (unsigned port = 0; port < 3; port++) {
        md_io_port *p = &io->port[port];
        uint16_t bits = player_buttons[port];
        if (p->device == MD_IO_PAD3 || p->device == MD_IO_PAD6 || p->device == MD_IO_SMS_PAD) {
            md_io_set_buttons(io, port, bits);
        } else if (p->device == MD_IO_SMS_PADDLE) {
            md_io_move_paddle(io, port, s->pointer.dx);
            md_io_set_buttons(io, port, (s->pointer.buttons & (1u << RL_PTR_LEFT)) ? MD_PAD_B : bits & MD_PAD_B);
        } else if (p->device == MD_IO_SPORTS_PAD_RELATIVE) {
            md_io_add_mouse(io, port, s->pointer.dx, dy, 0);
            if (mouse & (1u << RL_PTR_LEFT))
                bits |= MD_PAD_B;
            if (mouse & (1u << RL_PTR_RIGHT))
                bits |= MD_PAD_C;
            md_io_set_buttons(io, port, bits);
        } else if (p->device == MD_IO_SATURN_PAD) {
            const rl_input_pad *pad = &s->pads[port];
            if (pad->connected) {
                if (pad->buttons & (1u << RL_BTN_LEFT_TRIGGER))
                    bits |= MD_PAD_L;
                if (pad->buttons & (1u << RL_BTN_RIGHT_TRIGGER))
                    bits |= MD_PAD_R;
            }
            md_io_set_buttons(io, port, bits);
        } else if (mouse_kind((md_io_device)p->device)) {
            md_io_add_mouse(io, port, s->pointer.dx, dy, (uint8_t)(mouse | (bits & MD_PAD_START ? 8u : 0u)));
        } else if (p->device == MD_IO_SATURN_KEYBOARD) {
            keyboard_sample(&p->keyboard, a->keys[port], s);
        } else if (p->device == MD_IO_TEN_KEY) {
            keypad_sample(p->keypad, s);
        } else if (p->device == MD_IO_SEGA_TAP || p->device == MD_IO_EA_TAP) {
            for (unsigned i = 0; i < 4; i++) {
                unsigned player = p->device == MD_IO_EA_TAP ? i : i == 0 ? port : 1 + 3 * port + i;
                md_io_slot *slot = &p->tap[i];
                slot->buttons = player_buttons[player];
                if (mouse_kind(slot->device)) {
                    slot->mouse.dx = add_motion(slot->mouse.dx, s->pointer.dx);
                    slot->mouse.dy = add_motion(slot->mouse.dy, dy);
                    slot->mouse.buttons = (uint8_t)(mouse | (slot->buttons & MD_PAD_START ? 8u : 0u));
                }
            }
        }
    }
}

bool md_accessories_flush(md_accessories *a, const char *save_dir)
{
    return rl_mdprinter_flush(&a->printer, save_dir);
}

void md_accessories_free(md_accessories *a, md_io *io)
{
    for (unsigned i = 0; i < 3; i++)
        if (io->port[i].printer_user == &a->printer) {
            io->port[i].printer_user = NULL;
            io->port[i].printer_byte = NULL;
            io->port[i].printer_busy = NULL;
        }
    rl_mdprinter_reset(&a->printer);
}
