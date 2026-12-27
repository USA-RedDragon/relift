#include "bus.h"
#include "core.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int md_cart_save_attach(md_bus *b, const char *path)
{
    b->save_path = NULL;
    b->save_dirty = false;
    if ((b->cart.eeprom && !b->eeprom.data) || (b->cart.spi_eeprom && !b->spi.data))
        return -1;
    if (!path || !*path || !b->cart.sram || !b->cart.sram_size)
        return 0;

    FILE *file = rl_file_save_open(path);
    if (!file) {
        if (errno != ENOENT)
            return -1;
    } else {
        size_t size = b->cart.sram_size;
        uint8_t *bytes = malloc(size);
        bool valid = bytes && fread(bytes, 1, size, file) == size && fgetc(file) == EOF && !ferror(file);
        if (fclose(file) != 0)
            valid = false;
        if (valid)
            memcpy(b->cart.sram, bytes, size);
        free(bytes);
        if (!valid)
            return -1;
    }

    b->save_path = path;
    return 0;
}

int md_cart_save_flush(md_bus *b)
{
    if (!b->save_path || !b->save_dirty)
        return 0;
    if (!rl_file_save_complete(rl_file_save_write(b->save_path, b->cart.sram, b->cart.sram_size)))
        return -1;
    b->save_dirty = false;
    return 0;
}
