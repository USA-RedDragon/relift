/**
 * @file cio.c
 * @brief CIO and the resident handlers of the HLE OS (os.h): CIOV over the
 * eight IOCBs with the handler search in HATABS, OPEN, CLOSE, GET and PUT
 * RECORD and CHARACTERS, STATUS and SPECIAL (with the soft open of a closed
 * IOCB), and the E: screen editor, S: graphics modes 0-15 with DRAWTO and
 * FILL, K: keyboard, P: printer (no printer answers) and C: cassette read
 * handlers (Atari OS User's Manual, De Re Atari, Mapping the Atari; facts
 * only). Screen memory sits under RAMTOP as the ROM places it, within a
 * few bytes: programs find it through SAVMSC, TXTMSC and SDLSTL.
 */
#include "os_int.h"

/** @brief One graphics mode: ANTIC mode, rows full and split, bytes per row, bits per pixel (0 text), pixels per row. */
typedef struct gmode {
    uint8_t antic;
    uint8_t rows, split_rows;
    uint8_t row_bytes;
    uint8_t bpp;
    uint16_t cols;
    uint8_t prior;
} gmode;

static const gmode modes[16] = {
    {0x02, 24, 24, 40, 0, 40, 0x00},  {0x06, 24, 20, 20, 0, 20, 0x00},  {0x07, 12, 10, 20, 0, 20, 0x00},
    {0x08, 24, 20, 10, 2, 40, 0x00},  {0x09, 48, 40, 10, 1, 80, 0x00},  {0x0A, 48, 40, 20, 2, 80, 0x00},
    {0x0B, 96, 80, 20, 1, 160, 0x00}, {0x0D, 96, 80, 40, 2, 160, 0x00}, {0x0F, 192, 160, 40, 1, 320, 0x00},
    {0x0F, 192, 192, 40, 4, 80, 0x40}, {0x0F, 192, 192, 40, 4, 80, 0x80}, {0x0F, 192, 192, 40, 4, 80, 0xC0},
    {0x04, 24, 20, 40, 0, 40, 0x00},  {0x05, 12, 10, 40, 0, 40, 0x00},  {0x0C, 192, 160, 20, 1, 160, 0x00},
    {0x0E, 192, 160, 40, 2, 160, 0x00},
};

/** @brief The text area the editor works on: full screen mode 0, or the split screen's text window. */
typedef struct area {
    uint16_t base;
    uint16_t row_at, col_at;
    uint8_t rows;
    bool window;
} area;

static area text_area(os_run *r)
{
    area a;
    a.window = rd(r, V_BOTSCR) == 4;
    a.base = a.window ? rdw(r, V_TXTMSC) : rdw(r, Z_SAVMSC);
    a.row_at = a.window ? V_TXTROW : Z_ROWCRS;
    a.col_at = a.window ? V_TXTCOL : Z_COLCRS;
    a.rows = a.window ? 4 : 24;
    return a;
}

static uint16_t cell(const area *a, os_run *r)
{
    return (uint16_t)(a->base + 40u * rd(r, a->row_at) + rd(r, a->col_at));
}

static void cursor_hide(os_run *r)
{
    uint16_t at = rdw(r, Z_OLDADR);
    if (at && rd(r, V_DSPFLG) != 0xFE)
        wr(r, at, rd(r, Z_OLDCHR));
    wrw(r, Z_OLDADR, 0);
}

static void cursor_show(os_run *r)
{
    if (rd(r, V_BOTSCR) == 0)
        return;
    area a = text_area(r);
    if (rd(r, a.row_at) >= a.rows || rd(r, a.col_at) >= 40)
        return;
    uint16_t at = cell(&a, r);
    uint8_t v = rd(r, at);
    wr(r, Z_OLDCHR, v);
    wrw(r, Z_OLDADR, at);
    if (!rd(r, V_CRSINH))
        wr(r, at, v ^ 0x80u);
}

static void clear_rows(os_run *r, const area *a, unsigned from, unsigned to)
{
    for (unsigned i = 40u * from; i < 40u * to; i++)
        wr(r, (uint16_t)(a->base + i), 0);
    charge(r, (int64_t)(to - from) * 40 * 8);
}

static void scroll(os_run *r, const area *a)
{
/// coverage: a8/os handler.E.scroll
    for (unsigned i = 0; i < 40u * (a->rows - 1u); i++)
        wr(r, (uint16_t)(a->base + i), rd(r, (uint16_t)(a->base + i + 40u)));
    clear_rows(r, a, a->rows - 1u, a->rows);
    charge(r, (int64_t)a->rows * 40 * 12);
}

