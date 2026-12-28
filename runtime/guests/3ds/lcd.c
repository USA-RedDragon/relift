/**
 * @file lcd.c
 * @brief The two LCDs: gsp::Lcd (3dbrew, GSP Services; libctru gsplcd.c)
 * keeps each screen's backlight and brightness, SetLcdForceBlack blanks
 * both, and a screen's picture is its framebuffer as PDC0 or PDC1 sets it
 * up (format, stride, the selected buffer, the stereo pair of the top one,
 * its wide mode), turned from the LCD's column scan-out to screen rows. In
 * wide mode the top screen's framebuffer holds 800 lines, each one column
 * of the panel at its full horizontal density, and the frame is 800 wide
 * (400, as in 2D mode, when the 800 lines are not all mapped: relift's
 * choice for a program that clears the mode bits with a 400-line buffer).
 */
#include "gsp.h"
#include "services.h"

#include <string.h>

enum {
    LCD_SET_BRIGHTNESS_RAW = 0x0A,
    LCD_SET_BRIGHTNESS = 0x0B,
    LCD_POWER_ON_ALL = 0x0F,
    LCD_POWER_OFF_ALL = 0x10,
    LCD_POWER_ON = 0x11,
    LCD_POWER_OFF = 0x12,
    LCD_SET_LED_FORCE_OFF = 0x13,
    LCD_GET_VENDORS = 0x14,
    LCD_GET_BRIGHTNESS = 0x15,
};

/** @brief The brightness level a screen starts at (the System Settings' middle level). */
#define DEFAULT_BRIGHTNESS 3u

static struct {
    bool black;
    bool off[2];
    uint32_t brightness[2];
    uint32_t fill[2];
} L = { .brightness = { DEFAULT_BRIGHTNESS, DEFAULT_BRIGHTNESS } };

/// coverage: 3ds/registers 0x10202000
uint32_t ctr_lcd_fill_read(uint32_t off) { return L.fill[off == CTR_BOTTOM_FILL]; }

void ctr_lcd_fill_write(uint32_t off, uint32_t value) { L.fill[off == CTR_BOTTOM_FILL] = value & 0x1ffffffu; }

void ctr_lcd_force_black(bool on) { L.black = on; }

void ctr_lcd_reset(void)
{
    L.black = false;
    L.fill[0] = L.fill[1] = 0;
    L.off[0] = L.off[1] = false;
    L.brightness[0] = L.brightness[1] = DEFAULT_BRIGHTNESS;
}

bool ctr_lcd_frame(uint32_t screen, uint32_t eye, uint8_t *rgb, uint32_t *width)
{
    ctr_gsp_screen s;
    ctr_gsp_screen_get(screen, &s);
    uint32_t w = screen ? CTR_BOTTOM_W : s.wide ? CTR_TOP_WIDE_W : CTR_TOP_W, h = CTR_SCREEN_H;
    uint32_t bpp = ctr_px_bytes(s.format), stride = s.stride ? s.stride : h * bpp;
    uint32_t pa = screen == 0 && s.stereo && eye == CTR_EYE_RIGHT ? s.right : s.left;
    uint32_t va = ctr_gsp_to_virt(pa);
    uint64_t need = (uint64_t)(w - 1u) * stride + (uint64_t)h * bpp;
    if (w == CTR_TOP_WIDE_W && va && !ctr_mem_ok(va, (uint32_t)need, false)) {
        w = CTR_TOP_W;
        need = (uint64_t)(w - 1u) * stride + (uint64_t)h * bpp;
    }
    size_t size = (size_t)w * h * 3u;
    if (width)
        *width = w;
    bool dark = L.black || !s.enabled || (L.off[screen & 1u] && !s.force_backlight);
    uint32_t fill = L.fill[screen & 1u];
    if (!dark && (fill & 0x1000000u)) {
        for (size_t i = 0; i < size; i += 3) {
            rgb[i] = (uint8_t)fill;
            rgb[i + 1] = (uint8_t)(fill >> 8);
            rgb[i + 2] = (uint8_t)(fill >> 16);
        }
        return true;
    }
    if (dark || !va || !ctr_mem_ok(va, (uint32_t)need, false)) {
        memset(rgb, 0, size);
        return false;
    }
    ctr_fb_to_rgb(s.format, (const uint8_t *)ctr_p.vm.base + va, stride, w, h, rgb);
    for (size_t i = 0; i < size; i += 3) {
        rgb[i] = (uint8_t)s.colour[rgb[i]];
        rgb[i + 1] = (uint8_t)(s.colour[rgb[i + 1]] >> 8);
        rgb[i + 2] = (uint8_t)(s.colour[rgb[i + 2]] >> 16);
    }
    return true;
}

