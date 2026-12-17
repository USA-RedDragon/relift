/* Test host only: invoke the same DSO and JS callbacks from Node workers. */
#include <node_api.h>
#include <stdbool.h>
#include <stdint.h>

extern int bridge_run(uint8_t *, size_t, uint64_t *, void *, void *, bool (*)(void *, void *));

static bool invoke(void *env, void *obj)
{
    napi_handle_scope scope;
    napi_value fn, result;
    if (napi_open_handle_scope(env, &scope) != napi_ok)
        return false;
    bool ok = napi_get_named_property(env, obj, "invoke", &fn) == napi_ok &&
              napi_call_function(env, obj, fn, 0, NULL, &result) == napi_ok;
    napi_close_handle_scope(env, scope);
    return ok;
}

static napi_value entry(napi_env env, napi_callback_info info)
{
    napi_value args[3], ret;
    size_t count = 3, len[2];
    void *ptr[2];
    if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok || count != 3)
        return NULL;
    for (size_t i = 0; i < 2; i++) {
        napi_typedarray_type type;
        if (napi_get_typedarray_info(env, args[i], &type, &len[i], &ptr[i], NULL, NULL) != napi_ok ||
            type != napi_uint8_array || !ptr[i])
            return NULL;
    }
    if (len[1] != 256)
        return NULL;
    int rc = bridge_run(ptr[0], len[0], ptr[1], env, args[2], invoke);
    if (rc < 0 || napi_create_int32(env, rc, &ret) != napi_ok)
        return NULL;
    return ret;
}

NAPI_MODULE_INIT()
{
    napi_value function;
    if (napi_create_function(env, "reliftNative", NAPI_AUTO_LENGTH, entry, NULL, &function) != napi_ok)
        return NULL;
    if (napi_set_named_property(env, exports, "entry", function) != napi_ok)
        return NULL;
    return exports;
}