/**
 * @file cart.c
 * @brief The cartridge memory model: LUIGI V1.0's tables, Mattel page flips
 * and Intellicart bankswitching, written from the LUIGI specification and
 * the Intellicart manual.
 */
#include "cart.h"

#include <string.h>

int intv_cart_init(intv_cart *c, const intv_cart_image *img, uint16_t *mem)
{
    if (!c || !img || !mem || !img->mmap || !img->perm || !img->flip || (img->hunk_count && !img->hunks))
        return -1;
    for (size_t i = 0; i < img->hunk_count; i++) {
        const intv_cart_hunk *h = &img->hunks[i];
        if (h->at > INTV_CART_WORDS || h->count > INTV_CART_WORDS - h->at || (h->count && !h->words))
            return -1;
    }
    memset(c, 0, sizeof *c);
    c->img = img;
    c->mem = mem;
    memset(mem, 0, (size_t)INTV_CART_WORDS * sizeof *mem);
    for (size_t i = 0; i < img->hunk_count; i++) {
        const intv_cart_hunk *h = &img->hunks[i];
        if (h->count)
            memcpy(mem + h->at, h->words, (size_t)h->count * sizeof *mem);
    }
    intv_cart_reset(c);
    return 0;
}

void intv_cart_reset(intv_cart *c)
{
    memcpy(c->mmap, c->img->mmap, sizeof c->mmap);
    memcpy(c->perm, c->img->perm, sizeof c->perm);
}

uint32_t intv_cart_addr(const intv_cart *c, uint16_t addr)
{
    return ((uint32_t)c->mmap[addr >> 8] << 8 | (uint32_t)(addr & 0xFFu)) & (INTV_CART_WORDS - 1u);
}

bool intv_cart_read(const intv_cart *c, uint16_t addr, uint16_t *out)
{
    if (!(c->perm[addr >> 8] & INTV_CART_READ))
        return false;
    *out = c->mem[intv_cart_addr(c, addr)];
    return true;
}

bool intv_cart_store(intv_cart *c, uint16_t addr, uint16_t value)
{
    uint8_t p = c->perm[addr >> 8];
    if (!(p & INTV_CART_WRITE))
        return false;
    uint16_t *w = &c->mem[intv_cart_addr(c, addr)];
    *w = (p & INTV_CART_NARROW) ? (uint16_t)((*w & 0xFF00u) | (value & 0x00FFu)) : value;
    return true;
}

int intv_cart_flip(intv_cart *c, uint16_t addr, uint16_t value, unsigned *count)
{
    if ((addr & 0x0FFFu) != 0x0FFFu || (addr & 0xF000u) != (value & 0xF000u) || (value & 0x0FF0u) != 0x0A50u)
        return -1;
    unsigned chap = addr >> 12, page = value & 0xFu;
    if (chap == 0u)
        return -1;
    uint16_t flip = c->img->flip[chap << 4 | page];
    if (!(flip & INTV_CART_PFE))
        return -1;
    unsigned first = chap == 4u ? 8u : 0u;
    for (unsigned i = first; i < 16u; i++) {
        c->mmap[chap << 4 | i] = (uint16_t)((flip & 0xFFF0u) + i);
        c->perm[chap << 4 | i] = (uint8_t)(flip & 7u);
    }
    if (count)
        *count = 16u - first;
    return (int)(chap << 4 | first);
}

int intv_cart_bank(intv_cart *c, unsigned reg, uint16_t data)
{
    if (reg > 31u)
        return -1;
    unsigned half = (reg & 0xFu) << 1 | (reg & 0x10u) >> 4;
    unsigned para = half << 3;
    if (!(c->perm[para] & INTV_CART_BANKSW))
        return -1;
    for (unsigned i = 0; i < 8u; i++)
        c->mmap[para + i] = (uint16_t)((data + i) & 0xFFu);
    return (int)para;
}
