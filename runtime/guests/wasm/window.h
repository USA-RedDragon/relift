#ifndef RELIFT_WASM_WINDOW_H
#define RELIFT_WASM_WINDOW_H

#include "value.h"
#include <SDL3/SDL.h>

typedef struct rlw_window rlw_window;
rlw_window *rlw_window_new(rlw_realm *r, SDL_Window *window, const char *id, const char *href);
void rlw_window_flush(rlw_window *w);
void rlw_window_free(rlw_window *w);
rlw_val rlw_window_global(rlw_window *w);
rlw_val rlw_window_canvas(rlw_window *w);
void rlw_window_event(rlw_window *w, const SDL_Event *event);

#endif
