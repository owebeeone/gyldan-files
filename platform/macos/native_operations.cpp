#include "../posix/native.inc"
#include <cstdio>
#include <cstdlib>
#include <gyldan/files/detail/native.h>
#include <map>
#include <sys/sysctl.h>
#include <sys/random.h>

namespace gyldan::files::detail {
namespace {
SyncReport full_sync(int fd, IoFault operation, const std::filesystem::path &path) {
    int result;
    do {
        result = ::fcntl(fd, F_FULLFSYNC);
    } while (result != 0 && errno == EINTR);
    if (result == 0) {
        return {SyncRoute::device_barrier};
    }
    // EINVAL here is specific to this valid F_FULLFSYNC operation/descriptor.
    if (errno != ENOTSUP && errno != EOPNOTSUPP && errno != EINVAL) {
        native_error(operation, path);
    }
    do {
        result = ::fsync(fd);
    } while (result != 0 && errno == EINTR);
    if (result != 0) {
        native_error(operation, path);
    }
    return {SyncRoute::ordinary_sync_fallback};
}
} // namespace

SyncReport NativeOperations::sync_file(const file_handle &file) {
    return full_sync(file->descriptor, IoFault::sync_file, file->path);
}

NamespaceSyncReport NativeOperations::sync_folder(const folder_handle &folder) {
    full_sync(folder->descriptor, IoFault::sync_folder, folder->path);
    return {NamespaceSyncRoute::directory_barrier};
}

NamespaceSyncReport NativeOperations::sync_directory(const folder_handle &folder,
                                                     DirectoryCreationPolicy) {
    return sync_folder(folder);
}

AllocationReport NativeOperations::allocate(const file_handle &file, base::ByteCount count) {
    if (count == length(file)) {
        return {AllocationRoute::storage_reserved};
    }
    fstore_t request{};
    request.fst_flags = F_ALLOCATEALL;
    request.fst_posmode = F_PEOFPOSMODE;
    request.fst_length = offset(raw(count) - raw(length(file)));
    AllocationRoute route = AllocationRoute::storage_reserved;
    if (::fcntl(file->descriptor, F_PREALLOCATE, &request) != 0) {
        if (errno != ENOTSUP && errno != EOPNOTSUPP && errno != EINVAL) {
            native_error(IoFault::allocate, file->path);
        }
        route = AllocationRoute::length_only_unsupported;
    }
    truncate(file, count);
    return {route};
}

Creation NativeOperations::publish(const folder_handle &folder,
                                   const std::filesystem::path &temporary,
                                   const std::filesystem::path &name) {
    if (::renameatx_np(folder->descriptor, temporary.c_str(), folder->descriptor, name.c_str(),
                       RENAME_EXCL) == 0) {
        return Creation::created;
    }
    if (errno == EEXIST) {
        return Creation::name_taken;
    }
    native_error(IoFault::publish_name, folder->path / name);
}

BootIdentity NativeOperations::boot() {
    std::array<char, 128> text{};
    std::size_t count = text.size();
    if (::sysctlbyname("kern.bootsessionuuid", text.data(), &count, nullptr, 0) != 0) {
        native_error(IoFault::boot, "kern.bootsessionuuid");
    }
    const auto length = ::strnlen(text.data(), std::min(count, text.size()));
    if (length == 0 || length > 64) {
        native_error(IoFault::boot, "kern.bootsessionuuid", EIO);
    }
    return BootIdentity::from_bytes(base::view_of(std::string_view(text.data(), length)));
}

base::Uuid NativeOperations::uuid() {
    base::Uuid::Bytes bytes{};
    int result;
    do {
        result = ::getentropy(bytes.data(), bytes.size());
    } while (result != 0 && errno == EINTR);
    if (result != 0) {
        native_error(IoFault::entropy, {});
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3f) | 0x80);
    return base::Uuid::from_bytes(bytes);
}
} // namespace gyldan::files::detail
