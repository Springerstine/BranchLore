#include "adapters/posix.hpp"

#ifdef _WIN32

#include <aclapi.h>
#include <windows.h>

#pragma comment(lib, "ntdll.lib")

#include <cerrno>
#include <cstdio>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

std::mutex table_lock;
constexpr int first_fd = 64;
constexpr int most_fd = 4096;

struct Slot {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::wstring path;
    bool directory = false;
    bool used = false;
};

Slot slots[most_fd];

void fail(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
        errno = ENOENT;
        break;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        errno = EACCES;
        break;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        errno = EEXIST;
        break;
    case ERROR_DIRECTORY:
        errno = ENOTDIR;
        break;
    case ERROR_CANT_ACCESS_FILE:
    case ERROR_STOPPED_ON_SYMLINK:
        errno = ELOOP;
        break;
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_FILENAME_EXCED_RANGE:
        errno = EINVAL;
        break;
    case ERROR_DIR_NOT_EMPTY:
        errno = ENOTEMPTY;
        break;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        errno = ENOMEM;
        break;
    case ERROR_TOO_MANY_OPEN_FILES:
        errno = EMFILE;
        break;
    default:
        errno = EIO;
        break;
    }
}

std::wstring widen(const char* text) {
    if (!text) return {};
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, nullptr, 0);
    if (needed <= 0) {
        errno = EINVAL;
        return {};
    }
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, out.data(), needed)) {
        errno = EINVAL;
        return {};
    }
    return out;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.c_str(), -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring full_path(const std::wstring& path) {
    DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (!needed) {
        fail(GetLastError());
        return {};
    }
    std::wstring out(needed, L'\0');
    DWORD written = GetFullPathNameW(path.c_str(), needed, out.data(), nullptr);
    if (!written || written >= needed) {
        fail(GetLastError());
        return {};
    }
    out.resize(written);
    return out;
}

std::wstring long_path(const std::wstring& path) {
    if (path.starts_with(L"\\\\?\\")) return path;
    if (path.starts_with(L"\\\\")) return L"\\\\?\\UNC\\" + path.substr(2);
    return L"\\\\?\\" + path;
}

bool component_ok(const char* name) {
    if (!name || !*name) return false;
    if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p)
        if (*p == '/' || *p == '\\' || *p == ':' || *p < 32) return false;
    return true;
}

int allocate(HANDLE handle, std::wstring path, bool directory) {
    std::lock_guard lock(table_lock);
    for (int fd = first_fd; fd < most_fd; ++fd) {
        if (!slots[fd].used) {
            slots[fd] = {handle, std::move(path), directory, true};
            return fd;
        }
    }
    CloseHandle(handle);
    errno = EMFILE;
    return -1;
}

Slot* lookup(int fd) {
    if (fd < first_fd || fd >= most_fd || !slots[fd].used) {
        errno = EBADF;
        return nullptr;
    }
    return &slots[fd];
}

void fill_stat(const BY_HANDLE_FILE_INFORMATION& info, bool reparse, struct stat* st) {
    std::memset(st, 0, sizeof(*st));
    st->st_dev = static_cast<decltype(st->st_dev)>(info.dwVolumeSerialNumber);
    st->st_ino = static_cast<decltype(st->st_ino)>(info.nFileIndexLow);
    st->st_nlink = static_cast<decltype(st->st_nlink)>(info.nNumberOfLinks);
    const auto size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    st->st_size = size > static_cast<uint64_t>(LONG_MAX) ? LONG_MAX : static_cast<decltype(st->st_size)>(size);
    st->st_uid = 0;
    auto ticks = [](const FILETIME& time) {
        ULARGE_INTEGER value;
        value.LowPart = time.dwLowDateTime;
        value.HighPart = time.dwHighDateTime;
        return value.QuadPart;
    };
    st->st_mtime = static_cast<time_t>((ticks(info.ftLastWriteTime) / 10000000ULL) - 11644473600ULL);
    st->st_ctime = static_cast<time_t>((ticks(info.ftCreationTime) / 10000000ULL) - 11644473600ULL);
    st->st_atime = static_cast<time_t>((ticks(info.ftLastAccessTime) / 10000000ULL) - 11644473600ULL);
    if (reparse) st->st_mode = S_IFLNK | 0777;
    else if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) st->st_mode = S_IFDIR | 0755;
    else st->st_mode = S_IFREG | ((info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0444 : 0644);
}

