#ifndef RELIFT_HOST_CODE_THREADS_H
#define RELIFT_HOST_CODE_THREADS_H

#if defined(RL_DEBUG_STUB) && defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
void rl_code_create_begin(void);
void rl_code_create_end(int failed);
void rl_code_created(void);
void rl_code_bind(int bound);
int rl_code_wait_begin(void);
void rl_code_wait_end(int active);
#else
static inline void rl_code_create_begin(void) {}
static inline void rl_code_create_end(int failed) { (void)failed; }
static inline void rl_code_created(void) {}
static inline void rl_code_bind(int bound) { (void)bound; }
static inline int rl_code_wait_begin(void) { return 0; }
static inline void rl_code_wait_end(int active) { (void)active; }
#endif
#endif
