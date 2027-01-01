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
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace gyldan::files::detail {
struct IdentityState {
    std::atomic<unsigned> maps{0};
};

struct DeferredClose {
    int descriptor = -1;
    std::unique_ptr<DeferredClose> next;

    ~DeferredClose() {
        while (next) {
            auto head = std::move(next);
            next = std::move(head->next);
        }
    }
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

PhysicalFile identity_of(const struct stat &status) {
    return IdentityAccess::physical(
        {1, static_cast<std::uint64_t>(status.st_dev), static_cast<std::uint64_t>(status.st_ino), 0});
}

PhysicalFile identify(int fd, const std::filesystem::path &path) {
    struct stat status{};
    if (::fstat(fd, &status) != 0) {
        native_error(IoFault::physical, path);
    }
    return identity_of(status);
}

pthread_mutex_t fork_mutex = PTHREAD_MUTEX_INITIALIZER;

struct LockGuard {
    LockGuard() {
        ::pthread_mutex_lock(&fork_mutex);
    }
    ~LockGuard() {
        ::pthread_mutex_unlock(&fork_mutex);
    }
};

struct RegionHold {
    LockHold mode;
    std::size_t count = 1;
};

struct LockFile {
    int read_descriptor = -1;
    int write_descriptor = -1;
    std::map<off_t, RegionHold> regions;
    std::unique_ptr<DeferredClose> deferred;

    int &descriptor(FileAccess access) noexcept {
        return access == FileAccess::read_only ? read_descriptor : write_descriptor;
    }
};

// POSIX record locks belong to the process. Track Gyldan's independent owners
// by inode and region. Keep descriptors on that inode open until the last hold
// ends, because closing any descriptor would drop all its process locks.
std::map<PhysicalFile, LockFile> lock_files;
bool inherited_lock_files = false;

void close_descriptor(int &descriptor) noexcept {
    if (descriptor >= 0) {
        ::close(descriptor);
        descriptor = -1;
    }
}

void close_lock_file(LockFile &file) noexcept {
    close_descriptor(file.read_descriptor);
    close_descriptor(file.write_descriptor);
    for (auto *item = file.deferred.get(); item; item = item->next.get()) {
        close_descriptor(item->descriptor);
    }
}

void discard_inherited_locks() {
    if (inherited_lock_files) {
        lock_files.clear();
        inherited_lock_files = false;
    }
}

void defer_close(LockFile &file, int descriptor, std::unique_ptr<DeferredClose> node) noexcept {
    node->descriptor = descriptor;
    node->next = std::move(file.deferred);
    file.deferred = std::move(node);
}

void close_file_descriptor(int descriptor, const std::optional<PhysicalFile> &physical,
                           std::unique_ptr<DeferredClose> node) noexcept {
    LockGuard guard;
    if (!inherited_lock_files && physical) {
        const auto found = lock_files.find(*physical);
        if (found != lock_files.end()) {
            defer_close(found->second, descriptor, std::move(node));
            return;
        }
    }
    close_descriptor(descriptor);
}

int set_region(int descriptor, off_t byte, short type) noexcept {
    struct flock request{};
    request.l_start = byte;
    request.l_len = 1;
    request.l_type = type;
    request.l_whence = SEEK_SET;
    int result;
    do {
        result = ::fcntl(descriptor, F_SETLK, &request);
    } while (result != 0 && errno == EINTR);
    return result;
}

void drop_unused_lock_file(std::map<PhysicalFile, LockFile>::iterator file) noexcept {
    if (file->second.regions.empty()) {
        close_lock_file(file->second);
        lock_files.erase(file);
    }
}

void before_fork() {
    identity_mutex.lock();
    ::pthread_mutex_lock(&fork_mutex);
}

void parent_fork() {
    ::pthread_mutex_unlock(&fork_mutex);
    identity_mutex.unlock();
}

void child_fork() {
    for (auto &[physical, file] : lock_files) {
        static_cast<void>(physical);
        close_lock_file(file);
    }
    inherited_lock_files = true;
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
    std::optional<PhysicalFile> physical;
    std::unique_ptr<DeferredClose> deferred = std::make_unique<DeferredClose>();

    ~NativeFile() {
        if (descriptor >= 0) {
            close_file_descriptor(descriptor, physical, std::move(deferred));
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
    std::filesystem::path path;
    std::optional<PhysicalFile> physical;
    off_t byte = 0;
    pid_t process = ::getpid();

    ~NativeLock() {
        if (!physical || process != ::getpid()) {
            return;
        }
        LockGuard guard;
        auto file = lock_files.find(*physical);
        auto &state = file->second;
        auto region = state.regions.find(byte);
        if (--region->second.count == 0) {
            const auto descriptor =
                state.write_descriptor >= 0 ? state.write_descriptor : state.read_descriptor;
            static_cast<void>(set_region(descriptor, byte, F_UNLCK));
            state.regions.erase(region);
        }
        drop_unused_lock_file(file);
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
    file->physical = identity_of(status);
    file->identity = identity_state(*file->physical);
    return file;
}
} // namespace

NativeOperations::file_handle NativeOperations::open_file(const folder_handle &folder,
                                                          const std::filesystem::path &name,
                                                          OpenOptions options) {
    const auto access = options.access == FileAccess::read_only ? O_RDONLY : O_RDWR;
    // Avoid waiting on special files before open_native checks the descriptor's type.
    return open_native(folder, name, access | O_NONBLOCK, IoFault::open_file);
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
    file->physical = identify(file->descriptor, file->path);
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

std::optional<base::ByteCount> NativeOperations::named_length(const file_handle &file) {
    struct stat status{};
    if (::stat(file->path.c_str(), &status) != 0 || identity_of(status) != file->physical) {
        return std::nullopt;
    }
    return base::ByteCount::bytes(static_cast<std::uint64_t>(status.st_size));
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
                                                     LockOptions options) {
    prepare_process();
    auto result = std::make_shared<NativeLock>();
    result->path = folder->path / name;
    result->byte = offset(base::NumberAccess::raw(options.offset));
    LockGuard guard;
    discard_inherited_locks();
    struct stat named{};
    auto file = lock_files.end();
    if (::fstatat(folder->descriptor, name.c_str(), &named, 0) == 0) {
        file = lock_files.find(identity_of(named));
    }
    if (file == lock_files.end() || file->second.descriptor(options.access) < 0) {
        auto extra = std::make_unique<DeferredClose>();
        const auto read_only = options.access == FileAccess::read_only;
        const auto flags = (read_only ? O_RDONLY : (O_RDWR | O_CREAT)) | O_CLOEXEC;
        int opened = ::openat(folder->descriptor, name.c_str(), flags, 0644);
        if (opened < 0) {
            const auto code = errno;
            if (read_only && code == ENOENT) {
                throw NotFound(IoSubject::file(result->path));
            }
            native_error(IoFault::acquire_lock, result->path, code);
        }
        try {
            const auto physical = identify(opened, result->path);
            file = lock_files.try_emplace(physical).first;
            auto &retained = file->second.descriptor(options.access);
            if (retained < 0) {
                retained = opened;
            } else {
                defer_close(file->second, opened, std::move(extra));
            }
        } catch (...) {
            close_descriptor(opened);
            throw;
        }
    }
    auto &state = file->second;
    try {
        auto [region, first] = state.regions.try_emplace(result->byte, RegionHold{options.hold});
        if (!first) {
            if (region->second.mode != LockHold::shared || options.hold != LockHold::shared) {
                throw LockBusy(IoSubject::file(result->path));
            }
            ++region->second.count;
        } else if (set_region(state.descriptor(options.access), result->byte,
                              options.hold == LockHold::shared ? F_RDLCK : F_WRLCK) != 0) {
            const auto code = errno;
            state.regions.erase(region);
            if (code != EACCES && code != EAGAIN) {
                native_error(IoFault::acquire_lock, result->path, code);
            }
            throw LockBusy(IoSubject::file(result->path));
        }
    } catch (...) {
        drop_unused_lock_file(file);
        throw;
    }
    result->physical = file->first;
    return result;
}

DowngradeReport NativeOperations::share(const lock_handle &lock) {
    LockGuard guard;
    auto &file = lock_files.at(*lock->physical);
    if (set_region(file.write_descriptor, lock->byte, F_RDLCK) != 0) {
        native_error(IoFault::downgrade_lock, lock->path);
    }
    file.regions.at(lock->byte).mode = LockHold::shared;
    return {DowngradeRoute::atomic};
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
