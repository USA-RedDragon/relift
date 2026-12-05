#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/attr.h>
#include <unistd.h>

/* getattrlistbulk with the attribute list /bin/ls's fts asks for (common 0x8200000b: RETURNED_ATTRS | FILEID | OBJTYPE |
 * DEVID | NAME; file 0x1: LINKCOUNT; options 0x8: PACK_INVAL_ATTRS), called until it returns 0: every reply byte. */
int main(int argc, char **argv)
{
    int fd = open(argc > 1 ? argv[1] : ".", O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        return 1;
    struct attrlist al;
    memset(&al, 0, sizeof al);
    al.bitmapcount = ATTR_BIT_MAP_COUNT;
    al.commonattr = 0x8200000b;
    al.fileattr = 0x1;
    uint8_t buf[4096];
    for (int k = 0; k < 4; k++) {
        memset(buf, 0xa5, sizeof buf);
        int n = getattrlistbulk(fd, &al, buf, sizeof buf, 0x8);
        printf("call %d -> %d\n", k, n);
        if (n <= 0)
            break;
        uint8_t *p = buf;
        for (int i = 0; i < n; i++) {
            uint32_t len;
            memcpy(&len, p, 4);
            printf("entry %d len %u:", i, len);
            for (uint32_t j = 0; j < len; j++)
                printf(" %02x", p[j]);
            printf("\n");
            p += len;
        }
    }
    return 0;
}
