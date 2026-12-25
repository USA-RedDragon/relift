/**
 * @file lcd.c
 * @brief The Pokémon Mini LCD controller and panel. Relift's own code from
 * the Epson SED1565 Series datasheet and pm-dev-docs LCD_Controller; the
 * panel's levels and blending follow PokeMini's output, checked by
 * check/oracle/pokemini.
 */
#include "lcd.h"

#include <string.h>

const uint8_t pm_lcd_levels[64][2] = {
    {0, 4},     {0, 4},     {0, 4},     {0, 4},     {0, 6},     {0, 11},    {0, 17},    {0, 24},
    {0, 31},    {0, 40},    {0, 48},    {0, 57},    {0, 67},    {0, 77},    {0, 88},    {0, 99},
    {0, 110},   {0, 122},   {0, 133},   {0, 146},   {0, 158},   {0, 171},   {0, 184},   {0, 198},
    {0, 212},   {0, 226},   {0, 240},   {0, 255},   {2, 255},   {5, 255},   {10, 255},  {15, 255},
    {21, 255},  {27, 255},  {34, 255},  {41, 255},  {48, 255},  {56, 255},  {64, 255},  {73, 255},
    {81, 255},  {90, 255},  {100, 255}, {109, 255}, {119, 255}, {129, 255}, {139, 255}, {149, 255},
    {160, 255}, {171, 255}, {182, 255}, {193, 255}, {204, 255}, {216, 255}, {228, 255}, {240, 255},
    {240, 255}, {240, 255}, {240, 255}, {240, 255}, {240, 255}, {240, 255}, {240, 255}, {240, 255},
};

static int pm(const pm_lcd *l, uint8_t rule) { return (l->pokemini & rule) != 0; }

static void set_levels(pm_lcd *l)
{
    if (l->bias) {
        l->dark0 = 240u;
        l->dark1 = 255u;
    } else {
        l->dark0 = pm_lcd_levels[l->volume][0];
        l->dark1 = pm_lcd_levels[l->volume][1];
    }
}

static void set_volume(pm_lcd *l, uint8_t value)
{
    l->volume = value & 0x3Fu;
    set_levels(l);
}

static void render(pm_lcd *l)
{
    for (unsigned i = 0; i < PM_LCD_HEIGHT * PM_LCD_WIDTH; i++) {
        unsigned n = l->history[i];
        unsigned lit = (n & 1u) + (n >> 1 & 1u) + (n >> 2 & 1u) + (n >> 3 & 1u);
        unsigned dark = ((unsigned)l->dark0 * (4u - lit) + (unsigned)l->dark1 * lit) >> 2;
        l->frame[i] = (uint8_t)(255u - dark);
    }
}

void pm_lcd_reset(pm_lcd *l, uint8_t pokemini)
{
    memset(l, 0, sizeof *l);
    l->pokemini = pokemini;
    if (pm(l, PM_LCD_PM_READ))
        l->last = 0x40u;
    set_volume(l, pm(l, PM_LCD_PM_VOLUME) ? 0x1Fu : 0x20u);
    render(l);
}

static void reset_command(pm_lcd *l)
{
    l->rmw = 0;
    l->indicator = 0;
    l->indicator_mode = 0;
    l->start = 0;
    l->column = 0;
    l->page = 0;
    l->scan = 0;
    l->ratio = 0;
    l->wait = 0;
    l->test = 0;
    l->rmw_column = 0;
    l->dummy = 1;
    set_volume(l, 0x20u);
    if (pm(l, PM_LCD_PM_RESET)) {
        l->adc = 0;
        l->bias = 0;
        l->all_on = 0;
        l->reverse = 0;
        l->on = 0;
    }
}

static unsigned address_column(const pm_lcd *l)
{
    return l->adc ? (PM_LCD_LAST_COLUMN - l->column) & 0xFFu : l->column;
}

static void advance(pm_lcd *l)
{
    l->column++;
    if (l->column > PM_LCD_LAST_COLUMN)
        l->column = PM_LCD_LAST_COLUMN;
}

