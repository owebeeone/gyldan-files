#include <windows.h>
#include <winternl.h>
#include <bcrypt.h>
#include <bit>
#include <cstring>
#include <gyldan/files/detail/native.h>
#include <map>
#include <memoryapi.h>

namespace gyldan::files::detail {
namespace {
[[noreturn]] void fail(IoFault operation, const std::filesystem::path &path,
                       DWORD code = ::GetLastError()) {
    throw IoError(operation, std::error_code(static_cast<int>(code), std::system_category()),
                  native_subject(operation, path));
}

class NtStatusCategory final : public std::error_category {
  public:
    const char *name() const noexcept override {
        return "ntstatus";
    }

    std::string message(int code) const override {
        std::array<char, 1024> buffer{};
        const auto count =
            ::FormatMessageA(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS,
                             ::GetModuleHandleW(L"ntdll.dll"), static_cast<DWORD>(code), 0,
                             buffer.data(), static_cast<DWORD>(buffer.size()), nullptr);
        return count == 0 ? "NTSTATUS " + std::to_string(static_cast<std::uint32_t>(code))
                          : std::string(buffer.data(), count);
    }
};

const NtStatusCategory ntstatus_category;

[[noreturn]] void native_status(IoFault operation, LONG status,
                                const std::filesystem::path &path = {}) {
    throw IoError(operation, std::error_code(static_cast<int>(status), ntstatus_category),
                  native_subject(operation, path));
}

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;

    ~Handle() {
        if (value != INVALID_HANDLE_VALUE && value != nullptr) {
            ::CloseHandle(value);
        }
    }
};

struct IdentityState {
    std::atomic<unsigned> maps{0};
};

std::mutex identities_mutex;
std::map<PhysicalFile, std::weak_ptr<IdentityState>> identities;

PhysicalFile identify(HANDLE file, const std::filesystem::path &path) {
    FILE_ID_INFO info{};
    if (!::GetFileInformationByHandleEx(file, FileIdInfo, &info, sizeof(info))) {
        fail(IoFault::physical, path);
    }
    std::array<std::uint64_t, 4> words{2, info.VolumeSerialNumber, 0, 0};
    std::memcpy(&words[2], info.FileId.Identifier, 16);
    return IdentityAccess::physical(words);
}

std::shared_ptr<IdentityState> shared_identity(PhysicalFile identity) {
    std::lock_guard guard(identities_mutex);
    auto &entry = identities[identity];
    auto value = entry.lock();
    if (!value) {
        value = std::make_shared<IdentityState>();
        entry = value;
    }
    return value;
}

LARGE_INTEGER extent(std::uint64_t n) {
    if (n > static_cast<std::uint64_t>(std::numeric_limits<LONGLONG>::max())) {
        throw base::InvalidArgument(base::ArgumentFault::result_does_not_fit);
    }
    LARGE_INTEGER value{};
    value.QuadPart = static_cast<LONGLONG>(n);
    return value;
}

constexpr DWORD shares = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

std::filesystem::path extended_path(const std::filesystem::path &path) {
    std::error_code error;
    auto absolute = std::filesystem::absolute(path, error);
    if (error) {
        throw IoError(IoFault::open_folder, error, IoSubject::folder(path));
    }
    auto text = absolute.lexically_normal().make_preferred().native();
    if (text.starts_with(L"\\\\?\\") || text.starts_with(L"\\\\.\\")) {
        return std::filesystem::path(text);
    }
    if (text.starts_with(L"\\\\")) {
        return std::filesystem::path(L"\\\\?\\UNC\\" + text.substr(2));
    }
    return std::filesystem::path(L"\\\\?\\" + text);
}
} // namespace

IdentityPruning NativeOperations::prune_expired_identities() {
    const std::lock_guard guard(identities_mutex);
    return std::erase_if(identities, [](const auto &entry) { return entry.second.expired(); }) == 0
               ? IdentityPruning::unchanged
               : IdentityPruning::pruned;
}

struct NativeFile : Handle {
    std::filesystem::path path;
    std::mutex position;
    std::shared_ptr<IdentityState> identity;
};

struct NativeFolder : Handle {
    std::filesystem::path path;
};

struct NativeLock : Handle {
    std::filesystem::path path;
    base::ByteOffset offset = base::ByteOffset::zero();

