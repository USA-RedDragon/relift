/** @file mdprinter.c
 * @brief ESC/P raster subset documented at https://plutiedev.com/printer.
 */
#include "mdprinter.h"

#include "core.h"
#include <relift/filesave.h>

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#endif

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
        printer->page.paper[byte] |= bit;
        return;
    }
    static const uint8_t ink_select[] = {2, 1, 4};
    for (unsigned i = 0; i < sizeof ink_select; i++)
        if (printer->ink & ink_select[i])
            printer->page.color[i * PAPER_BYTES + byte] |= bit;
}

static void finish_band(rl_mdprinter *printer)
{
    const unsigned count = smaller(printer->column, PAPER_WIDTH - printer->x);
    const unsigned height = smaller(DOT_HEIGHT, PAPER_HEIGHT - printer->y);
    if (printer->ink && printer->page.paper && count && height && !printer->page.color && !printer->allocation_failed) {
        printer->page.color = calloc(3u * PAPER_BYTES, 1);
        printer->allocation_failed = !printer->page.color;
    }
    if (printer->page.paper && count && height && !printer->allocation_failed) {
        const uint8_t *band = printer->page.paper + PAPER_BYTES;
        for (unsigned col = 0; col < count; ++col)
            for (unsigned row = 0; row < height; ++row)
                if (band[col] & (0x80u >> row))
                    dot(printer, printer->x + col, printer->y + row);
        if (printer->x + count > printer->page.width)
            printer->page.width = printer->x + count;
        if (printer->y + height > printer->page.height)
            printer->page.height = printer->y + height;
    }
    printer->x += count;
    printer->state = COMMAND;
}

static void discard_page(rl_mdprinter_page *page)
{
    free(page->paper);
    free(page->color);
    *page = (rl_mdprinter_page){0};
}

static bool write_page(const rl_mdprinter_page *page, const char *save_dir, unsigned number);

static int make_job_dir(const char *dir)
{
#if defined(_WIN32)
    wchar_t *wide = rl_file_save_wide_path(dir);
    if (!wide)
        return -1;
    int result = _wmkdir(wide);
    int error = errno;
    free(wide);
    errno = error;
    return result;
#else
    return mkdir(dir, 0700);
#endif
}

static bool open_print_job(rl_mdprinter *printer)
{
    if (printer->job_dir)
        return true;
    const char *root = printer->output_dir;
    if (!root || !*root)
        return false;
    uint64_t id = rl_clock_ns();
    char path[RL_FILE_SAVE_PATH_CAP];
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        char name[32];
        (void)snprintf(name, sizeof name, "print-%016" PRIx64, id + attempt);
        if (!rl_file_save_path_in(path, sizeof path, root, name) || !rl_file_save_make_parents(path))
            return false;
        size_t length = strlen(path) + 1;
        char *owned = malloc(length);
        if (!owned)
            return false;
        if (make_job_dir(path) == 0) {
            memcpy(owned, path, length);
            printer->job_dir = owned;
            return true;
        }
        int error = errno;
        free(owned);
        if (error != EEXIST)
            return false;
    }
    return false;
}

static void eject_page(rl_mdprinter *printer)
{
    if (printer->page.height || printer->allocation_failed) {
        unsigned page = ++printer->pages;
        if (!printer->failed_page && (printer->allocation_failed || !open_print_job(printer) ||
                                     !write_page(&printer->page, printer->job_dir, page)))
            printer->failed_page = page;
    }
    discard_page(&printer->page);
    printer->allocation_failed = false;
    printer->x = printer->y = 0;
}

void rl_mdprinter_feed(rl_mdprinter *printer, uint8_t byte)
{
    switch (printer->state) {
    case COMMAND:
        if (byte == 0x1b)
            printer->state = ESCAPE;
        else if (byte == '\f')
            eject_page(printer);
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
            !printer->page.paper && !printer->allocation_failed) {
            printer->page.paper = calloc(PAPER_BYTES + PAPER_WIDTH, 1);
            printer->allocation_failed = !printer->page.paper;
        }
        break;
    case COLUMNS:
        if (printer->page.paper && printer->column < PAPER_WIDTH - printer->x && printer->y < PAPER_HEIGHT)
            printer->page.paper[PAPER_BYTES + printer->column] = byte;
        ++printer->column;
        if (!--printer->remaining)
            finish_band(printer);
        break;
    }
}

static bool write_page(const rl_mdprinter_page *page, const char *save_dir, unsigned number)
{
    char path[RL_FILE_SAVE_PATH_CAP];
    const bool color = page->color != NULL;
    const char *ext = color ? "ppm" : "pbm";
    char name[32];
    if (number == 1)
        (void)snprintf(name, sizeof name, "printer.%s", ext);
    else
        (void)snprintf(name, sizeof name, "printer-%u.%s", number, ext);
    if (!save_dir || !*save_dir || !rl_file_save_path_in(path, sizeof path, save_dir, name))
        return false;
    rl_file_save save;
    FILE *file = rl_file_save_begin_mkdirs(&save, path);
    if (!file)
        return false;
    /** Netpbm has no density field. Double rows so the 120×60 dpi dots keep their aspect ratio. */
    bool ok = fprintf(file, color ? "P6\n%u %u\n255\n" : "P4\n%u %u\n", page->width, page->height * 2) >= 0;
    const size_t len = color ? (size_t)page->width * 3 : (page->width + 7) / 8;
    uint8_t rgb[PAPER_WIDTH * 3];
    for (unsigned y = 0; ok && y < page->height; ++y) {
        const uint8_t *row = page->paper + y * PAPER_STRIDE;
        if (color) {
            for (unsigned x = 0; x < page->width; x++) {
                unsigned offset = y * PAPER_STRIDE + x / 8;
                unsigned bit = 0x80u >> (x % 8);
                for (unsigned c = 0; c < 3; c++)
                    rgb[x * 3 + c] = ((row[x / 8] | page->color[c * PAPER_BYTES + offset]) & bit) ? 0 : 255;
            }
            row = rgb;
        }
        ok = fwrite(row, 1, len, file) == len && fwrite(row, 1, len, file) == len;
    }
    return rl_file_save_complete(rl_file_save_end(&save, ok));
}

bool rl_mdprinter_flush(rl_mdprinter *printer, const char *save_dir)
{
    if (printer->pages && (printer->page.height || printer->allocation_failed))
        eject_page(printer);
    if (printer->failed_page) {
        if (!printer->failure_reported) {
            fprintf(stderr, "relift-genesis: printer pages %u-%u were not saved\n",
                    printer->failed_page, printer->pages);
            printer->failure_reported = true;
        }
        return false;
    }
    if (printer->allocation_failed || (printer->page.height && !write_page(&printer->page, save_dir, 1))) {
        if (!printer->failure_reported) {
            fprintf(stderr, "relift-genesis: printer page 1 was not saved\n");
            printer->failure_reported = true;
        }
        return false;
    }
    rl_mdprinter_reset(printer);
    return true;
}

void rl_mdprinter_reset(rl_mdprinter *printer)
{
    discard_page(&printer->page);
    free(printer->job_dir);
    *printer = (rl_mdprinter){0};
}
