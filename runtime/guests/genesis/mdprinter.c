/** @file mdprinter.c
 * @brief ESC/P raster subset documented at https://plutiedev.com/printer.
 */
#include "mdprinter.h"

#include "core.h"
#include <relift/filesave.h>

#include <stdlib.h>

/** @brief Virtual paper safety limits, not physical adapter limits. */
enum {
    PAPER_WIDTH = 2048,
    PAPER_HEIGHT = 4096,
    PAPER_STRIDE = PAPER_WIDTH / 8,
    PAPER_BYTES = PAPER_HEIGHT * PAPER_STRIDE,
    DOT_HEIGHT = 8,
    DEFAULT_PITCH = 10,
};

enum command_state { COMMAND, ESCAPE, PITCH, INK, SIZE_LO, SIZE_HI, COLUMNS };

static unsigned smaller(unsigned a, unsigned b) { return a < b ? a : b; }

static void dot(rl_mdprinter *printer, unsigned x, unsigned y)
{
    const unsigned byte = y * PAPER_STRIDE + x / 8;
    const uint8_t bit = (uint8_t)(0x80u >> (x % 8));
    if (!printer->ink) {
        printer->paper[byte] |= bit;
        return;
    }
    static const uint8_t ink_select[] = {2, 1, 4};
    for (unsigned i = 0; i < sizeof ink_select; i++)
        if (printer->ink & ink_select[i])
            printer->color[i * PAPER_BYTES + byte] |= bit;
}

static void finish_band(rl_mdprinter *printer)
{
    const unsigned count = smaller(printer->column, PAPER_WIDTH - printer->x);
    const unsigned height = smaller(DOT_HEIGHT, PAPER_HEIGHT - printer->y);
    if (printer->ink && printer->paper && count && height && !printer->color && !printer->out_of_memory) {
        printer->color = calloc(3u * PAPER_BYTES, 1);
        printer->out_of_memory = !printer->color;
    }
    if (printer->paper && count && height && !printer->out_of_memory) {
        const uint8_t *band = printer->paper + PAPER_BYTES;
        for (unsigned col = 0; col < count; ++col)
            for (unsigned row = 0; row < height; ++row)
                if (band[col] & (0x80u >> row))
                    dot(printer, printer->x + col, printer->y + row);
        if (printer->x + count > printer->width)
            printer->width = printer->x + count;
        if (printer->y + height > printer->height)
            printer->height = printer->y + height;
    }
    printer->x += count;
    printer->state = COMMAND;
}

void rl_mdprinter_feed(rl_mdprinter *printer, uint8_t byte)
{
    switch (printer->state) {
    case COMMAND:
        if (byte == 0x1b)
            printer->state = ESCAPE;
        else if (byte == '\r')
            printer->x = 0;
        else if (byte == '\n') {
            printer->x = 0;
            const unsigned pitch = printer->pitch_set ? printer->pitch : DEFAULT_PITCH;
            printer->y = smaller(printer->y + pitch, PAPER_HEIGHT);
        }
        break;
    case ESCAPE:
        if (byte == 'A')
            printer->state = PITCH;
        else if (byte == 'L')
            printer->state = SIZE_LO;
        else if (byte == 'r')
            printer->state = INK;
        else
            printer->state = COMMAND;
        break;
    case INK:
        if (byte <= 6)
            printer->ink = byte;
        printer->state = COMMAND;
        break;
    case PITCH:
        printer->pitch = byte;
        printer->pitch_set = true;
        printer->state = COMMAND;
        break;
    case SIZE_LO:
        printer->size_lo = byte;
        printer->state = SIZE_HI;
        break;
    case SIZE_HI:
        printer->remaining = (unsigned)byte * 256 + printer->size_lo;
        printer->column = 0;
        printer->state = printer->remaining ? COLUMNS : COMMAND;
        if (printer->remaining && printer->x < PAPER_WIDTH && printer->y < PAPER_HEIGHT &&
            !printer->paper && !printer->out_of_memory) {
            printer->paper = calloc(PAPER_BYTES + PAPER_WIDTH, 1);
            printer->out_of_memory = !printer->paper;
        }
        break;
    case COLUMNS:
        if (printer->paper && printer->column < PAPER_WIDTH - printer->x && printer->y < PAPER_HEIGHT)
            printer->paper[PAPER_BYTES + printer->column] = byte;
        ++printer->column;
        if (!--printer->remaining)
            finish_band(printer);
        break;
    }
}

bool rl_mdprinter_flush(rl_mdprinter *printer, const char *save_dir)
{
    if (printer->out_of_memory)
        return false;
    if (!printer->height) {
        rl_mdprinter_reset(printer);
        return true;
    }
    char path[RL_FILE_SAVE_PATH_CAP];
    const bool color = printer->color != NULL;
    const char *name = color ? "printer.ppm" : "printer.pbm";
    if (!save_dir || !*save_dir || !rl_file_save_path_in(path, sizeof path, save_dir, name))
        return false;
    rl_file_save save;
    FILE *file = rl_file_save_begin_mkdirs(&save, path);
    if (!file)
        return false;
    /** Netpbm has no density field. Double rows so the 120×60 dpi dots keep their aspect ratio. */
    bool ok = fprintf(file, color ? "P6\n%u %u\n255\n" : "P4\n%u %u\n", printer->width, printer->height * 2) >= 0;
    const size_t len = color ? (size_t)printer->width * 3 : (printer->width + 7) / 8;
    uint8_t rgb[PAPER_WIDTH * 3];
    for (unsigned y = 0; ok && y < printer->height; ++y) {
        const uint8_t *row = printer->paper + y * PAPER_STRIDE;
        if (color) {
            for (unsigned x = 0; x < printer->width; x++) {
                unsigned offset = y * PAPER_STRIDE + x / 8;
                unsigned bit = 0x80u >> (x % 8);
                for (unsigned c = 0; c < 3; c++)
                    rgb[x * 3 + c] = ((row[x / 8] | printer->color[c * PAPER_BYTES + offset]) & bit) ? 0 : 255;
            }
            row = rgb;
        }
        ok = fwrite(row, 1, len, file) == len && fwrite(row, 1, len, file) == len;
    }
    if (!rl_file_save_complete(rl_file_save_end(&save, ok)))
        return false;
    rl_mdprinter_reset(printer);
    return true;
}

void rl_mdprinter_reset(rl_mdprinter *printer)
{
    free(printer->paper);
    free(printer->color);
    *printer = (rl_mdprinter){0};
}