static void newline(os_run *r, const area *a)
{
    unsigned row = rd(r, a->row_at) + 1u;
    if (row >= a->rows) {
        scroll(r, a);
        row = a->rows - 1u;
    }
    wr(r, a->row_at, (uint8_t)row);
    wr(r, a->col_at, rd(r, Z_LMARGN));
}

static void tab(os_run *r, const area *a)
{
    unsigned col = rd(r, a->col_at) + 1u;
    while (col < rd(r, Z_RMARGN) && !(rd(r, (uint16_t)(V_TABMAP + col / 8u)) & (0x80u >> (col & 7u))))
        col++;
    if (col >= rd(r, Z_RMARGN))
        newline(r, a);
    else
        wr(r, a->col_at, (uint8_t)col);
}

/** @brief Writes ch on the editor. */
static uint8_t editor_put(os_run *r, uint8_t ch)
{
/// coverage: a8/os handler.E.put
    area a = text_area(r);
    cursor_hide(r);
    charge(r, 80);
    unsigned row = rd(r, a.row_at), col = rd(r, a.col_at);
    bool esc = rd(r, V_DSPFLG) || rd(r, 0x02A2);
    wr(r, 0x02A2, 0);
    if (ch == 0x1B && !esc) {
        wr(r, 0x02A2, 0x80);
        cursor_show(r);
        return ST_OK;
    }
    if (!esc) {
        switch (ch) {
        case 0x9B:
            newline(r, &a);
            cursor_show(r);
            return ST_OK;
        case 0x7D:
            clear_rows(r, &a, 0, a.rows);
            wr(r, a.row_at, 0);
            wr(r, a.col_at, rd(r, Z_LMARGN));
            cursor_show(r);
            return ST_OK;
        case 0x1C:
            wr(r, a.row_at, (uint8_t)(row ? row - 1u : a.rows - 1u));
            cursor_show(r);
            return ST_OK;
        case 0x1D:
            wr(r, a.row_at, (uint8_t)(row + 1u < a.rows ? row + 1u : 0u));
            cursor_show(r);
            return ST_OK;
        case 0x1E:
            wr(r, a.col_at, (uint8_t)(col > rd(r, Z_LMARGN) ? col - 1u : rd(r, Z_RMARGN)));
            cursor_show(r);
            return ST_OK;
        case 0x1F:
            wr(r, a.col_at, (uint8_t)(col < rd(r, Z_RMARGN) ? col + 1u : rd(r, Z_LMARGN)));
            cursor_show(r);
            return ST_OK;
        case 0x7E:
            if (col > rd(r, Z_LMARGN)) {
                wr(r, a.col_at, (uint8_t)(col - 1u));
                wr(r, (uint16_t)(cell(&a, r)), 0);
            }
            cursor_show(r);
            return ST_OK;
        case 0x7F:
            tab(r, &a);
            cursor_show(r);
            return ST_OK;
        case 0x9C:
            for (unsigned i = 40u * row; i < 40u * (a.rows - 1u); i++)
                wr(r, (uint16_t)(a.base + i), rd(r, (uint16_t)(a.base + i + 40u)));
            clear_rows(r, &a, a.rows - 1u, a.rows);
            wr(r, a.col_at, rd(r, Z_LMARGN));
            cursor_show(r);
            return ST_OK;
        case 0x9D:
            for (unsigned i = 40u * a.rows; i-- > 40u * (row + 1u);)
                wr(r, (uint16_t)(a.base + i), rd(r, (uint16_t)(a.base + i - 40u)));
            clear_rows(r, &a, row, row + 1u);
            cursor_show(r);
            return ST_OK;
        case 0x9E:
        case 0x9F: {
            uint16_t at = (uint16_t)(V_TABMAP + col / 8u);
            uint8_t bit = (uint8_t)(0x80u >> (col & 7u));
            wr(r, at, ch == 0x9F ? (rd(r, at) | bit) : (rd(r, at) & (uint8_t)~bit));
            cursor_show(r);
            return ST_OK;
        }
        case 0xFE:
            for (unsigned i = col; i < 39u; i++)
                wr(r, (uint16_t)(a.base + 40u * row + i), rd(r, (uint16_t)(a.base + 40u * row + i + 1u)));
            wr(r, (uint16_t)(a.base + 40u * row + 39u), 0);
            cursor_show(r);
            return ST_OK;
        case 0xFF:
            for (unsigned i = 39u; i > col; i--)
                wr(r, (uint16_t)(a.base + 40u * row + i), rd(r, (uint16_t)(a.base + 40u * row + i - 1u)));
            wr(r, (uint16_t)(a.base + 40u * row + col), 0);
            cursor_show(r);
            return ST_OK;
        case 0xFD:
            charge(r, 2000);
            cursor_show(r);
            return ST_OK;
        default:
            break;
        }
    }
    if (row >= a.rows || col >= 40) {
        cursor_show(r);
        return ST_CURSOR;
    }
    wr(r, cell(&a, r), ata_to_int(ch));
    if (col + 1u > rd(r, Z_RMARGN))
        newline(r, &a);
    else
        wr(r, a.col_at, (uint8_t)(col + 1u));
    cursor_show(r);
    return ST_OK;
}

