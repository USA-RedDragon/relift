#include "bit_reader.h"
#include "utility.h"

void InitBitReaderCxt(BitReaderCxt* br, const void* buffer, int bytes)
{
    br->Buffer = buffer;
    br->Position = 0;
    br->Limit = bytes * 8;
}

At9Status PeekInt(BitReaderCxt* br, int bits, int* out)
{
    if (bits < 1 || bits > 24 || bits > br->Limit - br->Position)
        return ERR_UNPACK_EXHAUSTED;
    unsigned value = 0;
    int pos = br->Position;
    while (bits) {
        int left = 8 - pos % 8;
        int take = bits < left ? bits : left;
        value = (value << take) | ((br->Buffer[pos / 8] >> (left - take)) & ((1u << take) - 1));
        bits -= take;
        pos += take;
    }
    *out = (int)value;
    return ERR_SUCCESS;
}

At9Status SkipBits(BitReaderCxt* br, int bits)
{
    if (bits < 0 || bits > br->Limit - br->Position)
        return ERR_UNPACK_EXHAUSTED;
    br->Position += bits;
    return ERR_SUCCESS;
}

At9Status ReadInt(BitReaderCxt* br, int bits, int* out)
{
    ERROR_CHECK(PeekInt(br, bits, out));
    br->Position += bits;
    return ERR_SUCCESS;
}

At9Status ReadSignedInt(BitReaderCxt* br, int bits, int* out)
{
    ERROR_CHECK(ReadInt(br, bits, out));
    *out = SignExtend32(*out, bits);
    return ERR_SUCCESS;
}

At9Status ReadOffsetBinary(BitReaderCxt* br, int bits, int* out)
{
    ERROR_CHECK(ReadInt(br, bits, out));
    *out -= 1 << (bits - 1);
    return ERR_SUCCESS;
}