/** @brief The screens of a gsp::Lcd screen mask (bit 0 top, bit 1 bottom). */
static void power(uint32_t mask, bool on)
{
    if (mask & 1u)
        L.off[0] = !on;
    if (mask & 2u)
        L.off[1] = !on;
}

static const char *lcd_command(uint32_t id)
{
    switch (id) {
    case LCD_SET_BRIGHTNESS_RAW:
        return "SetBrightnessRaw";
    case LCD_SET_BRIGHTNESS:
        return "SetBrightness";
    case LCD_POWER_ON_ALL:
        return "PowerOnAllBacklights";
    case LCD_POWER_OFF_ALL:
        return "PowerOffAllBacklights";
    case LCD_POWER_ON:
        return "PowerOnBacklight";
    case LCD_POWER_OFF:
        return "PowerOffBacklight";
    case LCD_SET_LED_FORCE_OFF:
        return "SetLedForceOff";
    case LCD_GET_VENDORS:
        return "GetVendors";
    case LCD_GET_BRIGHTNESS:
        return "GetBrightness";
    default:
        return NULL;
    }
}

/// coverage:region 3ds/ipc kind=cases prefix=gsp::Lcd:
static int lcd_handle(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    ctr_thread *t = ctr_self(c);
    uint32_t id = ctr_ipc_id(cmd[0]);
    ctr_ipc_req r;
    const char *why;
    uint32_t res = ctr_ipc_parse(t, cmd, &r, &why);
    ctr_ipc_req_free(&r);
    uint32_t normal = 1;
    if (res == CTR_OK)
        switch (id) {
        case LCD_SET_BRIGHTNESS:
        case LCD_SET_BRIGHTNESS_RAW: {
            uint32_t level = cmd[2];
            if (cmd[0] == ctr_ipc_header(id, 2, 0)) {
                uint32_t min = id == LCD_SET_BRIGHTNESS_RAW ? 0x10u : 1u;
                uint32_t max = id == LCD_SET_BRIGHTNESS_RAW ? 0xACu : 5u;
                level = level < min ? min : level > max ? max : level;
            }
            for (uint32_t i = 0; i < 2; i++)
                if (cmd[1] & (1u << i))
                    L.brightness[i] = level;
            break;
        }
        case LCD_POWER_ON_ALL:
        case LCD_POWER_OFF_ALL:
            power(3, id == LCD_POWER_ON_ALL);
            break;
        case LCD_POWER_ON:
        case LCD_POWER_OFF:
            power(cmd[1], id == LCD_POWER_ON);
            break;
        case LCD_SET_LED_FORCE_OFF:
            if (cmd[0] == ctr_ipc_header(id, 1, 0)) {
                uint8_t state = (uint8_t)cmd[1];
                rl_vm_kernel_write(&ctr_p.vm, CTR_SHARED_PAGE + 0x84u, &state, sizeof state);
            }
            break;
        case LCD_GET_VENDORS:
            cmd[2] = 0;
            normal = 2;
            break;
        case LCD_GET_BRIGHTNESS:
            cmd[2] = L.brightness[cmd[1] & 2u ? 1 : 0];
            normal = 2;
            break;
        default:
            return ctr_ipc_unknown(c, s, cmd[0]);
        }
    cmd[1] = res;
    ctr_ipc_reply(cmd, id, res == CTR_OK ? normal : 1, NULL, 0);
    return 0;
}

/// coverage:end
const ctr_service ctr_srv_gsp_lcd = { "gsp::Lcd", lcd_handle, lcd_command };
