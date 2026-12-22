#include "value.c"

int main(void)
{
    debug_buffer buffer = {.len = SIZE_MAX};
    append_bytes(&buffer, "x", 1);
    return 0;
}
