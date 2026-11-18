// Private POSIX-only implementation shared by the Linux/macOS translation
// units. System-specific sync, allocation, boot, entropy and publish hooks are
// supplied by those files. No Win32 APIs or conditional compilation live here.
#include <gyldan/files/detail/native.h>
#include <map>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace gyldan::files::detail {
struct IdentityState {
    std::atomic<unsigned> maps{0};
};

struct LockRecord {
    int descriptor = -1;
    LockRecord *next = nullptr;
};

namespace {
[[noreturn]] void native_error(IoFault op, const std::filesystem::path &path, int code = errno) {
    throw IoError(op, std::error_code(code, std::generic_category()), native_subject(op, path));
}

off_t offset(std::uint64_t n) {
    if (n > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) {
        throw base::InvalidArgument(base::ArgumentFault::result_does_not_fit);
    }
    return static_cast<off_t>(n);
}

std::mutex identity_mutex;
std::map<PhysicalFile, std::weak_ptr<IdentityState>> identities;

std::shared_ptr<IdentityState> identity_state(PhysicalFile id) {
    std::lock_guard guard(identity_mutex);
    auto &entry = identities[id];
    auto result = entry.lock();
    if (!result) {
        result = std::make_shared<IdentityState>();
        entry = result;
    }
    return result;
}

PhysicalFile identify(int fd, const std::filesystem::path &path) {
    struct stat stat{};
    if (::fstat(fd, &stat) != 0) {
        native_error(IoFault::physical, path);
    }
    return IdentityAccess::physical(
        {1, static_cast<std::uint64_t>(stat.st_dev), static_cast<std::uint64_t>(stat.st_ino), 0});
}

pthread_mutex_t fork_mutex = PTHREAD_MUTEX_INITIALIZER;
LockRecord *locks = nullptr;

void before_fork() {
    identity_mutex.lock();
    ::pthread_mutex_lock(&fork_mutex);
}

void parent_fork() {
    ::pthread_mutex_unlock(&fork_mutex);
    identity_mutex.unlock();
}

void child_fork() {
    for (auto *item = locks; item != nullptr; item = item->next) {
        if (item->descriptor >= 0) {
            ::close(item->descriptor);
            item->descriptor = -1;
        }
    }
    ::pthread_mutex_unlock(&fork_mutex);
    identity_mutex.unlock();
}

void prepare_process() {
    static const bool registered = [] {
        const int code = ::pthread_atfork(before_fork, parent_fork, child_fork);
        if (code != 0) {
            throw IoError(IoFault::process_tracking, std::error_code(code, std::generic_category()),
                          IoSubject::system(SystemResource::process_identity));
        }
        return true;
    }();
    (void)registered;
}
} // namespace

IdentityPruning NativeOperations::prune_expired_identities() {
    const std::lock_guard guard(identity_mutex);
    return std::erase_if(identities, [](const auto &entry) { return entry.second.expired(); }) == 0
               ? IdentityPruning::unchanged
               : IdentityPruning::pruned;
}

struct NativeFile {
    int descriptor = -1;
    std::filesystem::path path;
    std::shared_ptr<IdentityState> identity;

    ~NativeFile() {
        if (descriptor >= 0) {
            ::close(descriptor);
        }
    }
};

struct NativeFolder {
    int descriptor = -1;
    std::filesystem::path path;

    ~NativeFolder() {
        if (descriptor >= 0) {
            ::close(descriptor);
        }
    }
};

struct NativeLock {
    LockRecord record;
    std::filesystem::path path;

    ~NativeLock() {
        ::pthread_mutex_lock(&fork_mutex);
        auto **item = &locks;
        while (*item != nullptr && *item != &record) {
            item = &(*item)->next;
        }
        if (*item != nullptr) {
            *item = record.next;
        }
        if (record.descriptor >= 0) {
            ::close(record.descriptor);
        }
        ::pthread_mutex_unlock(&fork_mutex);
    }
};

ProcessIdentity NativeOperations::process() {
    prepare_process();
    return IdentityAccess::process({1, static_cast<std::uint64_t>(::getpid())});
}

base::Uuid NativeOperations::attempt(const folder_handle &) {
    return uuid();
}

