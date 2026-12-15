#ifndef RELIFT_WASM_WORKER_H
#define RELIFT_WASM_WORKER_H

#include "loop.h"

typedef struct rlw_worker rlw_worker;
rlw_val rlw_message_channel(rlw_loop *loop);
typedef int rlw_worker_init(rlw_worker *w, const char *url, const char *name, void *user);
rlw_val rlw_worker_new(rlw_realm *r, const char *url, const char *name, rlw_worker_init *init, void *user);
rlw_realm *rlw_worker_realm(rlw_worker *w);
rlw_loop *rlw_worker_loop(rlw_worker *w);
rlw_val rlw_worker_global(rlw_worker *w);
int rlw_worker_send(rlw_worker *w, rlw_val message);
int rlw_worker_pump(rlw_realm *r, rlw_val worker, uint64_t ms);

#endif
