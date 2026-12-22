/**
 * @file android_sdl3.c
 * @brief Android glue through SDL3 (zlib license): logcat for stdio, the app's files directory, the haptic tick,
 * the app's settings page, its GPU driver checks and its game data import.
 */
#ifdef __ANDROID__

#include <relift/finish.h>
#include "core.h"
#include "hostlib.h"

#include <relift/android.h>
#include <relift/thread_name.h>
#include <relift/touchpad.h>

#include <SDL3/SDL.h>

#include <android/log.h>
#include <sys/auxv.h>
#include <jni.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define LOG_TAG "relift"
#define LINE_MAX_BYTES 1024

extern const int rl_lifted_rcpc __attribute__((weak));

static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_log_read = -1;
static const int g_stdio[] = { STDOUT_FILENO, STDERR_FILENO };
static struct saved_fd {
    int fd, flags;
} g_saved[2];

static void restore_stdio(int target, struct saved_fd saved)
{
    int rc;
    do {
        rc = dup3(saved.fd, target, saved.flags & FD_CLOEXEC ? O_CLOEXEC : 0);
    } while (rc < 0 && (errno == EINTR || errno == EBUSY));
    if (rc < 0) {
        close(target);
        __android_log_write(ANDROID_LOG_ERROR, LOG_TAG, "could not restore stdio after log pipe stopped");
    }
}

static void close_reader(int input)
{
    pthread_mutex_lock(&g_log_lock);
    if (g_log_read == input) {
        for (size_t i = 0; i < 2; i++) {
            restore_stdio(g_stdio[i], g_saved[i]);
            close(g_saved[i].fd);
        }
        g_log_read = -1;
    }
    close(input);
    pthread_mutex_unlock(&g_log_lock);
}

static void *pump(void *arg)
{
    rl_thread_name("relift-pump");
    int input = (int)(intptr_t)arg;
    char line[LINE_MAX_BYTES + 1];
    size_t n = 0;
    for (;;) {
        char c;
        ssize_t got = read(input, &c, 1);
        if (got < 0 && errno == EINTR)
            continue;
        if (got != 1)
            break;
        if (c != '\n' && n < LINE_MAX_BYTES) {
            line[n++] = c;
            continue;
        }
        line[n] = 0;
        __android_log_write(ANDROID_LOG_INFO, LOG_TAG, line);
        n = 0;
    }
    close_reader(input);
    return NULL;
}

static void drain(void)
{
    fflush(stdout);
    fflush(stderr);
    for (int i = 0; i < 100; i++) {
        int pending = 0;
        pthread_mutex_lock(&g_log_lock);
        int input = g_log_read;
        bool available = input >= 0 && ioctl(input, FIONREAD, &pending) == 0;
        pthread_mutex_unlock(&g_log_lock);
        if (input < 0)
            return;
        if (!available || pending == 0)
            break;
        usleep(2000);
    }
    usleep(5000);
}

void rl_android_flush(void) { drain(); }

