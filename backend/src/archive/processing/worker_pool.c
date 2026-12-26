#include "archive/processing/worker_pool.h"
#include <errno.h>

static void wait_for(sem_t *semaphore)
{
    int result;
    do {
        result = sem_wait(semaphore);
    } while (result == -1 && errno == EINTR);
}

static void *worker_main(void *context)
{
    struct ps_batch_pool *pool = context;
    for (;;) {
        wait_for(&pool->pending);
        /* The dispatch mutex protects the next task index and the shutdown flag. */
        pthread_mutex_lock(&pool->dispatch);
        if (pool->stopping) {
            pthread_mutex_unlock(&pool->dispatch);
            return NULL;
        }
        int index = pool->next++;
        ps_batch_task task = pool->task;
        void *task_context = pool->context;
        pthread_mutex_unlock(&pool->dispatch);

        /* Each thread owns its block. It runs the stage after releasing the mutex. */
        task(index, task_context);
        sem_post(&pool->finished);
    }
}

int ps_batch_pool_start(struct ps_batch_pool *pool)
{
    if (pthread_mutex_init(&pool->dispatch, NULL) != 0) return 0;
    if (sem_init(&pool->pending, 0, 0) != 0) {
        pthread_mutex_destroy(&pool->dispatch);
        return 0;
    }
    if (sem_init(&pool->finished, 0, 0) != 0) {
        sem_destroy(&pool->pending);
        pthread_mutex_destroy(&pool->dispatch);
        return 0;
    }

    /* Pthreads thread pool: start once per job, then reuse the same workers for every batch. */
    for (; pool->started < PS_POOL_WORKERS; ++pool->started) {
        if (pthread_create(&pool->threads[pool->started], NULL, worker_main, pool) != 0) {
            ps_batch_pool_stop(pool);
            return 0;
        }
    }
    return 1;
}

void ps_batch_pool_run(struct ps_batch_pool *pool, int count, ps_batch_task task, void *context)
{
    pthread_mutex_lock(&pool->dispatch);
    pool->task = task;
    pool->context = context;
    pool->next = 0;
    pthread_mutex_unlock(&pool->dispatch);

    /* Two counting semaphores implement bounded producer/consumer signaling.
       One pending permit assigns a block, and one finished permit returns it.
       No thread holds the dispatch mutex while waiting for a permit. */
    for (int i = 0; i < count; ++i) sem_post(&pool->pending);
    for (int i = 0; i < count; ++i) wait_for(&pool->finished);
}

void ps_batch_pool_stop(struct ps_batch_pool *pool)
{
    pthread_mutex_lock(&pool->dispatch);
    pool->stopping = 1;
    pthread_mutex_unlock(&pool->dispatch);

    for (int i = 0; i < pool->started; ++i) sem_post(&pool->pending);
    /* Join each Pthread before destroying the shared synchronization objects. */
    for (int i = 0; i < pool->started; ++i) pthread_join(pool->threads[i], NULL);
    sem_destroy(&pool->finished);
    sem_destroy(&pool->pending);
    pthread_mutex_destroy(&pool->dispatch);
}
