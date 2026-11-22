/* Link with the distribution cross toolchain while retaining the ARM glibc
 * 2.4 ABI used by the reader (glibc 2.26). No firmware libraries are inputs.
 * --wrap also covers references from the toolchain's crt1 startup object. */
#define _GNU_SOURCE
#include <stddef.h>
#include <dlfcn.h>
#ifdef BREAD_RUNTIME_SHARED
#define COMPAT_VIS __attribute__((visibility("hidden")))
#else
#define COMPAT_VIS
#endif

typedef int (*main_fn)(int, char **, char **);
typedef void (*init_fn)(int, char **, char **);
extern int old_start(main_fn, int, char **, init_fn, void (*)(void),
                     void (*)(void), void *);
extern void *old_dlopen(const char *, int);
extern void *old_dlsym(void *, const char *);
extern int old_dlclose(void *);
extern char *old_dlerror(void);
extern int old_dladdr(const void *, Dl_info *);
extern int old_dladdr1(const void *, Dl_info *, void **, int);
__asm__(".symver old_start,__libc_start_main@GLIBC_2.4");
__asm__(".symver old_dlopen,dlopen@GLIBC_2.4");
__asm__(".symver old_dlsym,dlsym@GLIBC_2.4");
__asm__(".symver old_dlclose,dlclose@GLIBC_2.4");
__asm__(".symver old_dlerror,dlerror@GLIBC_2.4");
__asm__(".symver old_dladdr,dladdr@GLIBC_2.4");
__asm__(".symver old_dladdr1,dladdr1@GLIBC_2.4");

#ifndef BREAD_RUNTIME_SHARED
extern void _init(void);
extern init_fn __init_array_start[], __init_array_end[];

static void legacy_init(int argc, char **argv, char **envp)
{
    _init();
    for (init_fn *p = __init_array_start; p != __init_array_end; ++p)
        (*p)(argc, argv, envp);
}

int __wrap___libc_start_main(main_fn main, int argc, char **argv, init_fn init,
                           void (*fini)(void), void (*rtld_fini)(void), void *stack)
{
    /* New crt1 passes NULL; old glibc expects the executable's init callback. */
    return old_start(main, argc, argv, init ? init : legacy_init, fini, rtld_fini, stack);
}
#endif
COMPAT_VIS void *__wrap_dlopen(const char *name, int flags) { return old_dlopen(name, flags); }
COMPAT_VIS void *__wrap_dlsym(void *handle, const char *name) { return old_dlsym(handle, name); }
COMPAT_VIS int __wrap_dlclose(void *handle) { return old_dlclose(handle); }
COMPAT_VIS char *__wrap_dlerror(void) { return old_dlerror(); }
COMPAT_VIS int __wrap_dladdr(const void *address, Dl_info *info) { return old_dladdr(address, info); }
COMPAT_VIS int __wrap_dladdr1(const void *address, Dl_info *info, void **extra, int flags) { return old_dladdr1(address, info, extra, flags); }
