/** @file present_android.h
 * Android child layer for fixed-cadence frames. Private to present.c. Only the
 * presenter touches Vulkan or the pool; Binder callbacks carry opaque
 * non-reusable IDs, never pointers into presenter storage.
 */
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

static void (*panel_hook)(int64_t, int64_t);
void rl_present_set_panel_hook(void (*fn)(int64_t, int64_t)) {
  __atomic_store_n(&panel_hook, fn, __ATOMIC_RELEASE);
}

typedef struct layer_image {
  struct layer_image *next;
  AHardwareBuffer *ahb;
  VkImage image;
  VkDeviceMemory memory;
  int release;
} layer_image;

typedef struct layer_receipt {
  struct layer_receipt *pending;
  uintptr_t id;
  struct android_layer *owner;
  int event, present, release;
  atomic_bool completed;
  bool replacing, received;
} layer_receipt;

typedef struct android_layer {
  layer_image *pool, *current, *previous, *submitted;
  ASurfaceControl *control;
  ASurfaceTransaction *transaction;
  layer_receipt receipts[2];
  unsigned next;
  bool staged;
  bool pool_busy;
  void (*set_transform)(ASurfaceTransaction *, ASurfaceControl *, int32_t);
  int64_t last_id, last_expected, last_deadline, last_tick;
} android_layer;

static pthread_mutex_t receipt_lock = PTHREAD_MUTEX_INITIALIZER;
static layer_receipt *pending_receipts;
static uintptr_t receipt_serial;

static bool register_receipt(layer_receipt *r) {
  pthread_mutex_lock(&receipt_lock);
  if (receipt_serial == UINTPTR_MAX) {
    pthread_mutex_unlock(&receipt_lock);
    return false;
  }
  r->id = ++receipt_serial;
  r->pending = pending_receipts;
  pending_receipts = r;
  pthread_mutex_unlock(&receipt_lock);
  return true;
}

static void release_layer(android_layer *l) {
  pthread_mutex_lock(&receipt_lock);
  layer_receipt **link = &pending_receipts;
  while (*link) {
    if ((*link)->owner == l)
      *link = (*link)->pending;
    else
      link = &(*link)->pending;
  }
  pthread_mutex_unlock(&receipt_lock);
  for (unsigned i = 0; i < 2; ++i) {
    layer_receipt *r = &l->receipts[i];
    if (r->release >= 0)
      close(r->release);
    if (r->present >= 0)
      close(r->present);
    close(r->event);
  }
  ASurfaceControl_release(l->control);
  free(l);
}

static void layer_completed(void *ctx, ASurfaceTransactionStats *stats) {
  pthread_mutex_lock(&receipt_lock);
  layer_receipt **link = &pending_receipts;
  while (*link && (*link)->id != (uintptr_t)ctx)
    link = &(*link)->pending;
  layer_receipt *r = *link;
  if (!r) {
    pthread_mutex_unlock(&receipt_lock);
    return;
  }
  *link = r->pending;
  r->present = ASurfaceTransactionStats_getPresentFenceFd(stats);
  if (r->replacing)
    r->release =
        ASurfaceTransactionStats_getPreviousReleaseFenceFd(stats, r->owner->control);
  atomic_store(&r->completed, true);
  eventfd_write(r->event, 1);
  pthread_mutex_unlock(&receipt_lock);
}

static void layer_free_image(rl_present *p, layer_image *b) {
  if (b->release >= 0)
    close(b->release);
  if (b->image)
    p->d->vkDestroyImage(p->d->device, (rlvk_handle)b->image, NULL);
  if (b->memory)
    p->d->vkFreeMemory(p->d->device, (rlvk_handle)b->memory, NULL);
  if (b->ahb)
    AHardwareBuffer_release(b->ahb);
  free(b);
}

static bool layer_collect_copy(rl_present *p, uint64_t timeout) {
  if (!p->pending_image)
    return true;
  int rc = p->d->checked_WaitForFences(p->d->device, 1, &p->fence, 1, timeout);
  if (rc != RLVK_SUCCESS && rc != VK_ERROR_DEVICE_LOST)
    return false;
  layer_free_image(p, p->pending_image);
  p->pending_image = NULL;
  return true;
}