/** @brief Reads a line from the keyboard with echo and returns its bytes from the screen into os->line. */
static int editor_read_line(os_run *r, uint8_t *status)
{
/// coverage: a8/os handler.E.get
    rl_a8_os *os = r->os;
    area a = text_area(r);
    uint8_t start_row = rd(r, a.row_at);
    uint8_t start_col = rd(r, a.col_at);
    for (;;) {
        uint8_t ch = 0, st = ST_OK;
        int k = os_key(r, &ch, &st);
        if (k != RL_OK)
            return k;
        if (st != ST_OK) {
            *status = st;
            return RL_OK;
        }
        if (ch == 0x9B)
            break;
        uint8_t before = rd(r, a.row_at);
        (void)editor_put(r, ch);
        if (rd(r, a.row_at) < before && start_row)
            start_row--;
    }
    a = text_area(r);
    unsigned row = rd(r, a.row_at);
    unsigned n = 0;
    cursor_hide(r);
    for (unsigned y = start_row; y <= row && y < a.rows; y++) {
        unsigned x0 = y == start_row ? start_col : rd(r, Z_LMARGN);
        for (unsigned x = x0; x <= rd(r, Z_RMARGN) && x < 40 && n < sizeof os->line - 1u; x++)
            os->line[n++] = int_to_ata(rd(r, (uint16_t)(a.base + 40u * y + x)));
    }
    while (n && os->line[n - 1] == ' ')
        n--;
    os->line[n++] = 0x9B;
    os->line_len = (uint8_t)n;
    os->line_pos = 0;
    newline(r, &a);
    cursor_show(r);
    *status = ST_OK;
    return RL_OK;
}

static int editor_get(os_run *r, uint8_t *out, uint8_t *status)
{
    rl_a8_os *os = r->os;
    if (rd(r, Z_ICAX1Z) & 1u) {
        *out = 0x9B;
        *status = ST_OK;
        return RL_OK;
    }
    if (os->line_pos >= os->line_len) {
        int k = editor_read_line(r, status);
        if (k != RL_OK || *status != ST_OK)
            return k;
    }
    *out = os->line[os->line_pos++];
    *status = ST_OK;
    return RL_OK;
}

static uint16_t align_down(uint16_t a, uint16_t n) { return (uint16_t)(a & (uint16_t)~(n - 1u)); }

