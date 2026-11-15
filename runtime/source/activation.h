#pragma once
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__arm__) && defined(__GLIBC__)
__asm__(".symver fcntl,fcntl@GLIBC_2.4");
#endif

/* Only the private supervisor controls child signal policy. The application may
 * ignore/reap SIGCHLD; a bounded result pipe carries the coordinator decision. */
#ifndef BREAD_BOOT_HOOK
#define BREAD_BOOT_HOOK "/usr/lib/bread-boot/allowed.sh"
#endif
#ifndef BREAD_BOOT_COORDINATOR
#define BREAD_BOOT_COORDINATOR "/usr/lib/bread-boot/bread-boot"
#endif
static inline int64_t bread_activation_milliseconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Async-signal-safe after fork. Inspect actual Linux descriptors, avoiding a
 * million close() calls with high RLIMIT_NOFILE. The pre-fork bound is a
 * fail-closed fallback if /proc is absent, within the parent's deadline. */
static inline void bread_activation_close_fds(long bound) {
    int directory = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory >= 0) {
        struct Entry { uint64_t inode; int64_t offset; unsigned short size; unsigned char type; char name[1]; };
        union { uint64_t alignment; char bytes[4096]; } buffer;
        long count;
        while ((count = syscall(SYS_getdents64, directory, buffer.bytes, sizeof buffer.bytes)) > 0) {
            long offset = 0;
            while (offset < count) {
                struct Entry *entry = (struct Entry *)(buffer.bytes + offset);
                if (count - offset < (long)offsetof(struct Entry, name) + 1 ||
                        entry->size < offsetof(struct Entry, name) + 2 || entry->size > count - offset) {
                    close(directory); goto fallback;
                }
                char *name = (char *)entry + offsetof(struct Entry, name);
                unsigned value = 0;
                size_t index = 0, limit = entry->size - offsetof(struct Entry, name);
                while (index < limit && name[index] >= '0' && name[index] <= '9' && value <= INT_MAX / 10u)
                    value = value * 10 + (unsigned)(name[index++] - '0');
                if (index && index < limit && !name[index] && value <= INT_MAX &&
                        value > 3 && (int)value != directory) close((int)value);
                offset += entry->size;
            }
        }
        close(directory);
        if (!count) return;
    }
fallback:
    for (long descriptor = 4; descriptor < bound; ++descriptor) close((int)descriptor);
}

static inline int bread_activation_reap(pid_t child) {
    int64_t end = bread_activation_milliseconds();
    if (end < 0) return 0;
    end += 500;
    for (;;) {
        pid_t result = waitpid(child, NULL, WNOHANG);
        if (result == child || (result < 0 && errno == ECHILD)) return 1;
        if (result < 0 && errno != EINTR) return 0;
        int64_t now = bread_activation_milliseconds();
        if (now < 0 || now >= end) return 0;
        (void)poll(NULL, 0, 1);
    }
}

static inline void bread_activation_cancel(pid_t child, int ready) {
    if (ready) (void)kill(-child, SIGKILL);
    /* Before Ready, only the direct child exists. Signal it only while it is
     * still waitable; a reaped child is never interpreted as a managed process group. */
    else if (waitpid(child, NULL, WNOHANG) == 0) (void)kill(child, SIGKILL);
}

/* Shared process boundary for activation and synchronous persistence bridges.
 * Callers provide a fixed coordinator path and argv, never a shell command.
 * Child environment/signal/fd policy stays identical for every consumer. */