static void layer_drop(rl_present *p) {
  android_layer *l = p->layer;
  if (!l)
    return;
  ASurfaceTransaction *t = l->transaction;

  if (l->staged) {
    ASurfaceTransaction_delete(t);
    t = ASurfaceTransaction_create();
  }
  if (t) {
    ASurfaceTransaction_reparent(t, l->control, NULL);
    ASurfaceTransaction_apply(t);
    ASurfaceTransaction_delete(t);
  }
  while (l->pool) {
    layer_image *b = l->pool;
    l->pool = b->next;
    if (b != p->pending_image)
      layer_free_image(p, b);
  }
  release_layer(l);
  p->layer = NULL;
  p->layer_image = 0;
  p->output_turn = 0;
  p->source_last = 0;
}

static AHardwareBuffer_Desc layer_desc(rl_present *p) {
  return (AHardwareBuffer_Desc){
      .width = p->output_turn ? p->sc_h : p->sc_w,
      .height = p->output_turn ? p->sc_w : p->sc_h,
      .layers = 1,
      .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
      .usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
               AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
               AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY};
}

static bool layer_open(rl_present *p) {
  android_layer *l = calloc(1, sizeof *l);
  if (!l)
    return false;
  for (unsigned i = 0; i < 2; ++i) {
    layer_receipt *r = &l->receipts[i];
    r->event = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (r->event < 0) {
      if (i)
        close(l->receipts[0].event);
      free(l);
      return false;
    }
    r->owner = l;
    atomic_init(&r->completed, false);
    r->present = r->release = -1;
  }
  l->transaction = ASurfaceTransaction_create();
  if (l->transaction)
    l->control = p->win->b->create_layer(p->win);
  if (!l->control) {
    if (l->transaction)
      ASurfaceTransaction_delete(l->transaction);
    close(l->receipts[0].event);
    close(l->receipts[1].event);
    free(l);
    return false;
  }
#ifdef __ANDROID__

  if (!p->turn_failed && (p->made_current & QUARTER_TURNS)) {
    l->set_transform = dlsym(RTLD_DEFAULT, "ASurfaceTransaction_setBufferTransform");
    if (l->set_transform) {
      p->output_turn = ov_turn(p->made_current);
      AHardwareBuffer_Desc desc = layer_desc(p);
      if (!AHardwareBuffer_isSupported(&desc))
        p->output_turn = 0;
    }
  }
#endif
  p->layer = l;
  return true;
}

static bool layer_valid(rl_present *p);

static bool layer_ready(rl_present *p, int fd, uint64_t deadline) {
  if (fd < 0)
    return true;
  struct pollfd f = {.fd = fd, .events = POLLIN};
  for (;;) {
    int ms = 0;
    if (deadline) {
      if (!layer_valid(p))
        return false;
      uint64_t now = rl_clock_ns();
      if (now >= deadline)
        return false;
      uint64_t left = deadline - now;
      ms = left > 5000000 ? 5 : (int)((left + 999999) / 1000000);
    }
    int rc = poll(&f, 1, ms);
    if (rc > 0)
      return (f.revents & POLLIN) != 0;
    if (!deadline || (rc < 0 && errno != EINTR))
      return false;
  }
}

static void layer_forget(rl_present *p, layer_receipt *r) {
  pthread_mutex_lock(&receipt_lock);
  layer_receipt **link = &pending_receipts;
  while (*link && *link != r)
    link = &(*link)->pending;
  if (*link)
    *link = r->pending;
  pthread_mutex_unlock(&receipt_lock);
  eventfd_t value;
  if (atomic_load(&r->completed)) {
    while (eventfd_read(r->event, &value) && errno == EINTR) {}
  } else if (p->layer->previous) {
    layer_image *lost = p->layer->previous;
    layer_image **b = &p->layer->pool;
    while (*b != lost)
      b = &(*b)->next;
    *b = lost->next;
    layer_free_image(p, lost);
    p->layer->previous = NULL;
  }
}

static bool layer_retire(rl_present *p) {
  android_layer *l = p->layer;
  if (!l->current)
    return true;
  layer_receipt *r = &l->receipts[l->next];
  uint64_t deadline = rl_clock_ns() + 100000000ull;
  eventfd_t value;
  if (!r->received && layer_ready(p, r->event, deadline))
    r->received = !eventfd_read(r->event, &value) && atomic_load(&r->completed);
  if (!r->received || !layer_ready(p, r->present, deadline)) {
    if (!layer_valid(p))
      return false;
    if (!r->received)
      layer_forget(p, r);
  }
  if (r->present >= 0)
    close(r->present);
  r->present = -1;
  if (l->previous)
    l->previous->release = r->release;
  r->release = -1;
  l->previous = NULL;
  return true;
}