/** @brief Builds the screen of mode (AUX1 bits as the S: open takes them) under RAMTOP. */
static uint8_t screen_open(os_run *r, unsigned mode, uint8_t aux1)
{
/// coverage: a8/os handler.S.open
    if (mode > 15 || (mode > 11 && !r->os->xl))
        return ST_NOTIMPL;
    const gmode *g = &modes[mode];
    bool split = mode && (aux1 & 0x10u) && g->split_rows != g->rows;
    unsigned rows = split ? g->split_rows : g->rows;
    unsigned size = rows * g->row_bytes;
    uint16_t top = (uint16_t)(rd(r, Z_RAMTOP) << 8);
    uint16_t txt = split ? (uint16_t)(top - 160u) : top;
    uint16_t scr = (uint16_t)(txt - size);
    if (size > 4096u)
        scr = (uint16_t)(scr - (scr & 0x0Fu) - 16u);
    unsigned dl_len = 3u + 3u + (rows - 1u) + (split ? 6u : 0u) + 3u + (size > 4096u ? 2u : 0u);
    uint16_t dl = (uint16_t)(scr - dl_len);
    if (align_down(dl, 0x400) != align_down((uint16_t)(dl + dl_len - 1u), 0x400))
        dl = (uint16_t)(align_down((uint16_t)(dl + dl_len - 1u), 0x400) - dl_len);
    if ((uint32_t)dl < rdw(r, Z_APPMHI))
        return ST_SCRMEM;
    cursor_hide(r);
    io_wr(r, H_NMIEN, 0x40);
    wr(r, V_SDMCTL, 0);
    io_wr(r, H_DMACTL, 0);
    if (!(aux1 & 0x20u)) {
        for (uint16_t a = scr; a != top; a++)
            wr(r, a, 0);
        charge(r, (int64_t)(top - scr) * 8);
    }
    uint16_t p = dl;
    wr(r, p++, 0x70);
    wr(r, p++, 0x70);
    wr(r, p++, 0x70);
    wr(r, p++, (uint8_t)(0x40u | g->antic));
    wrw(r, p, scr);
    p = (uint16_t)(p + 2u);
    for (unsigned y = 1; y < rows; y++) {
        uint16_t line = (uint16_t)(scr + y * g->row_bytes);
        if (size > 4096u && (line & 0x0FFFu) < g->row_bytes && (line & 0x0FFFu) == 0) {
            wr(r, p++, (uint8_t)(0x40u | g->antic));
            wrw(r, p, line);
            p = (uint16_t)(p + 2u);
        } else {
            wr(r, p++, g->antic);
        }
    }
    if (split) {
        wr(r, p++, 0x42);
        wrw(r, p, txt);
        p = (uint16_t)(p + 2u);
        for (unsigned y = 1; y < 4; y++)
            wr(r, p++, 0x02);
    }
    wr(r, p++, 0x41);
    wrw(r, p, dl);
    charge(r, 3000);
    wrw(r, V_SDLSTL, dl);
    wrw(r, Z_SAVMSC, scr);
    wrw(r, V_MEMTOP, (uint16_t)(dl - 1u));
    wrw(r, V_TXTMSC, txt);
    wr(r, Z_DINDEX, (uint8_t)mode);
    wr(r, V_BOTSCR, split ? 4 : mode ? 0 : 24);
    wr(r, Z_ROWCRS, 0);
    wrw(r, Z_COLCRS, mode ? 0 : rd(r, Z_LMARGN));
    wr(r, V_TXTROW, 0);
    wr(r, V_TXTCOL, rd(r, Z_LMARGN));
    wr(r, V_GPRIOR, (uint8_t)((rd(r, V_GPRIOR) & 0x3Fu) | g->prior));
    if (!rd(r, V_TABMAP) && !rd(r, V_TABMAP + 1))
        for (unsigned i = 0; i < 15; i++)
            wr(r, (uint16_t)(V_TABMAP + i), 1);
    wr(r, V_CHBAS, 0xE0);
    wr(r, V_CHACT, 2);
    if (!rd(r, V_COLOR0 + 1) && !rd(r, V_COLOR0 + 2)) {
        static const uint8_t colors[5] = {0x28, 0xCA, 0x94, 0x46, 0x00};
        for (unsigned i = 0; i < 5; i++)
            wr(r, (uint16_t)(V_COLOR0 + i), colors[i]);
    }
    wrw(r, Z_OLDADR, 0);
    wr(r, V_SDMCTL, 0x22);
    cursor_show(r);
    return ST_OK;
}

/** @brief The byte and mask of pixel (x, y) in the graphics screen, or false off the screen. */
static bool pixel_at(os_run *r, unsigned x, unsigned y, uint16_t *addr, unsigned *shift, uint8_t *mask)
{
    unsigned mode = rd(r, Z_DINDEX) & 15u;
    const gmode *g = &modes[mode];
    unsigned rows = rd(r, V_BOTSCR) == 4 ? g->split_rows : g->rows;
    if (x >= g->cols || y >= rows)
        return false;
    uint16_t base = (uint16_t)(rdw(r, Z_SAVMSC) + y * g->row_bytes);
    if (!g->bpp) {
        *addr = (uint16_t)(base + x);
        *shift = 0;
        *mask = 0xFF;
        return true;
    }
    unsigned per = 8u / g->bpp;
    *addr = (uint16_t)(base + x / per);
    *shift = (per - 1u - x % per) * g->bpp;
    *mask = (uint8_t)(((1u << g->bpp) - 1u) << *shift);
    return true;
}

static void plot(os_run *r, unsigned x, unsigned y, uint8_t v)
{
    uint16_t a;
    unsigned sh;
    uint8_t mask;
    if (!pixel_at(r, x, y, &a, &sh, &mask))
        return;
    unsigned mode = rd(r, Z_DINDEX) & 15u;
    if (!modes[mode].bpp)
        wr(r, a, ata_to_int(v));
    else
        wr(r, a, (uint8_t)((rd(r, a) & (uint8_t)~mask) | ((v << sh) & mask)));
    charge(r, 60);
}

