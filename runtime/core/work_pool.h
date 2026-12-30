/** @file work_pool.h
 * @brief Single-owner, synchronous batches of independent host work. A null pool runs inline.
 */
#ifndef RELIFT_WORK_POOL_H
#define RELIFT_WORK_POOL_H

typedef struct rl_work_pool rl_work_pool;
typedef void (*rl_work_item)(void *context, unsigned index);

rl_work_pool *rl_work_pool_create(void);
void rl_work_pool_run(rl_work_pool *pool, unsigned count, rl_work_item work, void *context);
void rl_work_pool_free(rl_work_pool *pool);

#endif
