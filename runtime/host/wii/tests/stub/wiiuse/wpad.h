#ifndef TEST_WPAD_H
#define TEST_WPAD_H
#define WPAD_BUTTON_RIGHT (1u << 0)
#define WPAD_BUTTON_LEFT (1u << 1)
#define WPAD_BUTTON_UP (1u << 2)
#define WPAD_BUTTON_DOWN (1u << 3)
#define WPAD_BUTTON_2 (1u << 4)
#define WPAD_BUTTON_1 (1u << 5)
#define WPAD_BUTTON_PLUS (1u << 6)
#define WPAD_BUTTON_MINUS (1u << 7)
#define WPAD_BUTTON_A (1u << 8)
#define WPAD_BUTTON_B (1u << 9)
#define WPAD_BUTTON_HOME (1u << 10)
void WPAD_ScanPads(void);
unsigned WPAD_ButtonsHeld(unsigned i);
#endif
