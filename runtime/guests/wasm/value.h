/**
 * @file value.h
 * @brief The host value model of the wasm-bindgen interface (.work/design/022-wasm-guest.md): the values a browser
 * would hold for a wasm-bindgen module (undefined, null, booleans, numbers, strings, objects, arrays, functions,
 * promises and host objects such as a GPU device), each behind a handle, which is what an externref slot of the
 * lifted module holds. One realm per guest thread, as each web worker has its own heap; nothing here is shared.
 *
 * Handles are reference counted: a function that returns a handle gives the caller one reference, rlw_retain adds
 * one, rlw_release drops one. Arguments are borrowed. Objects, arrays and promises hold references to what they
 * contain. Cycles are not collected.
 */
#ifndef RELIFT_WASM_VALUE_H
#define RELIFT_WASM_VALUE_H

#include <stddef.h>
#include <stdint.h>

typedef uint32_t rlw_val;
#define RLW_VIEW 1u
typedef struct rlw_view {
    uint8_t *data;
    size_t bytes;
    unsigned width;
    char kind;
} rlw_view;
typedef struct rlw_realm rlw_realm;

/** @brief The constant handles: never freed, retain and release are no-ops on them. */
#define RLW_UNDEFINED 0u
#define RLW_NULL 1u
#define RLW_TRUE 2u
#define RLW_FALSE 3u

enum rlw_kind {
    RLW_K_UNDEFINED,
    RLW_K_NULL,
    RLW_K_BOOL,
    RLW_K_NUMBER,
    RLW_K_STRING,
    RLW_K_OBJECT,
    RLW_K_ARRAY,
    RLW_K_FUNCTION,
    RLW_K_PROMISE,
    RLW_K_HOST,
};

enum rlw_promise_state { RLW_PENDING, RLW_FULFILLED, RLW_REJECTED };

/** @brief A host function: called with the realm, its data, this and the borrowed arguments; returns a new reference. */
typedef rlw_val rlw_fn(rlw_realm *r, void *data, rlw_val self, const rlw_val *args, unsigned n);

rlw_realm *rlw_realm_new(void);
void rlw_realm_free(rlw_realm *r);
/** @brief How many handles are live, the constants excluded (for leak checks). */
unsigned rlw_live(const rlw_realm *r);

enum rlw_kind rlw_kind(const rlw_realm *r, rlw_val v);
rlw_val rlw_retain(rlw_realm *r, rlw_val v);
void rlw_release(rlw_realm *r, rlw_val v);

rlw_val rlw_bool(int b);
int rlw_truthy(const rlw_realm *r, rlw_val v);
rlw_val rlw_number(rlw_realm *r, double d);
/** @brief The number v holds; NaN for anything that is not a number. */
double rlw_num(const rlw_realm *r, rlw_val v);
/** @brief A string of len UTF-8 bytes (copied). */
rlw_val rlw_string(rlw_realm *r, const char *s, size_t len);
/** @brief The UTF-8 bytes of string v (owned by the realm) and their length; NULL for anything else. */
const char *rlw_str(const rlw_realm *r, rlw_val v, size_t *len);

rlw_val rlw_debug_string(rlw_realm *r, rlw_val value);
/** @brief Revalidate the backing on each access: mapped ranges detach on unmap. */
typedef void *rlw_storage_fn(rlw_realm *r, rlw_val buffer, size_t *size);
void rlw_storage(rlw_realm *r, rlw_val buffer, rlw_storage_fn *access);
uint8_t *rlw_bytes(rlw_realm *r, rlw_val value, size_t *size);
rlw_val rlw_u8_view(rlw_realm *r, rlw_val buffer, size_t offset, size_t count);
rlw_val rlw_clamped_array(rlw_realm *r, rlw_val source);
rlw_val rlw_u8_copy(rlw_realm *r, const uint8_t *data, size_t count);
rlw_val rlw_object(rlw_realm *r);
rlw_val rlw_instance(rlw_realm *r, const char *name);
int rlw_instanceof(const rlw_realm *r, rlw_val obj, const char *name);
/** @brief Sets property key of object o, taking the reference to v. */
void rlw_set(rlw_realm *r, rlw_val o, const char *key, rlw_val v);
/** @brief Property key of o (a new reference), or RLW_UNDEFINED. */
rlw_val rlw_get(rlw_realm *r, rlw_val o, const char *key);

int rlw_same_value(const rlw_realm *r, rlw_val a, rlw_val b);
int rlw_clone(rlw_realm *to, const rlw_realm *from, rlw_val value, rlw_val *copy);
/** @brief Pre-map transferred objects while cloning the rest of a graph. */
int rlw_clone_mapped(rlw_realm *to, const rlw_realm *from, rlw_val value, rlw_val *copy,
                     rlw_val sources, rlw_val destinations);
/** @brief Run the inbox of a live object once per event loop turn. */
void rlw_watch(rlw_realm *r, rlw_val obj, void (*poll)(rlw_realm *, rlw_val));
void rlw_poll(rlw_realm *r);
rlw_val rlw_random(rlw_realm *r);
int rlw_has(rlw_realm *r, rlw_val obj, const char *key);
rlw_val rlw_array(rlw_realm *r);
/** @brief Appends v to array a, taking the reference. */
void rlw_push(rlw_realm *r, rlw_val a, rlw_val v);
uint32_t rlw_length(const rlw_realm *r, rlw_val a);
rlw_val rlw_index(rlw_realm *r, rlw_val a, uint32_t i);

rlw_val rlw_function(rlw_realm *r, rlw_fn *fn, void *data);
/** @brief As rlw_function, with drop run on data when the function is freed. */
rlw_val rlw_function_owning(rlw_realm *r, rlw_fn *fn, void *data, void (*drop)(rlw_realm *r, void *data));
/** @brief Calls function f; RLW_UNDEFINED when f is not a function. */
rlw_val rlw_call(rlw_realm *r, rlw_val f, rlw_val self, const rlw_val *args, unsigned n);

/** @brief An opaque host object of class cls (a GPU device, a canvas): ptr is the realm's until free runs on it. */
rlw_val rlw_host(rlw_realm *r, uint32_t cls, void *ptr, void (*free_fn)(void *));
/** @brief Only explicitly cloneable backing stores can cross a worker boundary. */
rlw_val rlw_cloneable_host(rlw_realm *r, uint32_t cls, void *ptr, void (*drop)(void *), void *(*clone)(void *));
void *rlw_host_ptr(const rlw_realm *r, rlw_val v, uint32_t cls);

/** @brief A pending promise and its resolve and reject functions (new references each). */
rlw_val rlw_promise(rlw_realm *r, rlw_val *resolve, rlw_val *reject);
/** @brief promise.then(on_ok, on_err): either may be RLW_UNDEFINED (pass through); returns the new promise. */
rlw_val rlw_then(rlw_realm *r, rlw_val p, rlw_val on_ok, rlw_val on_err);
enum rlw_promise_state rlw_promise_state(const rlw_realm *r, rlw_val p);
/** @brief The value or reason of a settled promise (a new reference). */
rlw_val rlw_promise_value(rlw_realm *r, rlw_val p);
/** @brief Runs queued promise reactions until none is left. */
void *rlw_function_data(const rlw_realm *r, rlw_val f, rlw_fn *fn);
rlw_val rlw_resolved(rlw_realm *r, rlw_val value);
rlw_val rlw_queue_microtask(rlw_realm *r, rlw_val fn);
void rlw_run_microtasks(rlw_realm *r);

#endif