static uint8_t peek_pixel(os_run *r, unsigned x, unsigned y)
{
    uint16_t a;
    unsigned sh;
    uint8_t mask;
    if (!pixel_at(r, x, y, &a, &sh, &mask))
        return 0;
    unsigned mode = rd(r, Z_DINDEX) & 15u;
    if (!modes[mode].bpp)
        return int_to_ata(rd(r, a));
    return (uint8_t)((rd(r, a) & mask) >> sh);
}

static uint8_t screen_put(os_run *r, uint8_t ch)
{
/// coverage: a8/os handler.S.put
    unsigned mode = rd(r, Z_DINDEX) & 15u;
    if (mode == 0)
        return editor_put(r, ch);
    if (ch == 0x9B && !modes[mode].bpp) {
        wr(r, Z_ROWCRS, (uint8_t)(rd(r, Z_ROWCRS) + 1u));
        wrw(r, Z_COLCRS, 0);
        return ST_OK;
    }
    unsigned x = rdw(r, Z_COLCRS), y = rd(r, Z_ROWCRS);
    uint16_t a;
    unsigned sh;
    uint8_t mask;
    if (!pixel_at(r, x, y, &a, &sh, &mask))
        return ST_CURSOR;
    plot(r, x, y, ch);
    wr(r, Z_OLDROW, (uint8_t)y);
    wrw(r, Z_OLDCOL, (uint16_t)x);
    x++;
    if (x >= modes[mode].cols) {
        x = 0;
        y++;
    }
    wrw(r, Z_COLCRS, (uint16_t)x);
    wr(r, Z_ROWCRS, (uint8_t)y);
    return ST_OK;
}

static uint8_t screen_get(os_run *r, uint8_t *out)
{
/// coverage: a8/os handler.S.get
    unsigned mode = rd(r, Z_DINDEX) & 15u;
    unsigned x = rdw(r, Z_COLCRS), y = rd(r, Z_ROWCRS);
    uint16_t a;
    unsigned sh;
    uint8_t mask;
    if (!pixel_at(r, x, y, &a, &sh, &mask))
        return ST_CURSOR;
    *out = peek_pixel(r, x, y);
    x++;
    if (x >= modes[mode].cols) {
        x = 0;
        y++;
    }
    wrw(r, Z_COLCRS, (uint16_t)x);
    wr(r, Z_ROWCRS, (uint8_t)y);
    return ST_OK;
}

/** @brief DRAWTO (fill false) and FILL from OLDROW/OLDCOL to ROWCRS/COLCRS in ATACHR, FILL painting right in FILDAT. */
static uint8_t draw(os_run *r, bool fill)
{
/// coverage: a8/os handler.S.special
    int x0 = rdw(r, Z_OLDCOL), y0 = rd(r, Z_OLDROW);
    int x1 = rdw(r, Z_COLCRS), y1 = rd(r, Z_ROWCRS);
    uint16_t a;
    unsigned sh;
    uint8_t mask;
    if (!pixel_at(r, (unsigned)x1, (unsigned)y1, &a, &sh, &mask))
        return ST_CURSOR;
    uint8_t color = rd(r, V_ATACHR);
    uint8_t fd = rd(r, V_FILDAT);
    unsigned mode = rd(r, Z_DINDEX) & 15u;
    unsigned cols = modes[mode].cols;
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y1 - y0 : y0 - y1, sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;
    for (;;) {
        plot(r, (unsigned)x0, (unsigned)y0, color);
        if (fill) {
            for (unsigned x = (unsigned)x0 + 1u; x < cols && peek_pixel(r, x, (unsigned)y0) == 0; x++)
                plot(r, x, (unsigned)y0, fd);
        }
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y0 += sy;
        }
    }
    wr(r, Z_OLDROW, (uint8_t)y1);
    wrw(r, Z_OLDCOL, (uint16_t)x1);
    return ST_OK;
}

/** @brief The cassette's read buffer: the bytes of the record left. */
static uint8_t cassette_get(os_run *r, uint8_t *out, int *pend)
{
/// coverage: a8/os handler.C.get
    rl_a8_os_file *f = &r->os->file[rd(r, Z_ICIDNO) >> 4 & 7u];
    for (;;) {
        if (f->eof)
            return ST_EOF;
        if (f->pos < f->len) {
            *out = f->buf[f->pos++];
            return ST_OK;
        }
        wr(r, V_DDEVIC, 0x60);
        wr(r, V_DUNIT, 1);
        wr(r, V_DCOMND, 0x52);
        wr(r, V_DSTATS, 0x40);
        wrw(r, V_DBUFLO, V_CASBUF);
        wrw(r, V_DBYTLO, 131);
        uint8_t st = os_sio(r, pend);
        if (*pend != RL_OK || st & 0x80u)
            return st;
        uint8_t ctl = rd(r, V_CASBUF + 2);
        if (ctl == 0xFE) {
            f->eof = true;
            continue;
        }
        unsigned n = ctl == 0xFA ? rd(r, V_CASBUF + 130) : 128u;
        for (unsigned i = 0; i < n && i < 128; i++)
            f->buf[i] = rd(r, (uint16_t)(V_CASBUF + 3 + i));
        f->pos = 0;
        f->len = (uint16_t)(n < 128 ? n : 128);
    }
}

