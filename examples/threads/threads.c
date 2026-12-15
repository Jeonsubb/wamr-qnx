/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * WASI threads on QNX: four WebAssembly threads, each a QNX thread created by
 * the runtime, add to one counter under a mutex and to another with an
 * atomic. WASI threads are on by default in the QNX build of iwasm
 * (WAMR_BUILD_LIB_WASI_THREADS).
 *
 *   clang --target=wasm32-wasip1-threads -pthread -O2 \
 *       -Wl,--import-memory,--export-memory,--max-memory=4194304 \
 *       -o threads.wasm threads.c
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>

#define THREADS 4
#define ROUNDS 100000

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static long locked_sum;
static atomic_long atomic_sum;

static void *
worker(void *arg)
{
    long id = (long)arg;

    for (int i = 0; i < ROUNDS; i++) {
        pthread_mutex_lock(&lock);
        locked_sum++;
        pthread_mutex_unlock(&lock);
        atomic_fetch_add(&atomic_sum, 1);
    }
    return (void *)(id * 10);
}

int
main(void)
{
    pthread_t t[THREADS];
    long joined = 0;

    for (long i = 0; i < THREADS; i++) {
        if (pthread_create(&t[i], NULL, worker, (void *)i) != 0) {
            perror("pthread_create");
            return 1;
        }
    }
    for (int i = 0; i < THREADS; i++) {
        void *ret;
        pthread_join(t[i], &ret);
        joined += (long)ret;
    }
    printf("threads=%d mutex_sum=%ld atomic_sum=%ld join_values=%ld\n",
           THREADS, locked_sum, (long)atomic_sum, joined);
    return locked_sum == (long)THREADS * ROUNDS
                   && atomic_sum == (long)THREADS * ROUNDS && joined == 60
               ? 0
               : 1;
}
