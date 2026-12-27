/** @file mdprinter.c
 * @brief Monochrome ESC/P subset documented at https://plutiedev.com/printer.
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

enum command_state { COMMAND, ESCAPE, PITCH, SIZE_LO, SIZE_HI, COLUMNS };

static unsigned smaller(unsigned a, unsigned b) { return a < b ? a : b; }

static void finish_band(rl_mdprinter *printer)
{
    const unsigned count = smaller(printer->column, PAPER_WIDTH - printer->x);
    const unsigned height = smaller(DOT_HEIGHT, PAPER_HEIGHT - printer->y);
    if (printer->paper && count && height) {
        const uint8_t *band = printer->paper + PAPER_BYTES;
        for (unsigned col = 0; col < count; ++col) {
            const unsigned x = printer->x + col;
            for (unsigned row = 0; row < height; ++row) {
                if (band[col] & (0x80u >> row)) {
                    uint8_t *line = printer->paper + (printer->y + row) * PAPER_STRIDE;
                    line[x / 8] |= (uint8_t)(0x80u >> (x % 8));
                }
            }
        }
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
        else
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
    if (!save_dir || !*save_dir || !rl_file_save_path_in(path, sizeof path, save_dir, "printer.pbm"))
        return false;
    rl_file_save save;
    FILE *file = rl_file_save_begin_mkdirs(&save, path);
    if (!file)
        return false;
    /** PBM has no density field. Double rows so the 120×60 dpi dots keep their aspect ratio. */
    bool ok = fprintf(file, "P4\n%u %u\n", printer->width, printer->height * 2) >= 0;
    const size_t len = (printer->width + 7) / 8;
    for (unsigned y = 0; ok && y < printer->height; ++y) {
        const uint8_t *row = printer->paper + y * PAPER_STRIDE;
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
    *printer = (rl_mdprinter){0};
}