/**
 * @brief Runs function fn (0 open, 1 close, 2 get, 3 put, 4 status, 5
 * special, 6 init) of resident handler dev with ZIOCB set up; byte in and
 * out. The status (Y).
 */
static int resident(os_run *r, unsigned dev, unsigned fn, uint8_t *byte, uint8_t *status)
{
    int pend = RL_OK;
    uint8_t aux1 = rd(r, Z_ICAX1Z);
    uint8_t x = rd(r, Z_ICIDNO);
    rl_a8_os_file *f = &r->os->file[x >> 4 & 7u];
    *status = ST_OK;
    charge(r, 40);
    switch (dev) {
    case RL_A8_DEV_E:
        if (fn == 0) {
/// coverage: a8/os handler.E.open
            *status = screen_open(r, 0, aux1);
            r->os->line_len = r->os->line_pos = 0;
        } else if (fn == 2) {
            return editor_get(r, byte, status);
        } else if (fn == 3) {
            *status = editor_put(r, *byte);
        } else if (fn == 5) {
            *status = ST_BADCMD;
        }
        return RL_OK;
    case RL_A8_DEV_S:
        if (fn == 0)
            *status = screen_open(r, rd(r, Z_ICAX2Z) & 15u, aux1);
        else if (fn == 2)
            *status = screen_get(r, byte);
        else if (fn == 3)
            *status = screen_put(r, *byte);
        else if (fn == 5)
            *status = rd(r, Z_ICCOMZ) == CIO_DRAWTO ? draw(r, false)
                      : rd(r, Z_ICCOMZ) == CIO_FILL ? draw(r, true)
                                                    : ST_BADCMD;
        return RL_OK;
    case RL_A8_DEV_K:
        if (fn == 2)
            return os_key(r, byte, status);
        if (fn == 3 || fn == 5)
            *status = ST_BADCMD;
        return RL_OK;
    case RL_A8_DEV_P:
/// coverage: a8/os handler.P
        if (fn == 3 || fn == 4)
            *status = ST_TIMEOUT;
        else if (fn == 2 || fn == 5)
            *status = ST_BADCMD;
        return RL_OK;
    case RL_A8_DEV_C:
        if (fn == 0) {
/// coverage: a8/os handler.C.open
            memset(f, 0, sizeof *f);
            f->mode = aux1;
            if (aux1 & 0x08u)
                *status = ST_NOTIMPL;
        } else if (fn == 2) {
            *status = cassette_get(r, byte, &pend);
        } else if (fn == 3) {
            *status = ST_NOTIMPL;
        } else if (fn == 5) {
            *status = ST_BADCMD;
        }
        return pend;
    case RL_A8_DEV_D:
        if (fn == 6)
            return RL_OK;
        *status = os_dos(r, fn, x, byte, &pend);
        return pend;
    default:
        *status = ST_NODEV;
        return RL_OK;
    }
}

/** @brief The handler table of the IOCB's device (HATABS entry ICHID). */
static uint16_t table_of(os_run *r, uint8_t hid) { return rdw(r, (uint16_t)(V_HATABS + hid + 1u)); }

/** @brief The resident handler a table address is, or -1 for a handler the program installed. */
static int resident_of(os_run *r, uint16_t table)
{
    uint32_t off;
    if (rl_a8_code_source(r->os->h->m, table, &off) != RL_A8_SRC_OS)
        return -1;
    static const uint16_t tables[RL_A8_DEV_COUNT] = {RL_A8_EDITRV, RL_A8_SCRENV, RL_A8_KEYBDV,
                                                     RL_A8_PRINTV, RL_A8_CASETV, RL_A8_DISKV};
    for (int d = 0; d < RL_A8_DEV_COUNT; d++)
        if (tables[d] == table)
            return d;
    return -1;
}

