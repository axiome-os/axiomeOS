#ifndef AXIOME_LIBC_PTHREAD_H
#define AXIOME_LIBC_PTHREAD_H

#include <stddef.h>

/* Minimal pthread stubs for single-threaded environments.
   All mutex/cond operations are no-ops since there is only one thread. */

typedef unsigned long pthread_t;
typedef int pthread_once_t;
typedef struct { int _dummy; } pthread_mutex_t;
typedef struct { int _dummy; } pthread_cond_t;
typedef struct { int _dummy; } pthread_key_t;
typedef struct { int _dummy; } pthread_attr_t;
typedef struct { int _dummy; } pthread_condattr_t;
typedef union { char __size[56]; int __align; } pthread_mutexattr_t;

#define PTHREAD_ONCE_INIT 0
#define PTHREAD_MUTEX_INITIALIZER { 0 }
#define PTHREAD_COND_INITIALIZER { 0 }
#define PTHREAD_CREATE_DETACHED 1
#define ETIMEDOUT 60

static inline int pthread_once(pthread_once_t *once, void (*callback)(void))
{
    if (*once == 0) {
        *once = 1;
        if (callback)
            callback();
    }
    return 0;
}

static inline int pthread_mutex_init(pthread_mutex_t *m, const void *attr)
{
    (void)m; (void)attr;
    return 0;
}

static inline int pthread_mutex_destroy(pthread_mutex_t *m)
{
    (void)m;
    return 0;
}

static inline int pthread_mutex_lock(pthread_mutex_t *m)
{
    (void)m;
    return 0;
}

static inline int pthread_mutex_unlock(pthread_mutex_t *m)
{
    (void)m;
    return 0;
}

static inline int pthread_cond_init(pthread_cond_t *c, const void *attr)
{
    (void)c; (void)attr;
    return 0;
}

static inline int pthread_cond_destroy(pthread_cond_t *c)
{
    (void)c;
    return 0;
}

static inline int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
    (void)c; (void)m;
    return 0;
}

static inline int pthread_cond_signal(pthread_cond_t *c)
{
    (void)c;
    return 0;
}

static inline int pthread_cond_broadcast(pthread_cond_t *c)
{
    (void)c;
    return 0;
}

static inline int pthread_condattr_init(pthread_condattr_t *attr)
{
    (void)attr;
    return 0;
}

static inline int pthread_condattr_setclock(pthread_condattr_t *attr, int clock_id)
{
    (void)attr; (void)clock_id;
    return 0;
}

static inline int pthread_condattr_destroy(pthread_condattr_t *attr)
{
    (void)attr;
    return 0;
}

static inline int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m,
                                          const struct timespec *abstime)
{
    (void)c; (void)m; (void)abstime;
    return ETIMEDOUT;
}

static inline int pthread_attr_init(pthread_attr_t *attr)
{
    (void)attr;
    return 0;
}

static inline int pthread_attr_setstacksize(pthread_attr_t *attr, size_t stacksize)
{
    (void)attr; (void)stacksize;
    return 0;
}

static inline int pthread_attr_setdetachstate(pthread_attr_t *attr, int state)
{
    (void)attr; (void)state;
    return 0;
}

static inline int pthread_attr_destroy(pthread_attr_t *attr)
{
    (void)attr;
    return 0;
}

static inline int pthread_create(pthread_t *t, const void *attr,
                                 void *(*start)(void *), void *arg)
{
    (void)t; (void)attr; (void)start; (void)arg;
    return -1; /* threading not supported */
}

static inline int pthread_join(pthread_t t, void **retval)
{
    (void)t; (void)retval;
    return -1;
}

static inline int pthread_key_create(pthread_key_t *key, void (*destr)(void *))
{
    (void)key; (void)destr;
    return 0;
}

static inline int pthread_key_delete(pthread_key_t key)
{
    (void)key;
    return 0;
}

static inline void *pthread_getspecific(pthread_key_t key)
{
    (void)key;
    return NULL;
}

static inline int pthread_setspecific(pthread_key_t key, const void *value)
{
    (void)key; (void)value;
    return 0;
}

#endif /* AXIOME_LIBC_PTHREAD_H */
