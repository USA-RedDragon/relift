/** @file mdprinter.h
 * @brief Byte-level raster decoder for the Mega Drive printer adapter.
 */
#ifndef RELIFT_MDPRINTER_H
#define RELIFT_MDPRINTER_H

#include <stdbool.h>
#include <stdint.h>

typedef struct rl_mdprinter_page {
    uint8_t *paper, *color;
    unsigned width, height;
} rl_mdprinter_page;

/** @brief Zero-initialize before use. Owns its raster storage; do not copy live state. */
typedef struct rl_mdprinter {
    const char *output_dir;
    char *job_dir;
    rl_mdprinter_page page;
    unsigned x, y, pages, failed_page;
    unsigned remaining, column;
    uint8_t state, size_lo, pitch, ink;
    bool pitch_set, allocation_failed, failure_reported;
} rl_mdprinter;

/** @brief Feed one assembled byte. Implements the documented raster commands and ESC r ink selection. */
void rl_mdprinter_feed(rl_mdprinter *printer, uint8_t byte);

/** @brief Finish the current print; form-fed pages are already saved in their own print directory in the supplied per-game directory.
 * The image replaces the previous print of the same kind there. An empty page writes nothing; incomplete
 * graphics commands are discarded. Success clears the page; an I/O failure leaves it for retry.
 */
bool rl_mdprinter_flush(rl_mdprinter *printer, const char *save_dir);

/** @brief Discard all pages, release storage, and restore power-on state. */
void rl_mdprinter_reset(rl_mdprinter *printer);

#endif
