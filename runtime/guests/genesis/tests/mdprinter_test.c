/** @file mdprinter_test.c
 * @brief Authored ESC/P streams and exact printer-paper pixels.
 */
#include "runner.h"
#include "mdprinter.h"

#include <relift/filesave.h>
#include "core.h"

#include <string.h>

static void put(rl_mdprinter *printer, const uint8_t *bytes, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        rl_mdprinter_feed(printer, bytes[i]);
}

TEST(md_printer_color_planes_overprint_and_black_masks_all_channels)
{
    T_SCOPED_DIR(dir);
    if (!t_scoped_dir_make(&dir, "relift-mdprinter-XXXXXX")) {
        CHECK(false);
        return;
    }
    rl_mdprinter printer = {0};
    const uint8_t stream[] = {
        0x1B, 'r', 4, 0x1B, 'L', 4, 0, 0x80, 0x80, 0, 0, '\r',
        0x1B, 'r', 2, 0x1B, 'L', 4, 0, 0x80, 0, 0x80, 0, '\r',
        0x1B, 'r', 1, 0x1B, 'L', 4, 0, 0, 0x80, 0, 0, '\r',
        0x1B, 'r', 0, 0x1B, 'L', 4, 0, 0, 0, 0x80, 0,
    };
    put(&printer, stream, sizeof stream);
    CHECK(rl_mdprinter_flush(&printer, dir.path));
    char path[1024];
    CHECK(rl_file_save_path_in(path, sizeof path, dir.path, "printer.ppm"));
    FILE *file = rl_file_save_open(path);
    CHECK(file != NULL);
    if (!file) {
        rl_mdprinter_reset(&printer);
        return;
    }
    const char header[] = "P6\n4 16\n255\n";
    char bytes[sizeof header] = {0};
    CHECK_EQ(fread(bytes, 1, sizeof header - 1, file), sizeof header - 1);
    CHECK(strcmp(bytes, header) == 0);
    const uint8_t first[] = {0, 255, 0, 255, 0, 0, 0, 0, 0, 255, 255, 255};
    for (unsigned y = 0; y < 16; y++)
        for (unsigned i = 0; i < sizeof first; i++)
            CHECK_EQ(fgetc(file), y < 2 ? first[i] : 255);
    CHECK_EQ(fgetc(file), EOF);
    CHECK_EQ(fclose(file), 0);
    rl_mdprinter_reset(&printer);
}

static void expect_image(const char *dir, const char *header, const uint8_t *rows, size_t row_bytes, size_t height)
{
    char path[1024];
    CHECK(rl_file_save_path_in(path, sizeof path, dir, "printer.pbm"));
    FILE *file = rl_file_save_open(path);
    CHECK(file != NULL);
    if (!file)
        return;
    char actual[64] = {0};
    CHECK_EQ(fread(actual, 1, strlen(header), file), strlen(header));
    CHECK(strcmp(actual, header) == 0);
    for (size_t y = 0; y < height; ++y)
        for (unsigned repeat = 0; repeat < 2; ++repeat)
            for (size_t x = 0; x < row_bytes; ++x)
                CHECK_EQ(fgetc(file), rows[y * row_bytes + x]);
    CHECK_EQ(fgetc(file), EOF);
    CHECK_EQ(fclose(file), 0);
}

TEST(md_printer_raster_commands_write_exact_paper_pixels)
{
    T_SCOPED_DIR(dir);
    if (!t_scoped_dir_make(&dir, "relift-mdprinter-XXXXXX")) {
        CHECK(false);
        return;
    }
    rl_mdprinter printer = {0};
    const uint8_t stream[] = {
        0, 0x1b, 'A', 8,
        0x1b, 'L', 2, 0, 0x81, 0x00,
        0x1b, 'L', 1, 0, 0x40,
        '\r', 0x1b, 'L', 1, 0, 0x20,
        '\n', 0x1b, 'L', 2, 0, 0x0a, 0x1b,
    };
    const uint8_t rows[] = {
        0x80, 0x20, 0x80, 0, 0, 0, 0, 0x80,
        0, 0, 0, 0x40, 0xc0, 0, 0xc0, 0x40,
    };
    put(&printer, stream, sizeof stream);
    CHECK(rl_mdprinter_flush(&printer, dir.path));
    expect_image(dir.path, "P4\n3 32\n", rows, 1, sizeof rows);
    rl_mdprinter_reset(&printer);
}

TEST(md_printer_clips_a_full_length_band_without_reinterpreting_payload)
{
    T_SCOPED_DIR(dir);
    if (!t_scoped_dir_make(&dir, "relift-mdprinter-XXXXXX")) {
        CHECK(false);
        return;
    }
    rl_mdprinter printer = {0};
    const uint8_t setup[] = {0x1b, 'A', 8, 0x1b, 'L', 0, 0, 0x1b, 'L', 255, 255};
    put(&printer, setup, sizeof setup);
    for (unsigned i = 0; i < 65535; ++i)
        rl_mdprinter_feed(&printer, i < 2048 ? 0 : '\n');
    const uint8_t next[] = {'\n', 0x1b, 'L', 1, 0, 0x80};
    put(&printer, next, sizeof next);
    for (unsigned i = 0; i < 600; ++i)
        rl_mdprinter_feed(&printer, '\n');
    put(&printer, next, sizeof next);

    uint8_t rows[16 * 256] = {0};
    rows[8 * 256] = 0x80;
    CHECK(rl_mdprinter_flush(&printer, dir.path));
    expect_image(dir.path, "P4\n2048 32\n", rows, 256, 16);
    rl_mdprinter_reset(&printer);
}

TEST(md_printer_retries_failed_output_and_discards_truncated_bands)
{
    T_SCOPED_DIR(dir);
    if (!t_scoped_dir_make(&dir, "relift-mdprinter-XXXXXX")) {
        CHECK(false);
        return;
    }
    rl_mdprinter printer = {0};
    const uint8_t stream[] = {0x1b, 'L', 1, 0, 0x80, 0x1b, 'L', 2, 0, 0xff};
    put(&printer, stream, sizeof stream);
    char blocker[1024], game[1024];
    CHECK(rl_file_save_path_in(blocker, sizeof blocker, dir.path, "blocked"));
    CHECK(rl_file_save_complete(rl_file_save_write(blocker, "x", 1)));
    CHECK(!rl_mdprinter_flush(&printer, blocker));
    CHECK(rl_file_save_path_in(game, sizeof game, dir.path, "game"));
    CHECK(rl_mdprinter_flush(&printer, game));
    const uint8_t rows[8] = {0x80};
    expect_image(game, "P4\n1 16\n", rows, 1, sizeof rows);

    put(&printer, stream, 5);
    rl_mdprinter_reset(&printer);
    CHECK(rl_mdprinter_flush(&printer, game));
    expect_image(game, "P4\n1 16\n", rows, 1, sizeof rows);
}