static inline int bread_coordinator_run(const char *command, char *const arguments[], unsigned timeout_ms) {
    if (!command || command[0] != '/' || !arguments || !arguments[0] || !timeout_ms || timeout_ms > 120000) return 0;
    long bound = sysconf(_SC_OPEN_MAX);
    if (bound < 4 || bound > INT_MAX) return 0;
    int descriptors[2];
    if (pipe(descriptors)) return 0;
    if (fcntl(descriptors[0], F_SETFD, FD_CLOEXEC) || fcntl(descriptors[1], F_SETFD, FD_CLOEXEC) ||
            fcntl(descriptors[0], F_SETFL, O_NONBLOCK)) {
        close(descriptors[0]); close(descriptors[1]); return 0;
    }
    int64_t end = bread_activation_milliseconds();
    if (end < 0) { close(descriptors[0]); close(descriptors[1]); return 0; }
    end += timeout_ms;
    pid_t child = fork();
    if (child < 0) { close(descriptors[0]); close(descriptors[1]); return 0; }
    if (!child) {
        close(descriptors[0]);
        if (setpgid(0, 0)) _exit(127); /* Never signal an inherited group. */
        struct sigaction action = {};
        action.sa_handler = SIG_DFL;
        sigemptyset(&action.sa_mask);
        for (int number = 1; number < NSIG; ++number)
            if (number != SIGKILL && number != SIGSTOP && sigaction(number, &action, NULL) && errno != EINVAL) _exit(127);
        sigset_t mask;
        sigemptyset(&mask);
        if (sigprocmask(SIG_SETMASK, &mask, NULL)) _exit(127);
        /* Reserve fd 3 before stdio redirection, including callers with closed
         * stdio. CLOEXEC prevents the actual coordinator inheriting this pipe. */
        if (descriptors[1] != 3) {
            if (dup2(descriptors[1], 3) != 3) _exit(127);
            close(descriptors[1]);
        }
        if (fcntl(3, F_SETFD, FD_CLOEXEC)) _exit(127);
        /* Ready certifies this exact child's private group exists. If the
         * parent timed out before Ready, SIGPIPE/EPIPE prevents coordinator exec. */
        if (write(3, "R", 1) != 1) _exit(127);
        int sink = open("/dev/null", O_RDWR);
        if (sink < 0 || dup2(sink, 0) < 0 || dup2(sink, 1) < 0 || dup2(sink, 2) < 0) _exit(127);
        if (sink > 3) close(sink);
        bread_activation_close_fds(bound);
        pid_t coordinator = fork();
        if (coordinator < 0) _exit(127);
        if (!coordinator) {
            char path[] = "PATH=/usr/sbin:/usr/bin:/sbin:/bin";
            char locale[] = "LANG=C";
            char *const environment[] = {path, locale, NULL};
            execve(command, arguments, environment);
            _exit(127);
        }
        int status;
        pid_t waited;
        do { waited = waitpid(coordinator, &status, 0); } while (waited < 0 && errno == EINTR);
        char decision = waited == coordinator && WIFEXITED(status) && !WEXITSTATUS(status) ? 'A' : 'D';
        (void)write(3, &decision, 1);
        _exit(0);
    }
    close(descriptors[1]);
    int ready = 0, allowed = 0;
    for (;;) {
        int64_t now = bread_activation_milliseconds();
        if (now < 0 || now >= end) break;
        struct pollfd pending = {descriptors[0], POLLIN, 0};
        int result = poll(&pending, 1, (int)(end - now));
        if (result < 0) { if (errno == EINTR) continue; break; }
        if (!result) break;
        char token;
        ssize_t count = read(descriptors[0], &token, 1);
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (count != 1) break;
        if (!ready && token == 'R') { ready = 1; continue; }
        allowed = ready && token == 'A';
        break;
    }
    close(descriptors[0]);
    if (!allowed) bread_activation_cancel(child, ready);
    if (!bread_activation_reap(child)) {
        bread_activation_cancel(child, ready);
        (void)bread_activation_reap(child);
        return 0;
    }
    return allowed;
}

static inline int bread_activation_allowed(void) {
    char target[1];
    ssize_t linked = readlink(BREAD_BOOT_HOOK, target, sizeof target);
    if (linked < 0 && errno == ENOENT && access(BREAD_BOOT_HOOK, F_OK) < 0 && errno == ENOENT)
        return 0; /* Missing system activation infrastructure leaves retained apps dormant. */
    if (readlink(BREAD_BOOT_COORDINATOR, target, sizeof target) >= 0 ||
            errno != EINVAL || access(BREAD_BOOT_COORDINATOR, X_OK)) return 0;
    char command[] = BREAD_BOOT_COORDINATOR;
    char query[] = "activation-allowed";
    char *const arguments[] = {command, query, NULL};
    return bread_coordinator_run(command, arguments, 2000);
}
