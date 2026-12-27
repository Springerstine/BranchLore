#pragma once

// POSIX names used by the snapshot, Git and CLI adapters. On Windows these are
// implemented in posix.cpp with HANDLE-backed descriptors. Linux and macOS keep
// the system headers. Call sites use the lore_* names so MSVC CRT macros and
// C++ methods named open, close, read or write stay intact.

#include "core/project.hpp"

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <cstdint>
#include <ctime>
#include <string>

#ifdef open
#undef open
#endif
#ifdef close
#undef close
#endif
#ifdef read
#undef read
#endif
#ifdef write
#undef write
#endif
#ifdef unlink
#undef unlink
#endif
#ifdef rmdir
#undef rmdir
#endif
#ifdef mkdir
#undef mkdir
#endif
#ifdef stat
#undef stat
#endif
#ifdef lstat
#undef lstat
#endif
#ifdef fstat
#undef fstat
#endif

#ifndef S_IFMT
#define S_IFMT 0xF000
#endif
#ifndef S_IFDIR
#define S_IFDIR 0x4000
#endif
#ifndef S_IFREG
#define S_IFREG 0x8000
#endif
#ifndef S_IFLNK
#define S_IFLNK 0xA000
#endif
#ifndef S_ISLNK
#define S_ISLNK(mode) (((mode) & S_IFMT) == S_IFLNK)
#endif
#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#endif
#ifndef S_ISREG
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 0x40000
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0x80000
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0x100000
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x200000
#endif

#ifndef AT_SYMLINK_NOFOLLOW
#define AT_SYMLINK_NOFOLLOW 0x100
#endif
#ifndef AT_FDCWD
#define AT_FDCWD -100
#endif

#ifndef _PC_CASE_SENSITIVE
#define _PC_CASE_SENSITIVE 1
#endif

#ifndef _SSIZE_T_DEFINED
using ssize_t = std::intptr_t;
#endif
#ifndef _UID_T_
using uid_t = unsigned;
#endif

struct dirent {
    char d_name[260 * 4];
};

struct DIR;

int lore_open(const char* path, int flags, int mode = 0);
int lore_openat(int dirfd, const char* name, int flags, int mode = 0);
int lore_close(int fd);
ssize_t lore_read(int fd, void* buffer, size_t size);
ssize_t lore_write(int fd, const void* buffer, size_t size);
int lore_fstat(int fd, struct stat* st);
int lore_lstat(const char* path, struct stat* st);
int lore_stat(const char* path, struct stat* st);
int lore_fstatat(int dirfd, const char* name, struct stat* st, int flags);
DIR* lore_fdopendir(int fd);
dirent* lore_readdir(DIR* dir);
int lore_closedir(DIR* dir);
int lore_unlink(const char* path);
int lore_rmdir(const char* path);
char* lore_mkdtemp(char* templ);
int lore_setenv(const char* name, const char* value, int overwrite);
int lore_umask(int mask);
uid_t lore_geteuid();
int lore_isatty(int fd);
long lore_pathconf(const char* path, int name);
int lore_mkdir(const char* path, int mode);

void* memmem(const void* haystack, size_t haystack_len, const void* needle, size_t needle_len);
struct tm* gmtime_r(const time_t* time, struct tm* result);
#ifndef CLOCK_THREAD_CPUTIME_ID
#define CLOCK_THREAD_CPUTIME_ID 3
#endif
int clock_gettime(int clock_id, struct timespec* ts);

#ifndef STDIN_FILENO
#define STDIN_FILENO 0
#endif
#ifndef STDOUT_FILENO
#define STDOUT_FILENO 1
#endif
#ifndef STDERR_FILENO
#define STDERR_FILENO 2
#endif

// Create `dir` if needed, then refuse unless it is a real directory owned by this
// user and not accessible to other users. Junctions and symlinks are refused.
void ensure_private_directory(const lore::fs::path& dir);
// True when the DACL grants no access to anyone other than the owner, SYSTEM and Administrators.
bool directory_is_private(const lore::fs::path& dir);
void prepare_stdio();

#else

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

inline int lore_open(const char* path, int flags, int mode = 0) { return ::open(path, flags, mode); }
inline int lore_openat(int dirfd, const char* name, int flags, int mode = 0) {
    return ::openat(dirfd, name, flags, mode);
}
inline int lore_close(int fd) { return ::close(fd); }
inline ssize_t lore_read(int fd, void* buffer, size_t size) { return ::read(fd, buffer, size); }
inline ssize_t lore_write(int fd, const void* buffer, size_t size) { return ::write(fd, buffer, size); }
inline int lore_fstat(int fd, struct stat* st) { return ::fstat(fd, st); }
inline int lore_lstat(const char* path, struct stat* st) { return ::lstat(path, st); }
inline int lore_stat(const char* path, struct stat* st) { return ::stat(path, st); }
inline int lore_fstatat(int dirfd, const char* name, struct stat* st, int flags) {
    return ::fstatat(dirfd, name, st, flags);
}
inline DIR* lore_fdopendir(int fd) { return ::fdopendir(fd); }
inline dirent* lore_readdir(DIR* dir) { return ::readdir(dir); }
inline int lore_closedir(DIR* dir) { return ::closedir(dir); }
inline int lore_unlink(const char* path) { return ::unlink(path); }
inline int lore_rmdir(const char* path) { return ::rmdir(path); }
inline char* lore_mkdtemp(char* templ) { return ::mkdtemp(templ); }
inline int lore_setenv(const char* name, const char* value, int overwrite) {
    return ::setenv(name, value, overwrite);
}
inline int lore_umask(int mask) { return ::umask(static_cast<mode_t>(mask)); }
inline uid_t lore_geteuid() { return ::geteuid(); }
inline int lore_isatty(int fd) { return ::isatty(fd); }
inline long lore_pathconf(const char* path, int name) { return ::pathconf(path, name); }
inline int lore_mkdir(const char* path, int mode) { return ::mkdir(path, static_cast<mode_t>(mode)); }

inline void ensure_private_directory(const lore::fs::path& dir) {
    lore::fs::create_directories(dir);
    struct stat st{};
    if (lore_lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != lore_geteuid() || (st.st_mode & 077))
        throw lore::Error("state_not_private");
}
inline bool directory_is_private(const lore::fs::path& dir) {
    struct stat st{};
    return lore_lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == lore_geteuid() &&
           (st.st_mode & 077) == 0;
}
inline void prepare_stdio() {}

#endif
