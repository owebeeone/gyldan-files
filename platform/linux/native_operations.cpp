#include "../posix/native.inc"
#include <cstdio>
#include <fstream>
#include <gyldan/files/detail/native.h>
#include <map>
#include <sys/random.h>

namespace gyldan::files::detail {
SyncReport NativeOperations::sync_file(const file_handle &file) {
    int result;
    do {
        result = ::fsync(file->descriptor);
    } while (result != 0 && errno == EINTR);
    if (result != 0) {
        native_error(IoFault::sync_file, file->path);
    }
    return {SyncRoute::device_barrier};
}

NamespaceSyncReport NativeOperations::sync_folder(const folder_handle &folder) {
    int result;
    do {
        result = ::fsync(folder->descriptor);
    } while (result != 0 && errno == EINTR);
    if (result != 0) {
        native_error(IoFault::sync_folder, folder->path);
    }
    return {NamespaceSyncRoute::directory_barrier};
}

NamespaceSyncReport NativeOperations::sync_directory(const folder_handle &folder,
                                                     DirectoryCreationPolicy) {
    return sync_folder(folder);
}

AllocationReport NativeOperations::allocate(const file_handle &file, base::ByteCount count) {
    if (count.is_zero()) {
        return {AllocationRoute::storage_reserved};
    }
    int code;
    do {
        code = ::posix_fallocate(file->descriptor, 0, offset(raw(count)));
    } while (code == EINTR);
    if (code == EOPNOTSUPP || code == ENOSYS) {
        truncate(file, count);
        return {AllocationRoute::length_only_unsupported};
    }
    if (code != 0) {
        native_error(IoFault::allocate, file->path, code);
    }
    return {AllocationRoute::storage_reserved};
}

Creation NativeOperations::publish(const folder_handle &folder,
                                   const std::filesystem::path &temporary,
                                   const std::filesystem::path &name) {
    if (::renameat2(folder->descriptor, temporary.c_str(), folder->descriptor, name.c_str(),
                    RENAME_NOREPLACE) == 0) {
        return Creation::created;
    }
    if (errno == EEXIST) {
        return Creation::name_taken;
    }
    native_error(IoFault::publish_name, folder->path / name);
}

BootIdentity NativeOperations::boot() {
    std::ifstream input("/proc/sys/kernel/random/boot_id");
    std::string value;
    if (!input || !std::getline(input, value) || value.empty()) {
        native_error(IoFault::boot, "/proc/sys/kernel/random/boot_id", EIO);
    }
    return BootIdentity::from_bytes(base::view_of(value));
}

base::Uuid NativeOperations::uuid() {
    base::Uuid::Bytes bytes{};
    std::size_t done = 0;
    while (done < bytes.size()) {
        const auto result = ::getrandom(bytes.data() + done, bytes.size() - done, 0);
        if (result < 0 && errno == EINTR) {
            continue;
        }
        if (result <= 0) {
            throw IoError(IoFault::entropy,
                          std::error_code(result == 0 ? EIO : errno, std::generic_category()),
                          IoSubject::system(SystemResource::entropy));
        }
        done += static_cast<std::size_t>(result);
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3f) | 0x80);
    return base::Uuid::from_bytes(bytes);
}
} // namespace gyldan::files::detail
