#ifndef PS_BATCH_POOL_H
#define PS_BATCH_POOL_H

#include <pthread.h>
#include <semaphore.h>

enum { PS_POOL_WORKERS = 4 };
typedef void (*ps_batch_task)(int index, void *context);

struct ps_batch_pool {
    sem_t pending;
    sem_t finished;
    pthread_mutex_t dispatch;
    pthread_t threads[PS_POOL_WORKERS];
    int started;
    int stopping;
    int next;
    ps_batch_task task;
    void *context;
};

int ps_batch_pool_start(struct ps_batch_pool *pool);
void ps_batch_pool_run(struct ps_batch_pool *pool, int count, ps_batch_task task, void *context);
void ps_batch_pool_stop(struct ps_batch_pool *pool);

#endif