    OVERLAPPED position() const noexcept {
        OVERLAPPED result{};
        const auto byte = base::NumberAccess::raw(offset);
        result.Offset = static_cast<DWORD>(byte);
        result.OffsetHigh = static_cast<DWORD>(byte >> 32);
        return result;
    }
};

std::uint64_t NativeOperations::process_number() noexcept {
    return static_cast<std::uint64_t>(::GetCurrentProcessId());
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
    file->value = ::CreateFileW(extended_path(path).c_str(), FILE_APPEND_DATA | SYNCHRONIZE, shares,
                                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file->value == INVALID_HANDLE_VALUE) {
        fail(IoFault::open_file, path);
    }
    return file;
}

base::ByteCount NativeOperations::append_once(const file_handle &file, base::ByteView bytes) {
    if (bytes.size() > std::numeric_limits<DWORD>::max()) {
        fail(IoFault::append, file->path, ERROR_FILE_TOO_LARGE);
    }
    DWORD written = 0;
    if (!::WriteFile(file->value, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                     nullptr)) {
        fail(IoFault::append, file->path);
    }
    return base::ByteCount::bytes(written);
}

ProcessIdentity NativeOperations::process() {
    return IdentityAccess::process({2, ::GetCurrentProcessId()});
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
    auto result = std::make_shared<NativeFolder>();
    result->path = extended_path(path);
    result->value =
        ::CreateFileW(result->path.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, shares,
                      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (result->value == INVALID_HANDLE_VALUE) {
        const auto code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            throw NotFound(IoSubject::folder(path));
        }
        fail(IoFault::open_folder, path, code);
    }
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (!::GetFileInformationByHandleEx(result->value, FileAttributeTagInfo, &attributes,
                                        sizeof(attributes))) {
        fail(IoFault::open_folder, path);
    }
    if ((attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        fail(IoFault::open_folder, path, ERROR_DIRECTORY);
    }
    return result;
}

Creation NativeOperations::mkdir(const environment &, const std::filesystem::path &path) {
    if (::CreateDirectoryW(extended_path(path).c_str(), nullptr)) {
        return Creation::created;
    }
    const auto code = ::GetLastError();
    if (code == ERROR_ALREADY_EXISTS) {
        // Existing ancestors need not grant list access. The next mkdir or
        // final open_folder still refuses a non-directory component.
        return Creation::name_taken;
    }
    fail(IoFault::make_folder, path, code);
}

IoSubject NativeOperations::subject(const folder_handle &folder,
                                    const std::filesystem::path &name) {
    return IoSubject::file(folder->path / name);
}

std::vector<std::filesystem::path> NativeOperations::entries(const folder_handle &folder) {
    WIN32_FIND_DATAW item{};
    HANDLE search = ::FindFirstFileW((folder->path / L"*").c_str(), &item);
    if (search == INVALID_HANDLE_VALUE) {
        if (::GetLastError() == ERROR_FILE_NOT_FOUND) {
            return {};
        }
        fail(IoFault::list, folder->path);
    }

    struct Search {
        HANDLE value;

        ~Search() {
            ::FindClose(value);
        }
    } owner{search};

    std::vector<std::filesystem::path> result;
    do {
        std::filesystem::path name(item.cFileName);
        if (name != L"." && name != L"..") {
            result.push_back(name);
        }
    } while (::FindNextFileW(search, &item));
    if (::GetLastError() != ERROR_NO_MORE_FILES) {
        fail(IoFault::list, folder->path);
    }
    return result;
}

namespace {
std::shared_ptr<NativeFile> open_native(const std::shared_ptr<NativeFolder> &folder,
                                        const std::filesystem::path &name, OpenOptions options,
                                        DWORD disposition, IoFault operation) {
    auto result = std::make_shared<NativeFile>();
    result->path = folder->path / name;
    result->value = ::CreateFileW(result->path.c_str(),
                                  options.access == FileAccess::read_only
                                      ? GENERIC_READ
                                      : GENERIC_READ | GENERIC_WRITE | FILE_WRITE_ATTRIBUTES,
                                  shares, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (result->value == INVALID_HANDLE_VALUE) {
        const DWORD code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            throw NotFound(IoSubject::file(result->path));
        }
        fail(operation, result->path, code);
    }
    FILE_STANDARD_INFO attributes{};
    if (!::GetFileInformationByHandleEx(result->value, FileStandardInfo, &attributes,
                                        sizeof(attributes))) {
        fail(operation, result->path);
    }
    if (attributes.Directory) {
        fail(operation, result->path, ERROR_CANT_ACCESS_FILE);
    }
    result->identity = shared_identity(identify(result->value, result->path));
    return result;
}
} // namespace

NativeOperations::file_handle NativeOperations::open_file(const folder_handle &folder,
                                                          const std::filesystem::path &name,
                                                          OpenOptions options) {
    return open_native(folder, name, options, OPEN_EXISTING, IoFault::open_file);
}

NativeOperations::file_handle NativeOperations::create_file(const folder_handle &folder,
                                                            const std::filesystem::path &name) {
    return open_native(folder, name, {}, CREATE_NEW, IoFault::create_temporary);
}

Creation NativeOperations::publish(const folder_handle &folder,
                                   const std::filesystem::path &temporary,
                                   const std::filesystem::path &final) {
    // MoveFileEx treats an existing hard link of the source as a successful
    // rename. An already present destination is still name_taken to callers.
    // This is not the no-replace guarantee: MoveFileEx without REPLACE_EXISTING
    // remains the atomic guard against a different file winning after this query.
    const auto destination = folder->path / final;
    if (::GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return Creation::name_taken;
    }
    const auto observed = ::GetLastError();
    if (observed != ERROR_FILE_NOT_FOUND && observed != ERROR_PATH_NOT_FOUND) {
        fail(IoFault::publish_name, destination, observed);
    }
    if (::MoveFileExW((folder->path / temporary).c_str(), (folder->path / final).c_str(),
                      MOVEFILE_WRITE_THROUGH)) {
        return Creation::created;
    }
    if (::GetLastError() == ERROR_ALREADY_EXISTS || ::GetLastError() == ERROR_FILE_EXISTS) {
        return Creation::name_taken;
    }
    fail(IoFault::publish_name, folder->path / final);
}

Removal NativeOperations::remove(const folder_handle &folder, const std::filesystem::path &name) {
    const auto path = folder->path / name;
    Handle owner;
    owner.value =
        ::CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, shares,
                      nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (owner.value == INVALID_HANDLE_VALUE) {
        const auto code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            return Removal::absent;
        }
        fail(IoFault::remove, path, code);
    }
    FILE_BASIC_INFO basic{};
    if (!::GetFileInformationByHandleEx(owner.value, FileBasicInfo, &basic, sizeof(basic))) {
        fail(IoFault::remove, path);
    }
    const auto original = basic;
    if ((basic.FileAttributes & FILE_ATTRIBUTE_READONLY) != 0) {
        basic.FileAttributes &= ~FILE_ATTRIBUTE_READONLY;
        if (!::SetFileInformationByHandle(owner.value, FileBasicInfo, &basic, sizeof(basic))) {
            fail(IoFault::remove, path);
        }
    }
    FILE_DISPOSITION_INFO_EX disposition{FILE_DISPOSITION_FLAG_DELETE |
                                         FILE_DISPOSITION_FLAG_POSIX_SEMANTICS};
    if (!::SetFileInformationByHandle(owner.value, FileDispositionInfoEx, &disposition,
                                      sizeof(disposition))) {
        const auto code = ::GetLastError();
        auto restore = original;
        if (basic.FileAttributes != original.FileAttributes &&
            !::SetFileInformationByHandle(owner.value, FileBasicInfo, &restore, sizeof(restore))) {
            const auto restoration = ::GetLastError();
            throw CleanupFailed(
                std::make_exception_ptr(
                    IoError(IoFault::remove,
                            std::error_code(static_cast<int>(code), std::system_category()),
                            IoSubject::file(path))),
                {IoFailure(IoFault::restore_file_guard,
                           std::error_code(static_cast<int>(restoration), std::system_category()),
                           IoSubject::file(path))},
                IoSubject::file(path), {});
        }
        fail(IoFault::remove, path, code);
    }
    return Removal::removed;
}

