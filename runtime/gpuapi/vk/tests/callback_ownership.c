#include "../vk_cb.c"
#include <assert.h>

#ifdef VKF_TEST_LEGACY
#define new_callback(k, fn, user) ((void)(k), cb_new((fn), (user)))
#define finish_callbacks(k, owner) ((void)(k), (owner) ? vkf_cb_adopt(owner) : vkf_cb_release(0))
#else
#define new_callback(k, fn, user) cb_new((k), (fn), (user))
#define finish_callbacks(k, owner) vkf_cb_finish((k), (owner))
#endif

int main(void)
{
    vkf_call outer = {0}, inner = {0};
    vkf_cb *outside = new_callback(&outer, 11, 111);
    vkf_cb *inside = new_callback(&inner, 22, 222);
    finish_callbacks(&inner, 2);
    assert(g_cbs == inside && inside->next == NULL);
    vkf_cb_release(2);
    finish_callbacks(&outer, 1);
    assert(g_cbs == outside && outside->owner == 1);
    vkf_cb_release(1);

    outside = new_callback(&outer, 11, 111);
    new_callback(&inner, 22, 222);
    finish_callbacks(&inner, 0);
    finish_callbacks(&outer, 1);
    assert(g_cbs == outside && outside->owner == 1);
    vkf_cb_release(1);
    assert(g_cbs == NULL);
    return 0;
}
