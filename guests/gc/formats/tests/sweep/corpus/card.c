/* Destructive test: use only a dedicated disposable card image. */
#include <gccore.h>
#include <ogc/card.h>
#include <stdio.h>
#include <string.h>

static u8 work[CARD_WORKAREA_SIZE] ATTRIBUTE_ALIGN(32);
static u8 block[8192] ATTRIBUTE_ALIGN(32);

int main(void)
{
    SYS_STDIO_Report(true);
    VIDEO_Init();
    CARD_Init("GN4E", "01");
    /* EXI debounces a freshly inserted card for 300 ms. */
    for (int i = 0; i < 60 && !EXI_Probe(0); ++i) VIDEO_WaitVSync();
    card_file file;
    int rc = CARD_Mount(0, work, NULL);
    printf("card mount %d\n", rc);
#ifdef FORMAT_DISPOSABLE_CARD
    if (rc == CARD_ERROR_BROKEN) rc = CARD_Format(0);
#endif
    if (!rc) rc = CARD_Create(0, "N4-test", sizeof block, &file);
    if (rc == CARD_ERROR_EXIST) rc = CARD_Open(0, "N4-test", &file);
    for (unsigned i = 0; i < sizeof block; ++i) block[i] = (u8)(i * 17 + 9);
    if (!rc) rc = CARD_Write(&file, block, sizeof block, 0);
    if (!rc) rc = CARD_Close(&file);
    if (!rc) rc = CARD_Unmount(0);
    if (!rc) rc = CARD_Mount(0, work, NULL);
    if (!rc) rc = CARD_Open(0, "N4-test", &file);
    memset(block, 0, sizeof block);
    if (!rc) rc = CARD_Read(&file, block, sizeof block, 0);
    unsigned same = 0;
    while (same < sizeof block && block[same] == (u8)(same * 17 + 9)) ++same;
    printf("card %s rc=%d matched=%u\n", !rc && same == sizeof block ? "PASS" : "FAIL", rc, same);
    fflush(stdout);
    for (;;) VIDEO_WaitVSync();
}