static bool layer_advance(rl_present *p) {
  android_layer *l = p->layer;
  if (!l->submitted)
    return true;
  if (!layer_retire(p))
    return false;
  l->previous = l->current;
  l->current = l->submitted;
  l->submitted = NULL;
  return true;
}

static layer_image *layer_acquire(rl_present *p) {
  android_layer *l = p->layer;
  l->pool_busy = false;
  unsigned count = 0;
  for (layer_image *b = l->pool; b; b = b->next) {
    ++count;
    if (b == l->current || b == l->previous || !layer_ready(p, b->release, 0))
      continue;
    if (b->release >= 0)
      close(b->release);
    b->release = -1;
    return b;
  }
  if (count >= 4) {
    l->pool_busy = true;
    return NULL;
  }
  const rlvk_dev *d = p->d;
  VkDevice dev = (VkDevice)d->device;
#define FN(name) ((PFN_vk##name)rl_vkacct_native(d->vkGetDeviceProcAddr(d->device, "vk" #name)))
  PFN_vkGetAndroidHardwareBufferPropertiesANDROID properties =
      FN(GetAndroidHardwareBufferPropertiesANDROID);
  if (!properties)
    return NULL;
  layer_image *b = calloc(1, sizeof *b);
  if (!b)
    return NULL;
  b->release = -1;
  b->next = l->pool;
  l->pool = b;
  AHardwareBuffer_Desc desc = layer_desc(p);
  if (AHardwareBuffer_allocate(&desc, &b->ahb) != 0)
    return NULL;
  VkAndroidHardwareBufferPropertiesANDROID props = {
      .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
  if (properties(dev, b->ahb, &props) != 0)
    return NULL;
  VkExternalMemoryImageCreateInfo ext = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
      .handleTypes =
          VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
  VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .pNext = &ext,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = VK_FORMAT_R8G8B8A8_UNORM,
                          .extent = {desc.width, desc.height, 1},
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = VK_SAMPLE_COUNT_1_BIT,
                          .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                   VK_IMAGE_USAGE_SAMPLED_BIT};
  if (FN(CreateImage)(dev, &ci, NULL, &b->image) != 0)
    return NULL;
  VkImportAndroidHardwareBufferInfoANDROID imp = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
      .buffer = b->ahb};
  VkMemoryDedicatedAllocateInfo ded = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      .pNext = &imp,
      .image = b->image};
  if (!props.memoryTypeBits)
    return NULL;
  VkMemoryAllocateInfo alloc = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = &ded,
      .allocationSize = props.allocationSize,
      .memoryTypeIndex = (uint32_t)__builtin_ctz(props.memoryTypeBits)};
  if (FN(AllocateMemory)(dev, &alloc, NULL, &b->memory) != 0)
    return NULL;
  if (FN(BindImageMemory)(dev, b->image, b->memory, 0) != 0)
    return NULL;
#undef FN
  return b;
}

typedef enum { LAYER_FAILED, LAYER_SUBMITTED, LAYER_RETIRED } layer_result;

static pthread_mutex_t window_lock = PTHREAD_MUTEX_INITIALIZER;

void rl_present_window_changed(rl_window *win, int background) {
  pthread_mutex_lock(&window_lock);
  if (background >= 0)
    __atomic_store_n(&win->background, background != 0, __ATOMIC_RELEASE);
  __atomic_add_fetch(&win->generation, 1, __ATOMIC_RELEASE);
  pthread_mutex_unlock(&window_lock);
  rl_present_window_wake(win);
}

static bool layer_valid_locked(rl_present *p) {
  return !p->quit && p->surface_ok &&
         !__atomic_load_n(&p->win->background, __ATOMIC_ACQUIRE) &&
         __atomic_load_n(&p->win->generation, __ATOMIC_ACQUIRE) == p->gen_seen;
}

static bool layer_valid(rl_present *p) {
  pthread_mutex_lock(&p->lock);
  bool valid = layer_valid_locked(p);
  pthread_mutex_unlock(&p->lock);
  return valid;
}