Replacement NativeOperations::replace(const folder_handle &folder,
                                      const std::filesystem::path &temporary,
                                      const std::filesystem::path &target, PhysicalFile expected,
                                      const file_handle &candidate) {
    const auto destination = folder->path / target;
    Handle old;
    old.value = ::CreateFileW(destination.c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
                              shares, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (old.value == INVALID_HANDLE_VALUE) {
        const auto code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            return Replacement::missing;
        }
        fail(IoFault::replace_name, destination, code);
    }
    if (identify(old.value, destination) != expected) {
        return Replacement::changed;
    }
    auto owned = open_file(folder, temporary, {FileAccess::read_only});
    if (physical(owned) != physical(candidate)) {
        fail(IoFault::replace_name, folder->path / temporary, ERROR_FILE_INVALID);
    }
    Handle source;
    source.value = ::ReOpenFile(candidate->value, DELETE | FILE_READ_ATTRIBUTES, shares, 0);
    if (source.value == INVALID_HANDLE_VALUE) {
        fail(IoFault::replace_name, folder->path / temporary);
    }
    const auto filename_bytes = destination.native().size() * sizeof(wchar_t);
    const auto bytes = offsetof(FILE_RENAME_INFO, FileName) + filename_bytes + sizeof(wchar_t);
    if (bytes > std::numeric_limits<DWORD>::max()) {
        throw base::InvalidArgument(base::ArgumentFault::result_does_not_fit);
    }
    std::vector<std::uint64_t> storage((bytes + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t),
                                       0);
    auto *info = reinterpret_cast<FILE_RENAME_INFO *>(storage.data());
    // FILE_RENAME_INFORMATION_EX documents this flag; the user-mode SDK
    // omits its spelling even where FileRenameInfoEx accepts the value.
    constexpr DWORD rename_ignore_readonly_attribute = 0x00000040;
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS |
                  rename_ignore_readonly_attribute;
    info->RootDirectory = nullptr;
    info->FileNameLength = static_cast<DWORD>(filename_bytes);
    std::memcpy(info->FileName, destination.native().data(), filename_bytes);
    // The old attribute guard is never cleared. POSIX semantics retain old
    // mapped backing; unsupported filesystems refuse without a rename gap.
    if (!::SetFileInformationByHandle(source.value, FileRenameInfoEx, info,
                                      static_cast<DWORD>(bytes))) {
        fail(IoFault::replace_name, destination);
    }
    return Replacement::replaced;
}

