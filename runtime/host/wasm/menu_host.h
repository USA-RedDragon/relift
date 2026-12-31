/** @file menu_host.h
 * @brief The shared pause sheet and settings screen (core/menu.h) in a WebAssembly program: the page sends input
 * as 'E' messages (core/menu_wire.h), the program answers with the menu's pixels as 'M' messages, and settings
 * persist as files under /data (the page keeps that folder in browser storage).
 */
#ifndef RELIFT_HOST_WASM_MENU_HOST_H
#define RELIFT_HOST_WASM_MENU_HOST_H

#include <stdbool.h>
#include <relift/ports.h>

/** @brief Starts the menu for the game `id` shown as `name`; reads its saved settings. Call once, after rl_channel_open. */
void rl_wasm_menu_start(const char *id, const char *name, int argc, char **argv);
/** @brief Once per frame: steps a held direction and sends the changed pixels. True while the menu shows (the game stays paused). */
bool rl_wasm_menu_frame(void);
/** @brief Routes relative mouse events to the guest outside the menu. */
void rl_wasm_mouse_mode(bool enabled);

void rl_wasm_input_declare(const rl_port_decl *ports, uint32_t count);
void rl_wasm_menu_save(void (*save)(void));
void rl_wasm_battery_prepare(void);

#endif
