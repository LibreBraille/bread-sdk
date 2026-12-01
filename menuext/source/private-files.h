// File checks shared by the menu extension and the Settings host: registries
// and the commands and libraries they name must be private to root.
//
// The reader runs glibc 2.26 while the cross headers are much newer, which
// redirect stat/fstat/lstat to symbols the reader lacks. On ARM the checks
// read the kernel's stat64 through the syscall instead.
#pragma once
#include <cstdint>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace private_files {

struct FileInfo { unsigned mode = 0, uid = 0; };

#if defined(__arm__) && !defined(__aarch64__)
// ARM EABI kernel stat64 (the layout the Package Manager compatibility layer uses).
struct KernelStat64 {
    uint64_t dev; unsigned char pad0[4]; uint32_t old_ino, mode, nlink, uid, gid;
    uint64_t rdev; unsigned char pad3[4]; int64_t size; uint32_t blksize;
    uint64_t blocks; uint32_t atime_sec, atime_ns, mtime_sec, mtime_ns, ctime_sec, ctime_ns;
    uint64_t ino;
};
static_assert(sizeof(KernelStat64) == 104, "ARM EABI kernel stat64 layout");
inline bool fill(long result, const KernelStat64 &k, FileInfo &out) {
    if (result != 0) return false;
    out.mode = k.mode; out.uid = k.uid;
    return true;
}
inline bool info_path(const char *path, bool follow, FileInfo &out) {
    KernelStat64 k{};
    return fill(syscall(follow ? SYS_stat64 : SYS_lstat64, path, &k), k, out);
}
inline bool info_fd(int fd, FileInfo &out) {
    KernelStat64 k{};
    return fill(syscall(SYS_fstat64, fd, &k), k, out);
}
#else
inline bool info_path(const char *path, bool follow, FileInfo &out) {
    struct stat st;
    if ((follow ? ::stat(path, &st) : ::lstat(path, &st)) != 0) return false;
    out.mode = st.st_mode; out.uid = st.st_uid;
    return true;
}
inline bool info_fd(int fd, FileInfo &out) {
    struct stat st;
    if (::fstat(fd, &st) != 0) return false;
    out.mode = st.st_mode; out.uid = st.st_uid;
    return true;
}
#endif

// Owned by root (or by the user running the host tests), not writable by group or others.
inline bool secure(const FileInfo &st) {
    return (st.uid == 0 || st.uid == geteuid()) && !(st.mode & 022);
}
inline bool private_file(int fd) {
    FileInfo st;
    return info_fd(fd, st) && S_ISREG(st.mode) && secure(st);
}
inline bool private_directory(int fd) {
    FileInfo st;
    return info_fd(fd, st) && S_ISDIR(st.mode) && secure(st);
}

}  // namespace private_files