NamespaceSyncReport NativeOperations::sync_folder(const folder_handle &) {
    return {NamespaceSyncRoute::post_name_file_required};
}

NamespaceSyncReport NativeOperations::sync_directory(const folder_handle &folder,
                                                     DirectoryCreationPolicy policy) {
    std::array<wchar_t, 64> filesystem{};
    if (!::GetVolumeInformationByHandleW(folder->value, nullptr, 0, nullptr, nullptr, nullptr,
                                         filesystem.data(),
                                         static_cast<DWORD>(filesystem.size()))) {
        fail(IoFault::sync_folder, folder->path);
    }
    const std::wstring_view filesystem_name(filesystem.data());
    const bool best_effort_refs =
        filesystem_name == L"ReFS" && policy == DirectoryCreationPolicy::allow_best_effort;
    if (filesystem_name != L"NTFS" && !best_effort_refs) {
        return {NamespaceSyncRoute::post_name_file_required};
    }

    // A remote share can report NTFS or ReFS as its server filesystem. Qualify the
    // opened directory's device, without resolving its path a second time.
    struct DeviceInformation {
        ULONG type;
        ULONG characteristics;
    };

    using QueryVolume = LONG(NTAPI *)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
    const auto query = reinterpret_cast<QueryVolume>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryVolumeInformationFile"));
    if (!query) {
        return {NamespaceSyncRoute::post_name_file_required};
    }
    constexpr ULONG device_information_class = 4;
    constexpr ULONG disk_device = 7;
    constexpr ULONG remote_device = 0x00000010;
    DeviceInformation device{};
    IO_STATUS_BLOCK result{};
    const auto status =
        query(folder->value, &result, &device, sizeof(device), device_information_class);
    if (status != 0) {
        native_status(IoFault::sync_folder, status, folder->path);
    }
    if (result.Status != 0) {
        native_status(IoFault::sync_folder, result.Status, folder->path);
    }
    if (result.Information != sizeof(device)) {
        throw IoError(IoFault::sync_folder, std::make_error_code(std::errc::io_error),
                      IoSubject::folder(folder->path));
    }
    if (device.type != disk_device || (device.characteristics & remote_device) != 0) {
        return {NamespaceSyncRoute::post_name_file_required};
    }

    FILE_ID_INFO expected{};
    if (!::GetFileInformationByHandleEx(folder->value, FileIdInfo, &expected, sizeof(expected))) {
        fail(IoFault::sync_folder, folder->path);
    }
    Handle writable;
    writable.value = ::CreateFileW(folder->path.c_str(), GENERIC_WRITE, shares, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (writable.value == INVALID_HANDLE_VALUE) {
        const auto code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            throw NotFound(IoSubject::folder(folder->path));
        }
        fail(IoFault::open_folder, folder->path, code);
    }
    FILE_ID_INFO actual{};
    if (!::GetFileInformationByHandleEx(writable.value, FileIdInfo, &actual, sizeof(actual))) {
        fail(IoFault::sync_folder, folder->path);
    }
    if (actual.VolumeSerialNumber != expected.VolumeSerialNumber ||
        std::memcmp(actual.FileId.Identifier, expected.FileId.Identifier,
                    sizeof(actual.FileId.Identifier)) != 0) {
        throw IoError(IoFault::open_folder, std::make_error_code(std::errc::state_not_recoverable),
                      IoSubject::folder(folder->path));
    }
    if (!::FlushFileBuffers(writable.value)) {
        fail(IoFault::sync_folder, folder->path);
    }
    return {best_effort_refs ? NamespaceSyncRoute::best_effort_refs
                             : NamespaceSyncRoute::directory_barrier};
}