/** @brief Calls function fn of the handler at table, the resident one in C or the program's through its table. */
static int call_handler(os_run *r, uint16_t table, unsigned fn, uint8_t *byte, uint8_t *status)
{
    int dev = resident_of(r, table);
    if (dev >= 0)
        return resident(r, (unsigned)dev, fn, byte, status);
    rl_ctx *c = r->c;
    c->a = *byte;
    c->x = rd(r, Z_ICIDNO);
    int k = os_jsr(r, (uint16_t)(rdw(r, (uint16_t)(table + 2u * fn)) + 1u));
    if (k != RL_OK)
        return k;
    *byte = c->a;
    *status = c->y;
    return RL_OK;
}

static int find_device(os_run *r, uint16_t name, uint8_t *hid, uint8_t *unit)
{
    uint8_t dev = rd(r, name);
    uint8_t d1 = rd(r, (uint16_t)(name + 1u));
    *unit = (d1 >= '1' && d1 <= '9' && rd(r, (uint16_t)(name + 2u)) == ':') ? (uint8_t)(d1 - '0') : 1u;
    for (int i = 11; i >= 0; i--) {
        if (rd(r, (uint16_t)(V_HATABS + 3 * i)) == dev) {
            *hid = (uint8_t)(3 * i);
            return 0;
        }
    }
    return -1;
}

static void copy_iocb(os_run *r, uint16_t from, uint16_t to)
{
    for (unsigned i = 0; i < 12; i++)
        wr(r, (uint16_t)(to + i), rd(r, (uint16_t)(from + i)));
    charge(r, 12 * 10);
}

void os_cio_init(os_run *r)
{
    for (unsigned i = 0; i < 8; i++) {
        uint16_t b = (uint16_t)(V_IOCB + 16u * i);
        wr(r, b, 0xFF);
        wrw(r, (uint16_t)(b + 6u), (uint16_t)(RL_A8_HLE_NOTOPEN - 1u));
    }
    memset(r->os->file, 0, sizeof r->os->file);
    charge(r, 200);
}

/** @brief The command in ZIOCB on IOCB x: the status; A is in *byte. */
static int command(os_run *r, uint8_t x, uint8_t *byte, uint8_t *status)
{
    uint8_t cmd = rd(r, Z_ICCOMZ);
    uint8_t hid = rd(r, Z_ICHIDZ);
    if (cmd < CIO_OPEN) {
        *status = ST_BADCMD;
        return RL_OK;
    }
    if (cmd == CIO_OPEN) {
/// coverage: a8/os cio:3
        if (hid != 0xFF) {
            *status = ST_INUSE;
            return RL_OK;
        }
        uint8_t unit;
        if (find_device(r, rdw(r, Z_ICBALZ), &hid, &unit) != 0) {
            *status = ST_NODEV;
            return RL_OK;
        }
        wr(r, Z_ICHIDZ, hid);
        wr(r, Z_ICDNOZ, unit);
        uint16_t t = table_of(r, hid);
        int k = call_handler(r, t, 0, byte, status);
        if (k != RL_OK)
            return k;
        if (*status & 0x80u) {
            wr(r, Z_ICHIDZ, 0xFF);
        } else {
            wrw(r, (uint16_t)(Z_ICPTLZ), rdw(r, (uint16_t)(t + 6u)));
        }
        return RL_OK;
    }
    bool soft = false;
    if (hid == 0xFF) {
        if (cmd == CIO_CLOSE) {
            *status = ST_OK;
            return RL_OK;
        }
        if (cmd < CIO_STATUS) {
            *status = ST_NOTOPEN;
            return RL_OK;
        }
        uint8_t unit;
        if (find_device(r, rdw(r, Z_ICBALZ), &hid, &unit) != 0) {
            *status = ST_NODEV;
            return RL_OK;
        }
        wr(r, Z_ICHIDZ, hid);
        wr(r, Z_ICDNOZ, unit);
        soft = true;
    }
    uint16_t t = table_of(r, hid);
    uint8_t aux1 = rd(r, Z_ICAX1Z);
    uint16_t buf = rdw(r, Z_ICBALZ);
    uint16_t len = rdw(r, Z_ICBLLZ);
    int k = RL_OK;
    switch (cmd) {
    case 4:
    case 5:
    case 6:
    case 7: {
/// coverage: a8/os cio:5 cio:7
        if (!(aux1 & 0x04u)) {
            *status = ST_WRONLY;
            break;
        }
        bool record = cmd < 7;
        uint16_t n = 0;
        *status = ST_OK;
        for (;;) {
            if (!len && !record) {
                k = call_handler(r, t, 2, byte, status);
                break;
            }
            uint8_t b = 0;
            k = call_handler(r, t, 2, &b, status);
            if (k != RL_OK || (*status & 0x80u))
                break;
            *byte = b;
            if (n < len) {
                wr(r, (uint16_t)(buf + n), b);
                n++;
            } else if (record) {
                *status = ST_TRUNC;
            }
            if (record && b == 0x9B)
                break;
            if (!record && n == len)
                break;
        }
        if (record && *status == ST_TRUNC && n == len && len)
            wr(r, (uint16_t)(buf + len - 1u), 0x9B);
        wrw(r, Z_ICBLLZ, n);
        break;
    }
    case 8:
    case 9:
    case 10:
    case 11: {
/// coverage: a8/os cio:9 cio:11
        if (!(aux1 & 0x08u)) {
            *status = ST_RDONLY;
            break;
        }
        bool record = cmd < 11;
        *status = ST_OK;
        if (!len) {
            k = call_handler(r, t, 3, byte, status);
            break;
        }
        uint16_t n = 0;
        for (; n < len; n++) {
            uint8_t b = rd(r, (uint16_t)(buf + n));
            *byte = b;
            k = call_handler(r, t, 3, byte, status);
            if (k != RL_OK || (*status & 0x80u))
                break;
            if (record && b == 0x9B) {
                n++;
                break;
            }
        }
        if (k == RL_OK && record && n == len && !(*status & 0x80u) && rd(r, (uint16_t)(buf + len - 1u)) != 0x9B) {
            *byte = 0x9B;
            k = call_handler(r, t, 3, byte, status);
        }
        wrw(r, Z_ICBLLZ, n);
        break;
    }
    case CIO_CLOSE:
/// coverage: a8/os cio:12
        k = call_handler(r, t, 1, byte, status);
        wr(r, Z_ICHIDZ, 0xFF);
        wrw(r, Z_ICPTLZ, (uint16_t)(RL_A8_HLE_NOTOPEN - 1u));
        break;
    case CIO_STATUS:
/// coverage: a8/os cio:13
        k = call_handler(r, t, 4, byte, status);
        break;
    default:
/// coverage: a8/os cio:14
        k = call_handler(r, t, 5, byte, status);
        break;
    }
    if (soft) {
        wr(r, Z_ICHIDZ, 0xFF);
        (void)x;
    }
    return k;
}