static bool call_activity(const char *method, const char *arg)
{
    JNIEnv *env = SDL_GetAndroidJNIEnv();
    jobject act = SDL_GetAndroidActivity();
    if (!env || !act)
        return false;
    jclass c = (*env)->GetObjectClass(env, act);
    jmethodID m = c ? (*env)->GetMethodID(env, c, method, arg ? "(Ljava/lang/String;)V" : "()V") : NULL;
    if (m) {
        if (arg) {
            jstring s = (*env)->NewStringUTF(env, arg);
            (*env)->CallVoidMethod(env, act, m, s);
            if (s)
                (*env)->DeleteLocalRef(env, s);
        } else {
            (*env)->CallVoidMethod(env, act, m);
        }
    }
    if ((*env)->ExceptionCheck(env))
        (*env)->ExceptionClear(env);
    if (c)
        (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
    return m != NULL;
}

static void driver_failed(const char *name) { call_activity("reliftGpuDriverFailed", name); }

static void driver_loaded(const char *name) { call_activity("reliftGpuDriverLoaded", name); }

bool rl_android_call(const char *method, const char *arg) { return call_activity(method, arg); }

bool rl_android_call_str(const char *method, char *out, size_t size)
{
    if (size)
        out[0] = 0;
    JNIEnv *env = SDL_GetAndroidJNIEnv();
    jobject act = SDL_GetAndroidActivity();
    if (!env || !act)
        return false;
    jclass c = (*env)->GetObjectClass(env, act);
    jmethodID m = c ? (*env)->GetMethodID(env, c, method, "()Ljava/lang/String;") : NULL;
    bool ok = false;
    if (m) {
        jstring r = (jstring)(*env)->CallObjectMethod(env, act, m);
        if (!(*env)->ExceptionCheck(env) && r) {
            const char *t = (*env)->GetStringUTFChars(env, r, NULL);
            if (t) {
                snprintf(out, size, "%s", t);
                (*env)->ReleaseStringUTFChars(env, r, t);
                ok = true;
            }
        }
        if (r)
            (*env)->DeleteLocalRef(env, r);
    }
    if ((*env)->ExceptionCheck(env))
        (*env)->ExceptionClear(env);
    if (c)
        (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, act);
    return ok;
}

static void *apk_asset(const char *name, size_t *len)
{
    size_t n = 0;
    void *data = SDL_LoadFile(name, &n);
    if (!data)
        return NULL;
    void *copy = malloc(n ? n : 1);
    if (copy) {
        memcpy(copy, data, n);
        *len = n;
    }
    SDL_free(data);
    return copy;
}

static bool redirect_fd(int from, int to)
{
    int rc;
    do {
        rc = dup2(from, to);
    } while (rc < 0 && (errno == EINTR || errno == EBUSY));
    return rc >= 0;
}

static void redirect_stdio(void)
{
    struct saved_fd saved[2] = { { -1, 0 }, { -1, 0 } };
    for (size_t i = 0; i < 2; i++) {
        saved[i].flags = fcntl(g_stdio[i], F_GETFD);
        if (saved[i].flags < 0)
            goto cleanup;
        saved[i].fd = fcntl(g_stdio[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        if (saved[i].fd < 0)
            goto cleanup;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0)
        goto cleanup;
    pthread_mutex_lock(&g_log_lock);
    pthread_t t;
    if (pthread_create(&t, NULL, pump, (void *)(intptr_t)fds[0]) != 0) {
        pthread_mutex_unlock(&g_log_lock);
        close(fds[0]);
        close(fds[1]);
        goto cleanup;
    }
    bool out = redirect_fd(fds[1], STDOUT_FILENO);
    bool err = out && redirect_fd(fds[1], STDERR_FILENO);
    if (out && !err)
        restore_stdio(STDOUT_FILENO, saved[0]);
    close(fds[1]);
    if (err) {
        memcpy(g_saved, saved, sizeof saved);
        g_log_read = fds[0];
    }
    pthread_mutex_unlock(&g_log_lock);
    if (!err) {
        pthread_join(t, NULL);
        goto cleanup;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);
    pthread_detach(t);
    (void)rl_at_runtime_finish(drain);
    return;

cleanup:
    for (size_t i = 0; i < 2; i++)
        if (saved[i].fd >= 0)
            close(saved[i].fd);
}

static void init_once(void)
{
    rl_set_asset_loader(apk_asset);
    rl_hostlib_on_gpu_driver_failed(driver_failed);
    rl_hostlib_on_gpu_driver_loaded(driver_loaded);
    {
        /* the manifest says whether this app offers a GPU driver choice (relift.gpu_driver) */
        char offered[8] = "";
        if (rl_android_call_str("reliftGpuDriverOffered", offered, sizeof offered))
            rl_hostlib_set_driver_choice(strcmp(offered, "false") != 0);
    }
    const char *dir = rl_android_files_dir();
    if (dir) {
        setenv("HOME", dir, 1);
        char reports[4096];
        snprintf(reports, sizeof reports, "%s/reports", dir);
        rl_report_set_dir(reports);
    }
    redirect_stdio();
}

void rl_android_init(void)
{
#if defined(__aarch64__)
    /* Lifted code built with +rcpc runs guest LDAPR as the host's LDAPR, which a CPU without
     * FEAT_LRCPC cannot execute; a build with RELIFT_RCPC=0 keeps LDAR. */
    if (&rl_lifted_rcpc != NULL) {
        if (!(getauxval(AT_HWCAP) & (1UL << 15))) { /* HWCAP_LRCPC */
            __android_log_print(ANDROID_LOG_FATAL, LOG_TAG, "this CPU lacks FEAT_LRCPC and the game's code was built for it: rebuild with RELIFT_RCPC=0");
            rl_finish_exit(1);
        }
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "guest LDAPR runs as the host's LDAPR (FEAT_LRCPC present)");
    } else {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "guest LDAPR runs as LDAR (built with RELIFT_RCPC=0)");
    }
#endif
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, init_once);
}

const char *rl_android_files_dir(void) { return SDL_GetAndroidInternalStoragePath(); }

const char *rl_android_external_dir(void) { return SDL_GetAndroidExternalStoragePath(); }

JNIEXPORT void JNICALL Java_dev_relift_app_MainActivity_nativeSettingsDone(JNIEnv *env, jclass cls, jint next);
JNIEXPORT jstring JNICALL Java_dev_relift_app_MainActivity_nativeGpuDriverLoaded(JNIEnv *env, jclass cls);
JNIEXPORT jstring JNICALL Java_dev_relift_app_GpuProbe_nativeProbe(JNIEnv *env, jclass cls, jstring dir,
                                                                  jstring library);

void rl_android_haptic(void) { call_activity("reliftHaptic", NULL); }

bool rl_android_data_checked(const char *report) { return call_activity("reliftDataChecked", report); }

void rl_android_settings(void)
{
    if (!call_activity("reliftOpenSettings", NULL))
        rl_touchpad_host_settings_done(RL_TOUCHPAD_HOST_PAUSE);
}

JNIEXPORT void JNICALL Java_dev_relift_app_MainActivity_nativeSettingsDone(JNIEnv *env, jclass cls, jint next)
{
    (void)env;
    (void)cls;
    rl_touchpad_host_settings_done(next);
}

JNIEXPORT jstring JNICALL Java_dev_relift_app_MainActivity_nativeGpuDriverLoaded(JNIEnv *env, jclass cls)
{
    (void)cls;
    const char *name = rl_hostlib_gpu_driver_loaded();
    return name ? (*env)->NewStringUTF(env, name) : NULL;
}

JNIEXPORT jstring JNICALL Java_dev_relift_app_GpuProbe_nativeProbe(JNIEnv *env, jclass cls, jstring dir,
                                                                  jstring library)
{
    (void)cls;
    const char *d = dir ? (*env)->GetStringUTFChars(env, dir, NULL) : NULL;
    const char *l = library ? (*env)->GetStringUTFChars(env, library, NULL) : NULL;
    char out[2048], text[2100];
    bool ok = rl_hostlib_vulkan_probe(d, l, out, sizeof out);
    snprintf(text, sizeof text, "%s\n%s", ok ? "ok" : "error", out);
    if (d)
        (*env)->ReleaseStringUTFChars(env, dir, d);
    if (l)
        (*env)->ReleaseStringUTFChars(env, library, l);
    return (*env)->NewStringUTF(env, text);
}

#endif