std::optional<base::ByteCount> NativeOperations::named_length(const file_handle &file) {
    // FileNameInfo is volume-relative. Only compare unambiguous drive paths
    // with a single link. Fall back to opening by name for all other cases.
    std::wstring_view path = file->path.native();
    if (path.starts_with(L"\\\\?\\")) {
        path.remove_prefix(4);
    }
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\') {
        return std::nullopt;
    }
    path.remove_prefix(2);
    FILE_STANDARD_INFO info{};
    if (!::GetFileInformationByHandleEx(file->value, FileStandardInfo, &info, sizeof(info)) ||
        info.DeletePending || info.NumberOfLinks != 1) {
        return std::nullopt;
    }
    alignas(FILE_NAME_INFO) std::array<std::byte, 2048> buffer;
    auto *name = reinterpret_cast<FILE_NAME_INFO *>(buffer.data());
    if (!::GetFileInformationByHandleEx(file->value, FileNameInfo, name, sizeof(buffer)) ||
        name->FileNameLength != path.size() * sizeof(wchar_t) ||
        std::memcmp(name->FileName, path.data(), name->FileNameLength) != 0) {
        return std::nullopt;
    }
    return base::ByteCount::bytes(static_cast<std::uint64_t>(info.EndOfFile.QuadPart));
}

base::ByteCount NativeOperations::length(const file_handle &file) {
    LARGE_INTEGER value{};
    if (!::GetFileSizeEx(file->value, &value)) {
        fail(IoFault::length, file->path);
    }
    return base::ByteCount::bytes(static_cast<std::uint64_t>(value.QuadPart));
}

base::ByteCount NativeOperations::read(const file_handle &file, base::ByteOffset at,
                                       std::span<std::uint8_t> bytes) {
    std::lock_guard guard(file->position);
    const auto position = extent(raw(at));
    if (!::SetFilePointerEx(file->value, position, nullptr, FILE_BEGIN)) {
        fail(IoFault::read, file->path);
    }
    DWORD count = 0;
    if (!::ReadFile(file->value, bytes.data(),
                    static_cast<DWORD>(std::min<std::size_t>(bytes.size(), MAXDWORD)), &count,
                    nullptr)) {
        fail(IoFault::read, file->path);
    }
    return base::ByteCount::bytes(count);
}

base::ByteCount NativeOperations::write(const file_handle &file, base::ByteOffset at,
                                        base::ByteView bytes, IoFault operation) {
    std::lock_guard guard(file->position);
    const auto position = extent(raw(at));
    if (!::SetFilePointerEx(file->value, position, nullptr, FILE_BEGIN)) {
        fail(operation, file->path);
    }
    DWORD count = 0;
    if (!::WriteFile(file->value, bytes.data(),
                     static_cast<DWORD>(std::min<std::size_t>(bytes.size(), MAXDWORD)), &count,
                     nullptr)) {
        fail(operation, file->path);
    }
    return base::ByteCount::bytes(count);
}

SyncReport NativeOperations::sync_file(const file_handle &file) {
    if (!::FlushFileBuffers(file->value)) {
        fail(IoFault::sync_file, file->path);
    }
    return {SyncRoute::device_barrier};
}

