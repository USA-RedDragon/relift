/* Compile both variants and inspect their imports before linking rlfl_run.c. */
#include "rlfl.h"

int rl_test_provider_disabled(rlfl *g) {
#ifdef RL_TEST_PROVIDER_BOUND
  return rlfl_set_texture_views_v1(g, NULL);
#else
  (void)g;
  return 0; /* No strong or weak setter reference in a provider-off consumer. */
#endif
}
