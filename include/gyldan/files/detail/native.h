#pragma once
#include <gyldan/files/basic_folder.h>
#include <memory>

namespace gyldan::files::detail {
struct NativeFile;
struct NativeFolder;
struct NativeLock;

enum class IdentityPruning { unchanged, pruned };

struct NativeRegion {
    std::shared_ptr<void> owner;
    std::byte *address = nullptr;
    base::ByteCount length = base::ByteCount::zero();
};

struct NativeOperations {
    static constexpr bool copyable = false;
    static constexpr DowngradeRoute downgrade_route = DowngradeRoute::non_atomic;
    using region_handle = NativeRegion;
    using file_handle = std::shared_ptr<NativeFile>;
    using folder_handle = std::shared_ptr<NativeFolder>;
    using lock_handle = std::shared_ptr<NativeLock>;

    struct environment {
        static environment make() {
            return {};
        }
    };

    static ProcessIdentity process();
    static std::uint64_t process_number() noexcept;
    static file_handle open_append(const std::filesystem::path &);
    static base::ByteCount append_once(const file_handle &, base::ByteView);
    static base::Uuid attempt(const folder_handle &);
    static base::Uuid uuid();
    static BootIdentity boot();
    static std::filesystem::path absolute(const environment &, const std::filesystem::path &);
    static folder_handle open_folder(const environment &, const std::filesystem::path &);
    static Creation mkdir(const environment &, const std::filesystem::path &);
    static IoSubject subject(const folder_handle &, const std::filesystem::path &);
    static std::vector<std::filesystem::path> entries(const folder_handle &);
    static IdentityPruning prune_expired_identities();
    static file_handle open_file(const folder_handle &, const std::filesystem::path &, OpenOptions);
    static file_handle create_file(const folder_handle &, const std::filesystem::path &);
    static Creation publish(const folder_handle &, const std::filesystem::path &,
                            const std::filesystem::path &);
    static Replacement replace(const folder_handle &, const std::filesystem::path &,
                               const std::filesystem::path &, PhysicalFile, const file_handle &);
    static Removal remove(const folder_handle &, const std::filesystem::path &);
    static NamespaceSyncReport sync_folder(const folder_handle &);
    static NamespaceSyncReport
    sync_directory(const folder_handle &,
                   DirectoryCreationPolicy = DirectoryCreationPolicy::required);
    static base::ByteCount length(const file_handle &);
    static std::optional<base::ByteCount> named_length(const file_handle &);
    static base::ByteCount read(const file_handle &, base::ByteOffset, std::span<std::uint8_t>);
    static base::ByteCount write(const file_handle &, base::ByteOffset, base::ByteView, IoFault);
    static SyncReport sync_file(const file_handle &);
    static void truncate(const file_handle &, base::ByteCount);
    static AllocationReport allocate(const file_handle &, base::ByteCount);
    static void make_read_only(const file_handle &);
    static PhysicalFile physical(const file_handle &);
    static NameCount names(const file_handle &);
    static bool mapped(const file_handle &) noexcept;
    static lock_handle lock(const folder_handle &, const std::filesystem::path &, LockOptions);
    static DowngradeReport share(const lock_handle &);
    static NativeRegion map_file(const file_handle &, base::Alignment, MappingAccess, AddressLimit);
    static NativeRegion reserve(base::ByteCount);
    static void protect(const NativeRegion &);
    static void flush(const NativeRegion &, base::ByteOffset, base::ByteCount);
};
} // namespace gyldan::files::detail