std::filesystem::path NativeOperations::absolute(const environment &,
                                                 const std::filesystem::path &path) {
    std::error_code error;
    auto result = std::filesystem::absolute(path, error);
    if (error) {
        throw IoError(IoFault::open_folder, error, IoSubject::folder(path));
    }
    return result.lexically_normal();
}

NativeOperations::folder_handle NativeOperations::open_folder(const environment &,
                                                              const std::filesystem::path &path) {
    auto folder = std::make_shared<NativeFolder>();
    folder->path = path;
    folder->descriptor = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (folder->descriptor < 0) {
        if (errno == ENOENT) {
            throw NotFound(IoSubject::folder(path));
        }
        native_error(IoFault::open_folder, path);
    }
    return folder;
}

Creation NativeOperations::mkdir(const environment &, const std::filesystem::path &path) {
    if (::mkdir(path.c_str(), 0755) == 0) {
        return Creation::created;
    }
    if (errno == EEXIST) {
        auto folder = open_folder({}, path);
        return Creation::name_taken;
    }
    native_error(IoFault::make_folder, path);
}

IoSubject NativeOperations::subject(const folder_handle &folder,
                                    const std::filesystem::path &name) {
    return IoSubject::file(folder->path / name);
}

std::vector<std::filesystem::path> NativeOperations::entries(const folder_handle &folder) {
    const int fd = ::openat(folder->descriptor, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        native_error(IoFault::list, folder->path);
    }
    DIR *raw = ::fdopendir(fd);
    if (raw == nullptr) {
        const int code = errno;
        ::close(fd);
        native_error(IoFault::list, folder->path, code);
    }
    std::unique_ptr<DIR, int (*)(DIR *)> directory(raw, ::closedir);
    std::vector<std::filesystem::path> result;
    errno = 0;
    while (auto *entry = ::readdir(raw)) {
        std::string name = entry->d_name;
        if (name != "." && name != "..") {
            result.emplace_back(name);
        }
        errno = 0;
    }
    if (errno != 0) {
        native_error(IoFault::list, folder->path);
    }
    return result;
}

namespace {
std::shared_ptr<NativeFile> open_native(const std::shared_ptr<NativeFolder> &folder,
                                        const std::filesystem::path &name, int flags,
                                        IoFault operation) {
    auto file = std::make_shared<NativeFile>();
    file->path = folder->path / name;
    file->descriptor = ::openat(folder->descriptor, name.c_str(), flags | O_CLOEXEC, 0644);
    if (file->descriptor < 0) {
        if (errno == ENOENT) {
            throw NotFound(IoSubject::file(file->path));
        }
        native_error(operation, file->path);
    }
    struct stat status{};
    if (::fstat(file->descriptor, &status) != 0) {
        native_error(operation, file->path);
    }
    if (!S_ISREG(status.st_mode)) {
        native_error(operation, file->path, EINVAL);
    }
    file->identity = identity_state(identify(file->descriptor, file->path));
    return file;
}
} // namespace

NativeOperations::file_handle NativeOperations::open_file(const folder_handle &folder,
                                                          const std::filesystem::path &name,
                                                          OpenOptions options) {
    return open_native(folder, name, options.access == FileAccess::read_only ? O_RDONLY : O_RDWR,
                       IoFault::open_file);
}

NativeOperations::file_handle NativeOperations::create_file(const folder_handle &folder,
                                                            const std::filesystem::path &name) {
    return open_native(folder, name, O_RDWR | O_CREAT | O_EXCL, IoFault::create_temporary);
}

std::uint64_t NativeOperations::process_number() noexcept {
    return static_cast<std::uint64_t>(::getpid());
}

NativeOperations::file_handle NativeOperations::open_append(const std::filesystem::path &path) {
    std::error_code error;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), error);
    }
    if (error) {
        throw IoError(IoFault::make_folder, error, IoSubject::folder(path.parent_path()));
    }
    auto file = std::make_shared<NativeFile>();
    file->path = path;
    do {
        file->descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    } while (file->descriptor < 0 && errno == EINTR);
    if (file->descriptor < 0) {
        native_error(IoFault::open_file, path);
    }
    return file;
}