void NativeOperations::truncate(const file_handle &file, base::ByteCount length) {
    FILE_END_OF_FILE_INFO info{extent(raw(length))};
    if (!::SetFileInformationByHandle(file->value, FileEndOfFileInfo, &info, sizeof(info))) {
        fail(IoFault::truncate, file->path);
    }
}

AllocationReport NativeOperations::allocate(const file_handle &file, base::ByteCount length) {
    FILE_ALLOCATION_INFO info{extent(raw(length))};
    AllocationRoute route = AllocationRoute::storage_reserved;
    if (!::SetFileInformationByHandle(file->value, FileAllocationInfo, &info, sizeof(info))) {
        const auto code = ::GetLastError();
        if (code != ERROR_NOT_SUPPORTED && code != ERROR_INVALID_FUNCTION) {
            fail(IoFault::allocate, file->path, code);
        }
        route = AllocationRoute::length_only_unsupported;
    }
    truncate(file, length);
    return {route};
}

void NativeOperations::make_read_only(const file_handle &file) {
    FILE_BASIC_INFO info{};
    if (!::GetFileInformationByHandleEx(file->value, FileBasicInfo, &info, sizeof(info))) {
        fail(IoFault::make_file_read_only, file->path);
    }
    info.FileAttributes |= FILE_ATTRIBUTE_READONLY;
    if (!::SetFileInformationByHandle(file->value, FileBasicInfo, &info, sizeof(info))) {
        fail(IoFault::make_file_read_only, file->path);
    }
}

PhysicalFile NativeOperations::physical(const file_handle &file) {
    return identify(file->value, file->path);
}

NameCount NativeOperations::names(const file_handle &file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(file->value, &info)) {
        fail(IoFault::name_count, file->path);
    }
    return base::NumberAccess::make<NameCount>(info.nNumberOfLinks);
}

bool NativeOperations::mapped(const file_handle &file) noexcept {
    return file->identity->maps.load() != 0;
}

