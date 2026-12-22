#include <assert.h>
#define rl_render_window_size_set(...) ((void)0)
#define rl_log(...) ((void)0)
#define rl_vkdev_wait_idle(...) ((void)0)
#define rl_vkdev_buf_invalidate(...) abort()
#define rl_offscreen_backend() NULL
#define rl_offscreen_flip_ns(...) 0
#include <poll.h>
#include <fcntl.h>
#include <semaphore.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <time.h>
typedef struct ASurfaceControl { int dummy; } ASurfaceControl;
typedef int AChoreographer, AChoreographerFrameCallbackData, ASurfaceTransactionStats;
typedef void (*AChoreographer_vsyncCallback)(const AChoreographerFrameCallbackData *, void *);
typedef struct AHardwareBuffer { int id; } AHardwareBuffer;
typedef struct ASurfaceTransaction {
    void *ctx;
    void (*callback)(void *, ASurfaceTransactionStats *);
    AHardwareBuffer *buffer;
    float requested_hz;
    int transform;
    bool opaque;
} ASurfaceTransaction;
static ASurfaceTransaction tx;
static void apply(ASurfaceTransaction *t);
static void pump(void);
static int wait_fd(struct pollfd *, nfds_t, int);
static int present_fd(void);
static int publish_event(int fd, eventfd_t value);
#define eventfd_write publish_event
#define poll wait_fd
#define ASurfaceControl_release(c) ((void)0)
#define ASurfaceTransaction_create() (&tx)
#define ASurfaceTransaction_delete(t) (*(t) = (ASurfaceTransaction){0})
#define ASurfaceTransaction_apply(t) apply(t)
#define ASurfaceTransaction_setBuffer(t,c,b,fd) ((t)->buffer = (b))
#define ASurfaceTransaction_setOnComplete(t,x,fn) ((t)->ctx = (x), (t)->callback = (fn))
#define ASurfaceTransactionStats_getPresentFenceFd(s) present_fd()
#define ASurfaceTransactionStats_getPreviousReleaseFenceFd(s,c) (-1)
#define ASurfaceTransaction_setVisibility(...) ((void)0)
#define ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE 2
#define ASurfaceTransaction_setBufferTransparency(t,c,x) ((t)->opaque = (x) == ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE)
void ASurfaceTransaction_setBufferTransform(ASurfaceTransaction *t, ASurfaceControl *c, int32_t turn) {
    t->transform = turn;
}
#define ANATIVEWINDOW_TRANSFORM_ROTATE_90 4
#define ANATIVEWINDOW_TRANSFORM_ROTATE_270 7
static bool portrait_supported;
#define AHardwareBuffer_isSupported(desc) (portrait_supported && (desc)->width != 0)
#define ASurfaceTransaction_setFrameRate(t,c,hz,compat) ((t)->requested_hz = (hz))
#define ASurfaceTransaction_reparent(...) ((void)0)
#define AHardwareBuffer_release(...) ((void)0)
#define AHardwareBuffer_allocate(...) (-1)
#define AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM 1
#define AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT 1
#define AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE 2
#define AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY 4
typedef struct { int width, height, layers, format, usage; } AHardwareBuffer_Desc;
#define ALooper_forThread() 1
#define ALooper_prepare(...) 1
#define ALooper_pollOnce(...) pump()
#define AChoreographer_getInstance() ((AChoreographer *)1)
#define AChoreographer_postFrameCallback64(...) abort()