base::ByteCount NativeOperations::append_once(const file_handle &file, base::ByteView bytes) {
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<ssize_t>::max())) {
        native_error(IoFault::append, file->path, EOVERFLOW);
    }
    ssize_t result;
    do {
        result = ::write(file->descriptor, bytes.data(), bytes.size());
    } while (result < 0 && errno == EINTR); // No bytes were transferred on EINTR.
    if (result < 0) {
        native_error(IoFault::append, file->path);
    }
    return base::ByteCount::bytes(static_cast<std::uint64_t>(result));
}

Removal NativeOperations::remove(const folder_handle &folder, const std::filesystem::path &name) {
    if (::unlinkat(folder->descriptor, name.c_str(), 0) == 0) {
        return Removal::removed;
    }
    if (errno == ENOENT) {
        return Removal::absent;
    }
    native_error(IoFault::remove, folder->path / name);
}

Replacement NativeOperations::replace(const folder_handle &folder,
                                      const std::filesystem::path &temporary,
                                      const std::filesystem::path &target, PhysicalFile expected,
                                      const file_handle &candidate) {
    try {
        auto old = open_file(folder, target, {FileAccess::read_only});
        if (physical(old) != expected) {
            return Replacement::changed;
        }
    } catch (const NotFound &) {
        return Replacement::missing;
    }
    auto owned = open_file(folder, temporary, {FileAccess::read_only});
    if (physical(owned) != physical(candidate)) {
        native_error(IoFault::replace_name, folder->path / temporary, ESTALE);
    }
    if (::renameat(folder->descriptor, temporary.c_str(), folder->descriptor, target.c_str()) !=
        0) {
        native_error(IoFault::replace_name, folder->path / target);
    }
    return Replacement::replaced;
}

base::ByteCount NativeOperations::length(const file_handle &file) {
    struct stat status{};
    if (::fstat(file->descriptor, &status) != 0) {
        native_error(IoFault::length, file->path);
    }
    return base::ByteCount::bytes(static_cast<std::uint64_t>(status.st_size));
}

base::ByteCount NativeOperations::read(const file_handle &file, base::ByteOffset at,
                                       std::span<std::uint8_t> bytes) {
    ssize_t result;
    do {
        result = ::pread(
            file->descriptor, bytes.data(),
            std::min<std::size_t>(bytes.size(),
                                  static_cast<std::size_t>(std::numeric_limits<ssize_t>::max())),
            offset(raw(at)));
    } while (result < 0 && errno == EINTR);
    if (result < 0) {
        native_error(IoFault::read, file->path);
    }
    return base::ByteCount::bytes(static_cast<std::uint64_t>(result));
}

base::ByteCount NativeOperations::write(const file_handle &file, base::ByteOffset at,
                                        base::ByteView bytes, IoFault operation) {
    ssize_t result;
    do {
        result = ::pwrite(
            file->descriptor, bytes.data(),
            std::min<std::size_t>(bytes.size(),
                                  static_cast<std::size_t>(std::numeric_limits<ssize_t>::max())),
            offset(raw(at)));
    } while (result < 0 && errno == EINTR);
    if (result < 0) {
        native_error(operation, file->path);
    }
    return base::ByteCount::bytes(static_cast<std::uint64_t>(result));
}

void NativeOperations::truncate(const file_handle &file, base::ByteCount count) {
    if (::ftruncate(file->descriptor, offset(raw(count))) != 0) {
        native_error(IoFault::truncate, file->path);
    }
}

void NativeOperations::make_read_only(const file_handle &file) {
    struct stat status{};
    if (::fstat(file->descriptor, &status) != 0) {
        native_error(IoFault::make_file_read_only, file->path);
    }
    if (::fchmod(file->descriptor,
                 status.st_mode & static_cast<mode_t>(~(S_IWUSR | S_IWGRP | S_IWOTH))) != 0) {
        native_error(IoFault::make_file_read_only, file->path);
    }
}

PhysicalFile NativeOperations::physical(const file_handle &file) {
    return identify(file->descriptor, file->path);
}

NameCount NativeOperations::names(const file_handle &file) {
    struct stat status{};
    if (::fstat(file->descriptor, &status) != 0) {
        native_error(IoFault::name_count, file->path);
    }
    return base::NumberAccess::make<NameCount>(static_cast<std::uint64_t>(status.st_nlink));
}

bool NativeOperations::mapped(const file_handle &file) noexcept {
    return file->identity->maps.load() != 0;
}