static layer_result layer_submit(rl_present *p, layer_image *b, int64_t due) {
  android_layer *l = p->layer;
  int64_t submitted = (int64_t)rl_clock_ns();

  if (l->last_deadline && timeline.tick > 0 && timeline.tick == l->last_tick &&
      p->source_hint) {
    int64_t period = rl_fg_source_slot(1, 1, timeline.tick, p->source_hint) - 1;
    int64_t delay = l->last_deadline + period - timeline.tick - submitted;
    if (period >= 4 * timeline.tick && delay > 0 && delay < RL_FG_HITCH_NS &&
        !__atomic_load_n(&p->win->background, __ATOMIC_ACQUIRE))
      rl_sleep_ns((uint64_t)delay);
  }

  p->pending_image = b;

  for (;;) {
    if (!layer_valid(p))
      return LAYER_FAILED;
    int rc = p->d->checked_WaitForFences(p->d->device, 1, &p->fence, 1, 5000000);
    if (rc == RLVK_TIMEOUT)
      continue;
    if (rc == RLVK_SUCCESS || rc == VK_ERROR_DEVICE_LOST)
      p->pending_image = NULL;
    if (rc != RLVK_SUCCESS)
      return LAYER_FAILED;
    break;
  }
  if (!layer_valid(p))
    return LAYER_FAILED;
  layer_receipt *r = &l->receipts[l->next];
  r->received = false;
  r->replacing = l->current != NULL;
  atomic_store(&r->completed, false);
  if (!register_receipt(r))
    return LAYER_FAILED;
  ASurfaceTransaction *t = l->transaction;
  ASurfaceTransaction_setBuffer(t, l->control, b->ahb, -1);
#ifdef __ANDROID__
  if (p->output_turn) {
    l->set_transform(t, l->control, p->output_turn == 1
                                        ? ANATIVEWINDOW_TRANSFORM_ROTATE_270
                                        : ANATIVEWINDOW_TRANSFORM_ROTATE_90);
    ASurfaceTransaction_setBufferTransparency(
        t, l->control, ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE);
  }
#endif
  ASurfaceTransaction_setVisibility(t, l->control,
                                    ASURFACE_TRANSACTION_VISIBILITY_SHOW);
  ASurfaceTransaction_setFrameRate(
      t, l->control, (float)p->hinted_hz,
      ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
  ASurfaceTransaction_setOnComplete(t, (void *)r->id, layer_completed);
  l->staged = true;
  const rl_fg_target *target;
  int64_t start = (int64_t)rl_clock_ns();
  for (;;) {

    ALooper_pollOnce(0, NULL, NULL, NULL);
    int64_t now = (int64_t)rl_clock_ns();

    int64_t period = p->source_hint && timeline.tick > 0 ? rl_fg_source_slot(1, 1, timeline.tick, p->source_hint) - 1 : 0;
    target = l->last_expected && period >= 4 * timeline.tick
                 ? rl_fg_target_after(timeline.slots, timeline.count, now, l->last_expected, period)
                 : rl_fg_target_for(timeline.slots, timeline.count, now, due);
    if (now - start > RL_FG_HITCH_NS || !layer_valid(p))
      return LAYER_FAILED;
    if (target && (!l->current || target->id != l->last_id)) {
      timeline.target(t, target->id);
      pthread_mutex_lock(&p->lock);
      pthread_mutex_lock(&window_lock);
      bool valid = layer_valid_locked(p);
      bool live = (int64_t)rl_clock_ns() < target->deadline;
      if (valid && live)
        ASurfaceTransaction_apply(t);
      pthread_mutex_unlock(&window_lock);
      pthread_mutex_unlock(&p->lock);
      if (!valid)
        return LAYER_FAILED;
      if (!live)
        continue;
      l->staged = false;
      break;
    }
    if (!timeline.pending)
      sample_timeline();
    if (!timeline.pending)
      return LAYER_FAILED;
    ALooper_pollOnce((int)(RL_FG_HITCH_NS / 1000000), NULL, NULL, NULL);
  }
  l->last_id = target->id;
  l->last_expected = target->expected;
  l->last_deadline = target->deadline;
  l->last_tick = timeline.tick;

  l->next ^= 1;
  l->submitted = b;
  return layer_advance(p) ? LAYER_RETIRED : LAYER_SUBMITTED;
}