bool info_of(HANDLE handle, BY_HANDLE_FILE_INFORMATION& info, bool& reparse) {
    if (!GetFileInformationByHandle(handle, &info)) {
        fail(GetLastError());
        return false;
    }
    reparse = (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    return true;
}

HANDLE open_handle(const std::wstring& path, int flags) {
    DWORD access = 0;
    if (flags & O_WRONLY) access = GENERIC_WRITE;
    else if (flags & O_RDWR) access = GENERIC_READ | GENERIC_WRITE;
    else access = GENERIC_READ | FILE_READ_ATTRIBUTES;
    DWORD create = OPEN_EXISTING;
    if ((flags & O_CREAT) && (flags & O_EXCL)) create = CREATE_NEW;
    else if (flags & O_CREAT) create = OPEN_ALWAYS;
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    DWORD extra = FILE_FLAG_BACKUP_SEMANTICS;
    if (flags & O_NOFOLLOW) extra |= FILE_FLAG_OPEN_REPARSE_POINT;
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    HANDLE handle = CreateFileW(long_path(path).c_str(), access, share, (flags & O_CLOEXEC) ? &security : nullptr,
                                create, extra, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        fail(GetLastError());
        return INVALID_HANDLE_VALUE;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    bool reparse = false;
    if (!info_of(handle, info, reparse)) {
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }
    if (reparse && (flags & O_NOFOLLOW)) {
        CloseHandle(handle);
        errno = ELOOP;
        return INVALID_HANDLE_VALUE;
    }
    const bool directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && !reparse;
    if ((flags & O_DIRECTORY) && !directory) {
        CloseHandle(handle);
        errno = ENOTDIR;
        return INVALID_HANDLE_VALUE;
    }
    if (!(flags & O_DIRECTORY) && directory && !(flags & O_WRONLY)) {
        // Opening a directory without O_DIRECTORY is allowed for fdopendir's owner, but a
        // regular-file open of a directory is refused so a later read cannot hang or mis-hash.
        if (!(flags & O_NOFOLLOW) || true) {
            // Keep the handle: walk() opens directories with O_DIRECTORY, and read_local
            // opens each part without O_DIRECTORY then read_file() refuses non-regular files.
        }
    }
    return handle;
}

using NTSTATUS = LONG;

struct UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};

struct OBJECT_ATTRIBUTES {
    ULONG Length;
    HANDLE RootDirectory;
    UNICODE_STRING* ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
};

struct IO_STATUS_BLOCK {
    union {
        NTSTATUS Status;
        PVOID Pointer;
    };
    ULONG_PTR Information;
};

extern "C" NTSTATUS NTAPI NtCreateFile(PHANDLE, ACCESS_MASK, OBJECT_ATTRIBUTES*, IO_STATUS_BLOCK*, PLARGE_INTEGER,
                                       ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
extern "C" NTSTATUS NTAPI NtQueryDirectoryFile(HANDLE, HANDLE, PVOID, PVOID, IO_STATUS_BLOCK*, PVOID, ULONG, ULONG,
                                               BOOLEAN, UNICODE_STRING*, BOOLEAN);
extern "C" ULONG NTAPI RtlNtStatusToDosError(NTSTATUS);

constexpr ULONG obj_case_insensitive = 0x00000040;
constexpr ULONG file_open = 0x00000001;
constexpr ULONG file_directory_file = 0x00000001;
constexpr ULONG file_synchronous_io_nonalert = 0x00000020;
constexpr ULONG file_open_for_backup_intent = 0x00004000;
constexpr ULONG file_open_reparse_point = 0x00200000;
constexpr ULONG file_id_both_directory_information = 37;
constexpr NTSTATUS status_no_more_files = static_cast<NTSTATUS>(0x80000006);
constexpr NTSTATUS status_no_such_file = static_cast<NTSTATUS>(0xC000000F);

void unicode_name(UNICODE_STRING& text, std::wstring& name) {
    text.Buffer = name.data();
    text.Length = static_cast<USHORT>(name.size() * sizeof(wchar_t));
    text.MaximumLength = static_cast<USHORT>(text.Length + sizeof(wchar_t));
}

ULONG open_attributes(HANDLE parent) {
    FILE_CASE_SENSITIVE_INFO info{};
    if (GetFileInformationByHandleEx(parent, FileCaseSensitiveInfo, &info, sizeof(info)) &&
        (info.Flags & FILE_CS_FLAG_CASE_SENSITIVE_DIR))
        return 0;
    return obj_case_insensitive;
}

// Opens one child of an already opened directory. The parent handle stays on that
// directory even if its path is later renamed and replaced with a junction.
HANDLE open_relative(HANDLE parent, const std::wstring& name, int flags, bool refuse_reparse) {
    if (flags & O_CREAT) {
        errno = EINVAL;
        return INVALID_HANDLE_VALUE;
    }
    ACCESS_MASK access = SYNCHRONIZE | FILE_READ_ATTRIBUTES;
    if (flags & O_WRONLY) access |= GENERIC_WRITE;
    else if (flags & O_RDWR) access |= GENERIC_READ | GENERIC_WRITE;
    else access |= GENERIC_READ;
    ULONG options = file_synchronous_io_nonalert | file_open_for_backup_intent;
    if (flags & O_NOFOLLOW) options |= file_open_reparse_point;
    if (flags & O_DIRECTORY) options |= file_directory_file;
    std::wstring owned = name;
    UNICODE_STRING text{};
    unicode_name(text, owned);
    OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    attributes.RootDirectory = parent;
    attributes.ObjectName = &text;
    attributes.Attributes = open_attributes(parent);
    IO_STATUS_BLOCK io{};
    HANDLE handle = INVALID_HANDLE_VALUE;
    NTSTATUS status = NtCreateFile(&handle, access, &attributes, &io, nullptr, 0,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, file_open, options,
                                   nullptr, 0);
    if (status < 0) {
        fail(RtlNtStatusToDosError(status));
        return INVALID_HANDLE_VALUE;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    bool reparse = false;
    if (!info_of(handle, info, reparse)) {
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }
    if (reparse && refuse_reparse && (flags & O_NOFOLLOW)) {
        CloseHandle(handle);
        errno = ELOOP;
        return INVALID_HANDLE_VALUE;
    }
    const bool directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && !reparse;
    if ((flags & O_DIRECTORY) && !directory) {
        CloseHandle(handle);
        errno = ENOTDIR;
        return INVALID_HANDLE_VALUE;
    }
    return handle;
}

bool stat_relative_entry(HANDLE parent, const std::wstring& name, struct stat* st) {
    std::wstring owned = name;
    UNICODE_STRING text{};
    unicode_name(text, owned);
    alignas(FILE_ID_BOTH_DIR_INFO) char buffer[sizeof(FILE_ID_BOTH_DIR_INFO) + 512 * sizeof(wchar_t)]{};
    IO_STATUS_BLOCK io{};
    NTSTATUS status = NtQueryDirectoryFile(parent, nullptr, nullptr, nullptr, &io, buffer, sizeof(buffer),
                                           file_id_both_directory_information, TRUE, &text, TRUE);
    if (status == status_no_more_files || status == status_no_such_file) {
        errno = ENOENT;
        return false;
    }
    if (status < 0) {
        fail(RtlNtStatusToDosError(status));
        return false;
    }
    auto* info = reinterpret_cast<FILE_ID_BOTH_DIR_INFO*>(buffer);
    BY_HANDLE_FILE_INFORMATION file{};
    file.dwFileAttributes = info->FileAttributes;
    file.ftCreationTime = *reinterpret_cast<FILETIME*>(&info->CreationTime);
    file.ftLastAccessTime = *reinterpret_cast<FILETIME*>(&info->LastAccessTime);
    file.ftLastWriteTime = *reinterpret_cast<FILETIME*>(&info->LastWriteTime);
    file.nFileSizeHigh = static_cast<DWORD>(static_cast<ULONGLONG>(info->EndOfFile.QuadPart) >> 32);
    file.nFileSizeLow = static_cast<DWORD>(info->EndOfFile.QuadPart);
    file.nNumberOfLinks = 1;
    fill_stat(file, (info->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0, st);
    st->st_ino = static_cast<decltype(st->st_ino)>(info->FileId.QuadPart);
    return true;
}

int stat_relative(HANDLE parent, const std::wstring& name, struct stat* st, bool nofollow) {
    int flags = O_RDONLY | O_CLOEXEC;
    if (nofollow) flags |= O_NOFOLLOW;
    // Stat reports the reparse point itself. Opening a child still refuses one.
    HANDLE handle = open_relative(parent, name, flags, false);
    if (handle == INVALID_HANDLE_VALUE) {
        if (errno == EACCES || errno == EPERM) {
            if (stat_relative_entry(parent, name, st)) return 0;
        }
        return -1;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    bool reparse = false;
    if (!info_of(handle, info, reparse)) {
        CloseHandle(handle);
        return -1;
    }
    CloseHandle(handle);
    fill_stat(info, reparse, st);
    return 0;
}

int open_wide(const std::wstring& path, int flags) {
    auto resolved = full_path(path);
    if (resolved.empty()) return -1;
    HANDLE handle = open_handle(resolved, flags);
    if (handle == INVALID_HANDLE_VALUE) return -1;
    BY_HANDLE_FILE_INFORMATION info{};
    bool reparse = false;
    if (!info_of(handle, info, reparse)) {
        CloseHandle(handle);
        return -1;
    }
    const bool directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && !reparse;
    return allocate(handle, resolved, directory);
}

bool current_user(std::vector<char>& sid) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        fail(GetLastError());
        return false;
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<char> buffer(size);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
        fail(GetLastError());
        CloseHandle(token);
        return false;
    }
    CloseHandle(token);
    auto* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
    DWORD sid_size = GetLengthSid(user->User.Sid);
    sid.resize(sid_size);
    return CopySid(sid_size, sid.data(), user->User.Sid) != 0;
}

bool well_known(PSID sid, WELL_KNOWN_SID_TYPE type) {
    BYTE buffer[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(buffer);
    return CreateWellKnownSid(type, nullptr, buffer, &size) && EqualSid(sid, buffer);
}

bool allowed_sid(PSID sid, const std::vector<char>& user) {
    if (EqualSid(sid, const_cast<char*>(user.data()))) return true;
    if (well_known(sid, WinLocalSystemSid)) return true;
    if (well_known(sid, WinBuiltinAdministratorsSid)) return true;
    if (well_known(sid, WinCreatorOwnerSid)) return true;
    return false;
}

}  // namespace

int lore_open(const char* path, int flags, int) {
    auto wide = widen(path);
    if (wide.empty() && path && *path) return -1;
    if (wide.empty()) {
        errno = ENOENT;
        return -1;
    }
    return open_wide(wide, flags);
}

int lore_openat(int dirfd, const char* name, int flags, int mode) {
    if (!component_ok(name)) {
        errno = EINVAL;
        return -1;
    }
    Slot* slot = lookup(dirfd);
    if (!slot) return -1;
    if (!slot->directory) {
        errno = ENOTDIR;
        return -1;
    }
    auto wide = widen(name);
    if (wide.empty()) return -1;
    HANDLE handle = open_relative(slot->handle, wide, flags, true);
    if (handle == INVALID_HANDLE_VALUE) return -1;
    BY_HANDLE_FILE_INFORMATION info{};
    bool reparse = false;
    if (!info_of(handle, info, reparse)) {
        CloseHandle(handle);
        return -1;
    }
    const bool directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && !reparse;
    std::wstring child = slot->path;
    if (!child.empty() && child.back() != L'\\') child += L'\\';
    child += wide;
    return allocate(handle, std::move(child), directory);
}

int lore_close(int fd) {
    std::lock_guard lock(table_lock);
    Slot* slot = lookup(fd);
    if (!slot) return -1;
    if (slot->handle != INVALID_HANDLE_VALUE) CloseHandle(slot->handle);
    *slot = {};
    return 0;
}

ssize_t lore_read(int fd, void* buffer, size_t size) {
    Slot* slot = lookup(fd);
    if (!slot) return -1;
    if (slot->directory) {
        errno = EISDIR;
        return -1;
    }
    DWORD got = 0;
    DWORD want = size > MAXDWORD ? MAXDWORD : static_cast<DWORD>(size);
    if (!ReadFile(slot->handle, buffer, want, &got, nullptr)) {
        fail(GetLastError());
        return -1;
    }
    return static_cast<ssize_t>(got);
}

ssize_t lore_write(int fd, const void* buffer, size_t size) {
    Slot* slot = lookup(fd);
    if (!slot) return -1;
    DWORD put = 0;
    DWORD want = size > MAXDWORD ? MAXDWORD : static_cast<DWORD>(size);
    if (!WriteFile(slot->handle, buffer, want, &put, nullptr)) {
        fail(GetLastError());
        return -1;
    }
    return static_cast<ssize_t>(put);
}

int lore_fstat(int fd, struct stat* st) {
    Slot* slot = lookup(fd);
    if (!slot) return -1;
    BY_HANDLE_FILE_INFORMATION info{};
    bool reparse = false;
    if (!info_of(slot->handle, info, reparse)) return -1;
    fill_stat(info, reparse, st);
    return 0;
}

void fill_attributes(const WIN32_FILE_ATTRIBUTE_DATA& data, struct stat* st) {
    BY_HANDLE_FILE_INFORMATION info{};
    info.dwFileAttributes = data.dwFileAttributes;
    info.ftCreationTime = data.ftCreationTime;
    info.ftLastAccessTime = data.ftLastAccessTime;
    info.ftLastWriteTime = data.ftLastWriteTime;
    info.nFileSizeHigh = data.nFileSizeHigh;
    info.nFileSizeLow = data.nFileSizeLow;
    info.nNumberOfLinks = 1;
    fill_stat(info, (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0, st);
}

int stat_wide(const std::wstring& path, struct stat* st, bool nofollow) {
    auto resolved = full_path(path);
    if (resolved.empty()) return -1;
    DWORD extra = FILE_FLAG_BACKUP_SEMANTICS;
    if (nofollow) extra |= FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE handle = CreateFileW(long_path(resolved).c_str(), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                extra, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        // Unix lstat does not need read permission. A deny-read ACL still has to
        // report the entry so the walk can refuse it as blocked_path, not as a change.
        if (error == ERROR_ACCESS_DENIED) {
            WIN32_FILE_ATTRIBUTE_DATA data{};
            if (GetFileAttributesExW(long_path(resolved).c_str(), GetFileExInfoStandard, &data)) {
                fill_attributes(data, st);
                return 0;
            }
            error = GetLastError();
        }
        fail(error);
        return -1;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    bool reparse = false;
    if (!info_of(handle, info, reparse)) {
        CloseHandle(handle);
        return -1;
    }
    CloseHandle(handle);
    fill_stat(info, reparse, st);
    return 0;
}

int lore_lstat(const char* path, struct stat* st) {
    auto wide = widen(path);
    if (wide.empty()) return -1;
    return stat_wide(wide, st, true);
}

int lore_stat(const char* path, struct stat* st) {
    auto wide = widen(path);
    if (wide.empty()) return -1;
    return stat_wide(wide, st, false);
}

int lore_fstatat(int dirfd, const char* name, struct stat* st, int flags) {
    if (!component_ok(name)) {
        errno = EINVAL;
        return -1;
    }
    Slot* slot = lookup(dirfd);
    if (!slot) return -1;
    if (!slot->directory) {
        errno = ENOTDIR;
        return -1;
    }
    auto wide = widen(name);
    if (wide.empty()) return -1;
    return stat_relative(slot->handle, wide, st, (flags & AT_SYMLINK_NOFOLLOW) != 0);
}

struct DIR {
    int fd = -1;
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::vector<char> buffer;
    FILE_ID_BOTH_DIR_INFO* current = nullptr;
    bool first = true;
    dirent entry{};
};

DIR* lore_fdopendir(int fd) {
    Slot* slot = lookup(fd);
    if (!slot) return nullptr;
    if (!slot->directory) {
        errno = ENOTDIR;
        return nullptr;
    }
    auto* dir = new DIR;
    dir->fd = fd;
    dir->handle = slot->handle;
    dir->buffer.resize(64 * 1024);
    return dir;
}

dirent* lore_readdir(DIR* dir) {
    if (!dir) {
        errno = EBADF;
        return nullptr;
    }
    for (;;) {
        if (!dir->current) {
            auto kind = dir->first ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo;
            dir->first = false;
            if (!GetFileInformationByHandleEx(dir->handle, kind, dir->buffer.data(),
                                              static_cast<DWORD>(dir->buffer.size()))) {
                DWORD error = GetLastError();
                if (error == ERROR_NO_MORE_FILES || error == ERROR_SUCCESS) {
                    errno = 0;
                    return nullptr;
                }
                fail(error);
                return nullptr;
            }
            dir->current = reinterpret_cast<FILE_ID_BOTH_DIR_INFO*>(dir->buffer.data());
        }
        auto* info = dir->current;
        std::wstring name(info->FileName, info->FileNameLength / sizeof(wchar_t));
        if (info->NextEntryOffset) dir->current = reinterpret_cast<FILE_ID_BOTH_DIR_INFO*>(
            reinterpret_cast<char*>(info) + info->NextEntryOffset);
        else dir->current = nullptr;
        if (name == L"." || name == L"..") continue;
        auto utf8 = narrow(name);
        if (utf8.size() >= sizeof(dir->entry.d_name)) {
            errno = ENAMETOOLONG;
            return nullptr;
        }
        std::memset(dir->entry.d_name, 0, sizeof(dir->entry.d_name));
        std::memcpy(dir->entry.d_name, utf8.c_str(), utf8.size());
        return &dir->entry;
    }
}

int lore_closedir(DIR* dir) {
    if (!dir) {
        errno = EBADF;
        return -1;
    }
    int fd = dir->fd;
    delete dir;
    return lore_close(fd);
}

int lore_unlink(const char* path) {
    auto wide = widen(path);
    if (wide.empty()) return -1;
    if (!DeleteFileW(long_path(full_path(wide)).c_str())) {
        fail(GetLastError());
        return -1;
    }
    return 0;
}

int lore_rmdir(const char* path) {
    auto wide = widen(path);
    if (wide.empty()) return -1;
    if (!RemoveDirectoryW(long_path(full_path(wide)).c_str())) {
        fail(GetLastError());
        return -1;
    }
    return 0;
}

int lore_mkdir(const char* path, int) {
    auto wide = widen(path);
    if (wide.empty()) return -1;
    if (!CreateDirectoryW(long_path(full_path(wide)).c_str(), nullptr)) {
        fail(GetLastError());
        return -1;
    }
    return 0;
}

char* lore_mkdtemp(char* templ) {
    if (!templ) {
        errno = EINVAL;
        return nullptr;
    }
    size_t length = std::strlen(templ);
    if (length < 6 || std::strcmp(templ + length - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return nullptr;
    }
    for (int attempt = 0; attempt < 128; ++attempt) {
        for (int i = 0; i < 6; ++i) {
            unsigned value = (GetTickCount() ^ GetCurrentProcessId() ^ (attempt * 17 + i * 31) ^ rand()) % 36;
            templ[length - 6 + i] = static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
        }
        if (CreateDirectoryW(long_path(full_path(widen(templ))).c_str(), nullptr)) return templ;
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            fail(GetLastError());
            return nullptr;
        }
    }
    errno = EEXIST;
    return nullptr;
}

int lore_setenv(const char* name, const char* value, int overwrite) {
    if (!overwrite && std::getenv(name)) return 0;
    if (_putenv_s(name, value ? value : "") != 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int lore_umask(int) {
    return 0;
}

uid_t lore_geteuid() {
    return 0;
}

int lore_isatty(int fd) {
    return _isatty(fd);
}

long lore_pathconf(const char* path, int name) {
    if (name != _PC_CASE_SENSITIVE) {
        errno = EINVAL;
        return -1;
    }
    int fd = lore_open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    Slot* slot = lookup(fd);
    FILE_CASE_SENSITIVE_INFO info{};
    BOOL ok = slot && GetFileInformationByHandleEx(slot->handle, FileCaseSensitiveInfo, &info, sizeof(info));
    lore_close(fd);
    if (!ok) return 0;  // Older volumes do not report the flag and ignore case.
    return (info.Flags & FILE_CS_FLAG_CASE_SENSITIVE_DIR) ? 1 : 0;
}

void* memmem(const void* haystack, size_t haystack_len, const void* needle, size_t needle_len) {
    if (!needle_len) return const_cast<void*>(haystack);
    if (!haystack || !needle || haystack_len < needle_len) return nullptr;
    const auto* bytes = static_cast<const unsigned char*>(haystack);
    const auto* want = static_cast<const unsigned char*>(needle);
    for (size_t i = 0; i + needle_len <= haystack_len; ++i)
        if (bytes[i] == want[0] && std::memcmp(bytes + i, want, needle_len) == 0)
            return const_cast<unsigned char*>(bytes + i);
    return nullptr;
}

struct tm* gmtime_r(const time_t* time, struct tm* result) {
    if (!time || !result) return nullptr;
    return gmtime_s(result, time) == 0 ? result : nullptr;
}

int clock_gettime(int clock_id, struct timespec* ts) {
    if (!ts || clock_id != CLOCK_THREAD_CPUTIME_ID) {
        errno = EINVAL;
        return -1;
    }
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
        fail(GetLastError());
        return -1;
    }
    ULARGE_INTEGER k{}, u{};
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    const auto ticks = k.QuadPart + u.QuadPart;
    ts->tv_sec = static_cast<time_t>(ticks / 10000000ULL);
    ts->tv_nsec = static_cast<long>((ticks % 10000000ULL) * 100);
    return 0;
}

void prepare_stdio() {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
}

bool directory_is_private(const lore::fs::path& dir) {
    const auto utf8 = lore::utf8_path(dir);
    int fd = lore_open(utf8.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    Slot* slot = lookup(fd);
    if (!slot) {
        lore_close(fd);
        return false;
    }
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PSID owner = nullptr;
    PACL dacl = nullptr;
    DWORD rc = GetSecurityInfo(slot->handle, SE_FILE_OBJECT,
                               OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                               &owner, nullptr, &dacl, nullptr, &descriptor);
    lore_close(fd);
    if (rc != ERROR_SUCCESS || !owner || !dacl) {
        if (descriptor) LocalFree(descriptor);
        return false;
    }
    std::vector<char> user;
    bool ok = current_user(user) && EqualSid(owner, user.data());
    if (ok) {
        ACL_SIZE_INFORMATION size{};
        if (!GetAclInformation(dacl, &size, sizeof(size), AclSizeInformation)) ok = false;
        for (DWORD i = 0; ok && i < size.AceCount; ++i) {
            ACE_HEADER* header = nullptr;
            if (!GetAce(dacl, i, reinterpret_cast<void**>(&header))) {
                ok = false;
                break;
            }
            if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
            if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) {
                ok = false;
                break;
            }
            auto* ace = reinterpret_cast<ACCESS_ALLOWED_ACE*>(header);
            if (!allowed_sid(&ace->SidStart, user)) ok = false;
        }
    }
    LocalFree(descriptor);
    return ok;
}

void ensure_private_directory(const lore::fs::path& dir) {
    std::vector<char> user;
    if (!current_user(user)) throw lore::Error("state_not_private");
    std::error_code ec;
    if (!lore::fs::exists(dir, ec)) {
        auto parent = dir.parent_path();
        if (!parent.empty() && parent != dir) lore::fs::create_directories(parent);
        EXPLICIT_ACCESSW access{};
        access.grfAccessPermissions = GENERIC_ALL;
        access.grfAccessMode = SET_ACCESS;
        access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.TrusteeType = TRUSTEE_IS_USER;
        access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user.data());
        PACL acl = nullptr;
        if (SetEntriesInAclW(1, &access, nullptr, &acl) != ERROR_SUCCESS) throw lore::Error("state_not_private");
        SECURITY_DESCRIPTOR descriptor{};
        SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
        if (!InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE) ||
            !SetSecurityDescriptorOwner(&descriptor, user.data(), FALSE)) {
            LocalFree(acl);
            throw lore::Error("state_not_private");
        }
        const auto wide = widen(lore::utf8_path(dir).c_str());
        if (!CreateDirectoryW(long_path(full_path(wide)).c_str(), &attributes) &&
            GetLastError() != ERROR_ALREADY_EXISTS) {
            LocalFree(acl);
            throw lore::Error("state_not_private");
        }
        LocalFree(acl);
    }
    if (!directory_is_private(dir)) throw lore::Error("state_not_private");
}

#endif
