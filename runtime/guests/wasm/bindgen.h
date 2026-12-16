#ifndef RELIFT_WASM_BINDGEN_H
#define RELIFT_WASM_BINDGEN_H

#include <wasm.h>
#include "worker.h"

typedef struct rlw_bindgen {
    rlw_realm *realm;
    rlw_val global;
    rlw_loop *loop;
    const char *allocator;
    const char *active_import;
    rlw_worker_init *worker_init;
    void *worker_data;
    const char *module_url;
    rlw_val object_urls;
    uint64_t next_url;
    rlw_val exception; /* Owned by the host until caught or replaced. */
} rlw_bindgen;



const rlw_view *rlw_as_view(rlw_realm *r, rlw_val v);
rlw_val rlw_wait_async(rl_ctx *c, rlw_val view, uint32_t index, uint32_t expected);
rlw_val rlw_wait_function(rl_ctx *c);
rlw_val rlw_datetime(rlw_realm *r, rlw_val options);
double rlw_now(void);
rlw_val rlw_date(rlw_realm *r, double ms);
rlw_val rlw_u8_new(rl_ctx *c, uint8_t *mem, rlw_val buffer, uint32_t offset, uint64_t length);
rlw_val rlw_copy_bytes(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t length, rlw_val source);
rlw_val rlw_module(rl_ctx *c);
rlw_val rlw_start_workers(rl_ctx *c, uint8_t *mem, rlw_val module, rlw_val memory, uint32_t builder);
rl_ctx *rlw_new_sharing(rlw_realm *r, rlw_val module, rlw_val memory, uint8_t **mem);
rlw_val rlw_memory(rl_ctx *c, uint8_t *mem);
rlw_val rlw_buffer_view(rl_ctx *c, uint8_t *mem, rlw_val buffer, unsigned width, char kind);
rlw_val rlw_extern_array(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t count);
rlw_val rlw_span(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t count, unsigned width, char kind);
rlw_val rlw_wait_url(rlw_bindgen *host);
rlw_val rlw_spawn(rl_ctx *c, uint8_t *mem, rlw_val options);
rlw_val rlw_scalar(rlw_realm *r, uint64_t bits, char type);
unsigned rlw_enum_index(rlw_realm *r, rlw_val v, const char *const *names, unsigned count);
rlw_val rlw_enum(rlw_realm *r, const char *const *names, unsigned count, uint32_t i);
rlw_val rlw_method(rl_ctx *c, rlw_val self, const char *key, const rlw_val *args, unsigned n);
uint64_t rlw_execute_promise(rl_ctx *c, uint8_t *mem, const char *executor);
uint64_t rlw_seed(rl_ctx *c, uint8_t *mem, uint32_t first);
uint64_t rlw_unsupported(rl_ctx *c, uint8_t *mem, const char *name);
rlw_val rlw_closure(rl_ctx *c, uint8_t *mem, const char *call, const char *drop, unsigned argc, int mut, int fallible, const char *allocator);
rlw_val rlw_file_reader(rlw_realm *r);
rlw_val rlw_empty_image(rlw_realm *r);
rlw_val rlw_blob(rl_ctx *c, uint8_t *mem, rlw_val parts, rlw_val options);
rlw_val rlw_object_url(rlw_bindgen *host, rlw_val blob);
rlw_val rlw_object_url_lookup(rlw_bindgen *host, rlw_val url);
rlw_val rlw_revoke_url(rl_ctx *c, uint8_t *mem);
rlw_val rlw_image_data(rl_ctx *c, uint8_t *mem, rlw_val view, uint32_t width);
rlw_val rlw_key_range(rl_ctx *c, uint8_t *mem, rlw_val lower, rlw_val upper);
rlw_val rlw_error(rl_ctx *c, rlw_val message);
rlw_val rlw_video_support(rl_ctx *c, rlw_val config);
rlw_val rlw_video_new(rl_ctx *c, uint8_t *mem, const char *name, const rlw_val *args, unsigned count);
uint64_t rlw_console_bytes(rl_ctx *c, uint8_t *mem, const char *release);
rlw_val rlw_log(rlw_realm *r, rlw_val value);
rlw_val rlw_descriptor(rlw_realm *r, rlw_val obj, rlw_val key);
rlw_val rlw_property(rlw_realm *r, const uint64_t *a, int set);
rlw_val rlw_reflect(rlw_realm *r, rlw_val self, rlw_val key);
uint64_t rlw_return_string(rl_ctx *c, uint8_t *mem, rlw_val v, const char *allocate);
uint64_t rlw_return_number(rl_ctx *c, uint8_t *mem, rlw_val number);
uint64_t rlw_result(rl_ctx *c, uint8_t *mem, rlw_val v, char type);

#endif