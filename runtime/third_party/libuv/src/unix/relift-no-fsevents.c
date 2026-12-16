/* Written for relift, not part of libuv.
 *
 * On macOS libuv's kqueue.c and darwin.c call the FSEvents backend in
 * fsevents.c, which opens CoreFoundation with dlopen. A release build loads
 * no libraries by name, and the WASI backend never watches the file system,
 * so these stand in for it: a watch fails with UV_ENOSYS and there is
 * nothing to tear down. */

#include "uv.h"
#include "internal.h"

int uv__fsevents_init(uv_fs_event_t* handle) {
  (void) handle;
  return UV_ENOSYS;
}

int uv__fsevents_close(uv_fs_event_t* handle) {
  (void) handle;
  return UV_ENOSYS;
}

void uv__fsevents_loop_delete(uv_loop_t* loop) {
  (void) loop;
}
