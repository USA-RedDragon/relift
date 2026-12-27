/** @file mdprinter.h
 * @brief Byte-level raster decoder for the Mega Drive printer adapter.
 */
#ifndef RELIFT_MDPRINTER_H
#define RELIFT_MDPRINTER_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Zero-initialize before use. Owns its raster storage; do not copy live state. */
typedef struct rl_mdprinter {
    uint8_t *paper;
    unsigned x, y, width, height;
    unsigned remaining, column;
    uint8_t state, size_lo, pitch;
    bool pitch_set, out_of_memory;
} rl_mdprinter;

/** @brief Feed one assembled byte. Implements the monochrome Mega Anser subset. */
void rl_mdprinter_feed(rl_mdprinter *printer, uint8_t byte);

/** @brief Publish the current page as printer.pbm in the supplied per-game directory.
 * The image replaces the previous print there. An empty page writes nothing; incomplete
 * graphics commands are discarded. Success clears the page; an I/O failure leaves it for retry.
 */
bool rl_mdprinter_flush(rl_mdprinter *printer, const char *save_dir);

/** @brief Discard the current page, release storage, and restore power-on state. */
void rl_mdprinter_reset(rl_mdprinter *printer);

#endif