int os_ciov(os_run *r)
{
/// coverage: a8/os vector:0xE456
    rl_ctx *c = r->c;
    r->os->st.cio++;
    uint8_t x = c->x;
    uint8_t byte = c->a;
    wr(r, Z_CIOCHR, byte);
    charge(r, 60);
    if ((x & 0x0Fu) || x >= 0x80u) {
        set_y(r, ST_BADIOCB);
        return RL_OK;
    }
    uint16_t iocb = (uint16_t)(V_IOCB + x);
    copy_iocb(r, iocb, Z_ICHIDZ);
    wr(r, Z_ICIDNO, x);
    uint8_t status = ST_OK;
    int k = command(r, x, &byte, &status);
    if (k != RL_OK)
        return k;
    uint16_t bal = rdw(r, (uint16_t)(iocb + 4u));
    wr(r, Z_ICSTAZ, status);
    copy_iocb(r, Z_ICHIDZ, iocb);
    wrw(r, (uint16_t)(iocb + 4u), bal);
    wr(r, Z_CIOCHR, byte);
    c->a = byte;
    c->x = x;
    set_y(r, status);
    wr(r, Z_STATUS, status);
    return RL_OK;
}

int os_handler(os_run *r, unsigned dev, unsigned fn)
{
/// coverage: a8/os table:0xE400 table:0xE410 table:0xE420 table:0xE430 table:0xE440
    rl_ctx *c = r->c;
    uint8_t byte = c->a;
    uint8_t status = ST_OK;
    if (fn == 6)
        return RL_OK;
    if (fn < 2 || fn > 3)
        wr(r, Z_ICIDNO, c->x);
    int k = resident(r, dev, fn, &byte, &status);
    if (k != RL_OK)
        return k;
    c->a = byte;
    set_y(r, status);
    return RL_OK;
}

int os_open_editor(os_run *r)
{
    os_cio_init(r);
    wr(r, V_IOCB + 2, CIO_OPEN);
    wrw(r, V_IOCB + 4, RL_A8_HLE_EDNAME);
    wr(r, V_IOCB + 10, 0x0C);
    wr(r, V_IOCB + 11, 0);
    rl_ctx *c = r->c;
    uint8_t a = c->a, x = c->x, y = c->y;
    c->x = 0;
    int k = os_ciov(r);
    c->a = a;
    c->x = x;
    c->y = y;
    return k;
}

int os_print(os_run *r, const char *s)
{
    for (; *s; s++)
        (void)editor_put(r, (uint8_t)*s);
    return RL_OK;
}
