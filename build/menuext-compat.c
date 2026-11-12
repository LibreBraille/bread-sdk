/* Keep the menu watchdog's pthread imports on the reader's glibc ABI. */
#include <pthread.h>
#include <stddef.h>
extern int old_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
extern int old_pthread_attr_setstacksize(pthread_attr_t *, size_t);
__asm__(".symver old_pthread_create,pthread_create@GLIBC_2.4");
__asm__(".symver old_pthread_attr_setstacksize,pthread_attr_setstacksize@GLIBC_2.4");
__attribute__((visibility("hidden")))
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes,
                          void *(*start)(void *), void *argument) {
    return old_pthread_create(thread, attributes, start, argument);
}
__attribute__((visibility("hidden")))
int __wrap_pthread_attr_setstacksize(pthread_attr_t *attributes, size_t size) {
    return old_pthread_attr_setstacksize(attributes, size);
}