NativeOperations::lock_handle NativeOperations::lock(const folder_handle &folder,
                                                     const std::filesystem::path &name,
                                                     LockHold hold) {
    prepare_process();
    auto result = std::make_shared<NativeLock>();
    result->path = folder->path / name;
    ::pthread_mutex_lock(&fork_mutex);
    result->record.descriptor =
        ::openat(folder->descriptor, name.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    const int open_error = errno;
    if (result->record.descriptor >= 0) {
        result->record.next = locks;
        locks = &result->record;
    }
    ::pthread_mutex_unlock(&fork_mutex);
    if (result->record.descriptor < 0) {
        native_error(IoFault::acquire_lock, result->path, open_error);
    }
    if (::flock(result->record.descriptor,
                (hold == LockHold::alone ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0) {
        const int code = errno;
        if (code == EWOULDBLOCK || code == EAGAIN) {
            throw LockBusy(IoSubject::file(result->path));
        }
        native_error(IoFault::acquire_lock, result->path, code);
    }
    return result;
}

DowngradeReport NativeOperations::share(const lock_handle &lock) {
    if (::flock(lock->record.descriptor, LOCK_SH | LOCK_NB) != 0) {
        native_error(IoFault::downgrade_lock, lock->path);
    }
    return {DowngradeRoute::non_atomic};
}

namespace {
struct RegionOwner {
    void *address = MAP_FAILED;
    std::size_t extent = 0;
    std::shared_ptr<IdentityState> identity;

    ~RegionOwner() {
        if (address != MAP_FAILED) {
            ::munmap(address, extent);
        }
        if (identity) {
            --identity->maps;
        }
    }
};
} // namespace

NativeRegion NativeOperations::map_file(const file_handle &file, base::Alignment alignment,
                                        MappingAccess access, AddressLimit limit) {
    const auto count = length(file);
    const auto bytes = size(count);
    const auto page = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
    const auto align = std::max(raw(alignment), page);
    const auto envelope = base::ByteCount::bytes(bytes) + base::ByteCount::bytes(align);
    auto owner = std::make_shared<RegionOwner>();
    owner->extent = size(envelope);
    owner->address = ::mmap(nullptr, owner->extent, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (owner->address == MAP_FAILED) {
        native_error(IoFault::map, file->path);
    }
    const auto original = reinterpret_cast<std::uintptr_t>(owner->address);
    const auto aligned = (original + align - 1) & ~(align - 1);
    auto *base = reinterpret_cast<std::byte *>(aligned);
    if (!limit.accepts(base, count)) {
        throw MappingOutOfRange(limit);
    }
    if (::mmap(base, bytes, access == MappingAccess::read_only ? PROT_READ : PROT_READ | PROT_WRITE,
               MAP_SHARED | MAP_FIXED, file->descriptor, 0) == MAP_FAILED) {
        native_error(IoFault::map, file->path);
    }
    owner->identity = file->identity;
    ++owner->identity->maps;
    return {owner, base, count};
}

NativeRegion NativeOperations::reserve(base::ByteCount count) {
    if (count.is_zero()) {
        throw BadMappingLength(count);
    }
    auto owner = std::make_shared<RegionOwner>();
    owner->extent = size(count);
    owner->address =
        ::mmap(nullptr, owner->extent, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (owner->address == MAP_FAILED) {
        throw IoError(IoFault::reserve, std::error_code(errno, std::generic_category()),
                      IoSubject::system(SystemResource::address_space));
    }
    return {owner, static_cast<std::byte *>(owner->address), count};
}

void NativeOperations::protect(const NativeRegion &region) {
    if (::mprotect(region.address, size(region.length), PROT_READ) != 0) {
        native_error(IoFault::protect_mapping, {});
    }
}

void NativeOperations::flush(const NativeRegion &region, base::ByteOffset from,
                             base::ByteCount count) {
    const auto page = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
    const auto start = raw(from) / page * page;
    const auto end = raw(from) + raw(count);
    const auto length = raw(count) == 0 ? 0 : (end + page - 1) / page * page - start;
    if (length != 0 &&
        ::msync(region.address + start, static_cast<std::size_t>(length), MS_SYNC) != 0) {
        native_error(IoFault::sync_mapping, {});
    }
}
} // namespace gyldan::files::detail
