#pragma once
#include "error_codes.h"

typedef struct {
    const unsigned char *Buffer;
    int Position;
    int Limit;
} BitReaderCxt;

void InitBitReaderCxt(BitReaderCxt* br, const void* buffer, int bytes);
At9Status PeekInt(BitReaderCxt* br, int bits, int* out);
At9Status ReadInt(BitReaderCxt* br, int bits, int* out);
At9Status ReadSignedInt(BitReaderCxt* br, int bits, int* out);
At9Status ReadOffsetBinary(BitReaderCxt* br, int bits, int* out);
At9Status SkipBits(BitReaderCxt* br, int bits);
