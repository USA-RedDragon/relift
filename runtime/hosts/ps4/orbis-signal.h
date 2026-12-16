/* v0.5.4 include/signal.h:136 names this union member __sa_sigaction,
 * but the public macro at :142 drops the leading underscores. */
#include <signal.h>
#undef sa_sigaction
#define sa_sigaction __sa_handler.__sa_sigaction