NativeOperations::lock_handle NativeOperations::lock(const folder_handle &folder,
                                                     const std::filesystem::path &name,
                                                     LockOptions options) {
    auto result = std::make_shared<NativeLock>();
    result->path = folder->path / name;
    result->offset = options.offset;
    const auto read_only = options.access == FileAccess::read_only;
    result->value = ::CreateFileW(result->path.c_str(),
                                  read_only ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE,
                                  shares, nullptr, read_only ? OPEN_EXISTING : OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (result->value == INVALID_HANDLE_VALUE) {
        const auto code = ::GetLastError();
        if (read_only && (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)) {
            throw NotFound(IoSubject::file(result->path));
        }
        fail(IoFault::acquire_lock, result->path, code);
    }
    auto position = result->position();
    if (!::LockFileEx(result->value,
                      LOCKFILE_FAIL_IMMEDIATELY |
                          (options.hold == LockHold::alone ? LOCKFILE_EXCLUSIVE_LOCK : 0),
                      0, 1, 0, &position)) {
        const auto code = ::GetLastError();
        if (code == ERROR_LOCK_VIOLATION) {
            throw LockBusy(IoSubject::file(result->path));
        }
        fail(IoFault::acquire_lock, result->path, code);
    }
    return result;
}

DowngradeReport NativeOperations::share(const lock_handle &owner) {
    auto position = owner->position();
    if (!::UnlockFileEx(owner->value, 0, 1, 0, &position)) {
        fail(IoFault::downgrade_lock, owner->path);
    }
    if (!::LockFileEx(owner->value, LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &position)) {
        fail(IoFault::downgrade_lock, owner->path);
    }
    return {DowngradeRoute::non_atomic};
}

namespace {
struct RegionOwner {
    std::byte *reservation = nullptr;
    std::byte *view = nullptr;
    std::shared_ptr<NativeFile> file;
    std::shared_ptr<IdentityState> identity;

    ~RegionOwner() {
        if (view != nullptr) {
            ::UnmapViewOfFile(view);
        }
        if (reservation != nullptr) {
            ::VirtualFree(reservation, 0, MEM_RELEASE);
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
    SYSTEM_INFO system{};
    ::GetSystemInfo(&system);
    const auto align = std::max<std::uint64_t>(raw(alignment), system.dwAllocationGranularity);
    const auto total = size(count + base::ByteCount::bytes(align));
    auto owner = std::make_shared<RegionOwner>();
    MEM_ADDRESS_REQUIREMENTS requirements{};
    requirements.Alignment = static_cast<SIZE_T>(align);
    MEM_EXTENDED_PARAMETER parameter{};
    parameter.Type = MemExtendedParameterAddressRequirements;
    parameter.Pointer = &requirements;
    owner->reservation = static_cast<std::byte *>(
        ::VirtualAlloc2(nullptr, nullptr, total, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                        PAGE_NOACCESS, &parameter, 1));
    if (owner->reservation == nullptr) {
        fail(IoFault::map, file->path);
    }
    if (!limit.accepts(owner->reservation, count)) {
        throw MappingOutOfRange(limit);
    }
    // Split the owned placeholder, retaining the trailing alignment gap.
    if (!::VirtualFree(owner->reservation, size(count), MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
        fail(IoFault::map, file->path);
    }

    struct Tail {
        void *address;

        ~Tail() {
            if (address != nullptr) {
                ::VirtualFree(address, 0, MEM_RELEASE);
            }
        }
    } tail{owner->reservation + size(count)};

    Handle section;
    section.value = ::CreateFileMappingW(
        file->value, nullptr, access == MappingAccess::read_only ? PAGE_READONLY : PAGE_READWRITE,
        0, 0, nullptr);
    if (section.value == nullptr) {
        fail(IoFault::map, file->path);
    }
    owner->view = static_cast<std::byte *>(::MapViewOfFile3(
        section.value, nullptr, owner->reservation, 0, size(count), MEM_REPLACE_PLACEHOLDER,
        access == MappingAccess::read_only ? PAGE_READONLY : PAGE_READWRITE, nullptr, 0));
    if (owner->view == nullptr) {
        fail(IoFault::map, file->path);
    }
    // The view replaced the first placeholder. Keep the tail in the RAII owner.
    owner->reservation = static_cast<std::byte *>(std::exchange(tail.address, nullptr));
    owner->file = file;
    owner->identity = file->identity;
    ++owner->identity->maps;
    return {owner, owner->view, count};
}

NativeRegion NativeOperations::reserve(base::ByteCount count) {
    if (count.is_zero()) {
        throw BadMappingLength(count);
    }
    auto owner = std::make_shared<RegionOwner>();
    owner->reservation = static_cast<std::byte *>(
        ::VirtualAlloc(nullptr, size(count), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (owner->reservation == nullptr) {
        fail(IoFault::reserve, {});
    }
    return {owner, owner->reservation, count};
}

void NativeOperations::protect(const NativeRegion &region) {
    DWORD previous = 0;
    if (!::VirtualProtect(region.address, size(region.length), PAGE_READONLY, &previous)) {
        fail(IoFault::protect_mapping, {});
    }
}

void NativeOperations::flush(const NativeRegion &region, base::ByteOffset at,
                             base::ByteCount count) {
    if (!count.is_zero() && !::FlushViewOfFile(region.address + raw(at), size(count))) {
        fail(IoFault::sync_mapping, {});
    }
}

base::Uuid NativeOperations::uuid() {
    base::Uuid::Bytes bytes{};
    const auto status = ::BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                                          BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) {
        native_status(IoFault::entropy, status);
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 15) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 63) | 0x80);
    return base::Uuid::from_bytes(bytes);
}

base::Uuid NativeOperations::attempt(const folder_handle &) {
    return uuid();
}

BootIdentity NativeOperations::boot() {
    // Isolated native feasibility route; unavailable queries fail explicitly.
    using Query = LONG(NTAPI *)(ULONG, PVOID, ULONG, PULONG);
    const auto symbol =
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    if (symbol == nullptr) {
        fail(IoFault::boot, {}, ERROR_NOT_SUPPORTED);
    }
    const auto query = std::bit_cast<Query>(symbol);

    struct BootEnvironment {
        GUID identity;
        ULONG firmware;
        ULONGLONG flags;
    } info{};

    ULONG returned = 0;
    constexpr ULONG boot_environment_information = 90;
    const auto status = query(boot_environment_information, &info, sizeof(info), &returned);
    if (status < 0) {
        native_status(IoFault::boot, status);
    }
    if (returned < sizeof(GUID)) {
        fail(IoFault::boot, {}, ERROR_INVALID_DATA);
    }
    return BootIdentity::from_bytes(
        {reinterpret_cast<const std::uint8_t *>(&info.identity), sizeof(info.identity)});
}
} // namespace gyldan::files::detail
