#ifndef RL_JSON_VIEW_H
#define RL_JSON_VIEW_H

#include <stddef.h>

/** @brief A borrowed JSON value, including string delimiters. */
typedef struct rl_json_view {
    const char *data;
    size_t size;
} rl_json_view;

/** @brief Field of an object with up to 32 distinct unescaped keys. NULL key validates a nonempty object. Empty on error or absence. */
rl_json_view rl_json_get(rl_json_view object, const char *key);
/** @brief Visit a validated array returned by rl_json_get. Returns zero at end or -1 on error. */
int rl_json_next(rl_json_view *array, rl_json_view *element);

#endif