void pm_lcd_command(pm_lcd *l, uint8_t value)
{
    if (l->wait == PM_LCD_WAIT_VOLUME) {
        l->wait = 0;
        set_volume(l, value);
        return;
    }
    if (l->wait == PM_LCD_WAIT_INDICATOR) {
        l->wait = 0;
        l->indicator_mode = value & 3u;
        return;
    }
    if (value <= 0x1Fu) {
        if (l->rmw)
            return;
        if (value <= 0x0Fu)
            l->column = (uint8_t)((l->column & 0xF0u) | value);
        else
            l->column = (uint8_t)((l->column & 0x0Fu) | (value & 0x0Fu) << 4);
        l->dummy = 1;
        return;
    }
    if (value <= 0x27u) {
        l->ratio = value & 7u;
        return;
    }
    if (value <= 0x2Fu) {
        l->power = value & 7u;
        return;
    }
    if (value >= 0x40u && value <= 0x7Fu) {
        l->start = value & 0x3Fu;
        return;
    }
    if (value >= 0xB0u && value <= 0xB8u) {
        l->page = value & 0x0Fu;
        return;
    }
    if (value >= 0xC0u && value <= 0xCFu) {
        l->scan = (value >> 3) & 1u;
        return;
    }
    if (value >= 0xF0u) {
        l->test = 1;
        return;
    }
    switch (value) {
    case 0x81u:
        l->wait = PM_LCD_WAIT_VOLUME;
        return;
    case 0xA0u:
    case 0xA1u:
        l->adc = value & 1u;
        return;
    case 0xA2u:
    case 0xA3u:
        l->bias = value & 1u;
        set_volume(l, l->volume);
        return;
    case 0xA4u:
    case 0xA5u:
        l->all_on = value & 1u;
        return;
    case 0xA6u:
    case 0xA7u:
        l->reverse = value & 1u;
        return;
    case 0xACu:
        if (!pm(l, PM_LCD_PM_INDICATOR))
            l->indicator = 0;
        return;
    case 0xADu:
        if (!pm(l, PM_LCD_PM_INDICATOR)) {
            l->indicator = 1;
            l->wait = PM_LCD_WAIT_INDICATOR;
        }
        return;
    case 0xAEu:
    case 0xAFu:
        l->on = value & 1u;
        return;
    case 0xE0u:
        l->rmw = 1;
        l->rmw_column = l->column;
        return;
    case 0xE2u:
        reset_command(l);
        return;
    case 0xE3u:
        l->test = 0;
        return;
    case 0xEEu:
        l->rmw = 0;
        l->column = l->rmw_column;
        return;
    default:
        return;
    }
}

void pm_lcd_write(pm_lcd *l, uint8_t value)
{
    if (l->wait == PM_LCD_WAIT_VOLUME) {
        l->wait = 0;
        set_volume(l, value);
        return;
    }
    l->ram[l->page][address_column(l)] = value;
    l->holder = value;
    advance(l);
    l->dummy = 1;
}

static int volume_query(pm_lcd *l)
{
    if (l->wait != PM_LCD_WAIT_VOLUME)
        return 0;
    l->wait = 0;
    set_volume(l, 0x3Fu);
    return 1;
}

uint8_t pm_lcd_status(pm_lcd *l)
{
    if (volume_query(l))
        return 0;
    return pm_lcd_peek(l, 0xFEu);
}

static uint8_t cell(const pm_lcd *l)
{
    uint8_t v = l->ram[l->page][address_column(l)];
    return l->page >= 8u ? v & 1u : v;
}

uint8_t pm_lcd_read(pm_lcd *l)
{
    if (volume_query(l)) {
        l->last = 0;
        return 0;
    }
    if (pm(l, PM_LCD_PM_READ)) {
        if (l->dummy) {
            l->dummy = 0;
            return l->last;
        }
        l->last = cell(l);
        if (!l->rmw) {
            advance(l);
            l->dummy = 1;
        }
        return l->last;
    }
    uint8_t out = l->holder;
    l->holder = cell(l);
    if (!l->rmw)
        advance(l);
    return out;
}

uint8_t pm_lcd_peek(const pm_lcd *l, uint8_t reg)
{
    if (reg == 0xFFu)
        return pm(l, PM_LCD_PM_READ) ? l->last : l->holder;
    if (pm(l, PM_LCD_PM_STATUS))
        return (uint8_t)(0x40u | (l->on ? 0x20u : 0x00u));
    return (uint8_t)((l->adc ? 0x00u : 0x40u) | (l->on ? 0x00u : 0x20u));
}

void pm_lcd_copy(pm_lcd *l, const uint8_t *fb)
{
    for (unsigned p = 0; p < 8u; p++) {
        for (unsigned c = 0; c < PM_LCD_WIDTH; c++) {
            unsigned col = l->adc ? PM_LCD_LAST_COLUMN - c : c;
            l->ram[p][col] = fb[p * PM_LCD_WIDTH + c];
        }
    }
    l->holder = fb[8u * PM_LCD_WIDTH - 1u];
    l->page = 7;
    l->column = PM_LCD_WIDTH;
    l->rmw = 0;
    l->dummy = 1;
}

int pm_lcd_lit(const pm_lcd *l, unsigned x, unsigned y)
{
    if (!l->on || (!pm(l, PM_LCD_PM_POWER) && l->power != 7u))
        return 0;
    if (l->all_on)
        return 1;
    unsigned line;
    if (!l->scan)
        line = (y + l->start) & 63u;
    else if (pm(l, PM_LCD_PM_SCAN))
        line = 63u - ((y + l->start) & 63u);
    else
        line = (l->start + 63u - y) & 63u;
    unsigned bit = (l->ram[line >> 3][x] >> (line & 7u)) & 1u;
    return (int)(bit ^ l->reverse);
}

void pm_lcd_refresh(pm_lcd *l)
{
    for (unsigned y = 0; y < PM_LCD_HEIGHT; y++) {
        for (unsigned x = 0; x < PM_LCD_WIDTH; x++) {
            unsigned i = y * PM_LCD_WIDTH + x;
            l->history[i] = (uint8_t)((pm_lcd_lit(l, x, y) ? 8u : 0u) | (l->history[i] >> 1));
        }
    }
    l->refreshes++;
    render(l);
}
