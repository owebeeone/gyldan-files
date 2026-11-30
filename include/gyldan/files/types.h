#pragma once
#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <gyldan/base/byte_quantity.h>
#include <gyldan/base/bytes.h>
#include <gyldan/base/uuid_source.h>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace gyldan::files {
enum class IoFault {
    open_file,
    length,
    read,
    append,
    write_at,
    sync_file,
    truncate,
    allocate,
    physical,
    name_count,
    make_file_read_only,
    open_folder,
    list,
    create_temporary,
    publish_name,
    replace_name,
    sync_folder,
    remove,
    restore_file_guard,
    make_folder,
    map,
    reserve,
    protect_mapping,
    sync_mapping,
    acquire_lock,
    downgrade_lock,
    boot,
    entropy,
    process_tracking
};
enum class NameFault {
    empty,
    zero_in_name,
    not_component,
    dot_name,
    parent_name,
    reserved_temporary_name
};
enum class FileUseFault {
    closed,
    read_only,
    sync_failed,
    outside_length,
    mapped,
    allocation_would_shrink,
    inherited
};
enum class MappingUseFault { closed, sync_failed, outside_length, observer_active };
enum class LockUseFault { not_held, inherited, read_only };
enum class BootIdentityFault { too_long };
enum class InspectionFault { not_append_only };
enum class FaultPlanFault { zero_ordinal, byte_cutoff_not_applicable };
enum class CrashChoiceFault {
    unknown_event,
    outside_effect,
    violates_guarantee,
    inconsistent_effects
};

template <class Reason, class Base = std::logic_error> class Refused : public Base {
  public:
    explicit Refused(Reason reason) : Base("gyldan-files refusal"), reason_(reason) {}

    Reason fault() const noexcept {
        return reason_;
    }

  private:
    Reason reason_;
};

using InvalidName = Refused<NameFault, std::invalid_argument>;
using InvalidFileUse = Refused<FileUseFault>;
using InvalidMappingUse = Refused<MappingUseFault>;
using InvalidLockUse = Refused<LockUseFault>;
using InvalidBootIdentity = Refused<BootIdentityFault, std::invalid_argument>;
using InvalidInspection = Refused<InspectionFault, std::invalid_argument>;
using InvalidFaultPlan = Refused<FaultPlanFault, std::invalid_argument>;
using InvalidCrashChoice = Refused<CrashChoiceFault, std::invalid_argument>;

enum class SubjectKind { file, folder, system };
enum class SystemResource { boot_identity, entropy, process_identity, address_space };

class IoSubject {
  public:
    static IoSubject file(std::filesystem::path path) {
        return {SubjectKind::file, std::move(path), {}};
    }

    static IoSubject folder(std::filesystem::path path) {
        return {SubjectKind::folder, std::move(path), {}};
    }

    static IoSubject system(SystemResource resource) {
        return {SubjectKind::system, {}, resource};
    }

    SubjectKind kind() const noexcept {
        return kind_;
    }

    std::optional<std::reference_wrapper<const std::filesystem::path>> path() const noexcept {
        if (kind_ == SubjectKind::system) {
            return {};
        }
        return std::cref(path_);
    }

    std::optional<SystemResource> system() const noexcept {
        if (kind_ != SubjectKind::system) {
            return {};
        }
        return resource_;
    }

  private:
    IoSubject(SubjectKind kind, std::filesystem::path path, SystemResource resource)
        : kind_(kind), path_(std::move(path)), resource_(resource) {}

    SubjectKind kind_;
    std::filesystem::path path_;
    SystemResource resource_;
};

namespace detail {
inline IoSubject native_subject(IoFault operation, const std::filesystem::path &path) {
    switch (operation) {
    case IoFault::boot:
        return IoSubject::system(SystemResource::boot_identity);
    case IoFault::entropy:
        return IoSubject::system(SystemResource::entropy);
    case IoFault::process_tracking:
        return IoSubject::system(SystemResource::process_identity);
    case IoFault::reserve:
        return IoSubject::system(SystemResource::address_space);
    case IoFault::open_folder:
    case IoFault::list:
    case IoFault::sync_folder:
    case IoFault::make_folder:
        return IoSubject::folder(path);
    default:
        return IoSubject::file(path);
    }
}
} // namespace detail

class IoFailure {
  public:
    IoFailure(IoFault operation, std::error_code error, IoSubject subject)
        : operation_(operation), error_(error), subject_(std::move(subject)) {}

    IoFault fault() const noexcept {
        return operation_;
    }

    std::error_code code() const noexcept {
        return error_;
    }

    const IoSubject &subject() const noexcept {
        return subject_;
    }

  private:
    IoFault operation_;
    std::error_code error_;
    IoSubject subject_;
};

class IoError : public std::runtime_error {
  public:
    explicit IoError(IoFailure failure)
        : std::runtime_error("file operation failed: " + failure.code().message()),
          failure_(std::move(failure)) {}

    IoError(IoFault operation, std::error_code code, IoSubject subject)
        : IoError(IoFailure(operation, code, std::move(subject))) {}

    const IoFailure &failure() const noexcept {
        return failure_;
    }

    IoFault fault() const noexcept {
        return failure_.fault();
    }

    std::error_code code() const noexcept {
        return failure_.code();
    }

    const IoSubject &subject() const noexcept {
        return failure_.subject();
    }

  private:
    IoFailure failure_;
};

template <class Tag> class SubjectError : public std::runtime_error {
  public:
    explicit SubjectError(IoSubject subject)
        : std::runtime_error("file name/lock refused"), subject_(std::move(subject)) {}

    const IoSubject &subject() const noexcept {
        return subject_;
    }

  private:
    IoSubject subject_;
};
using NotFound = SubjectError<struct MissingTag>;
using LockBusy = SubjectError<struct BusyTag>;

enum class FileAccess { read_only, read_write };

struct OpenOptions {
    FileAccess access = FileAccess::read_write;
};
enum class SyncRoute { device_barrier, ordinary_sync_fallback };

struct SyncReport {
    SyncRoute route;
};
enum class DirectoryCreationPolicy { required, allow_best_effort, best_effort_all_filesystems };
enum class NamespaceSyncRoute { directory_barrier, post_name_file_required, best_effort_refs };

struct NamespaceSyncReport {
    NamespaceSyncRoute route;
};
enum class AllocationRoute { storage_reserved, length_only_unsupported };

struct AllocationReport {
    AllocationRoute route;
};
enum class DowngradeRoute { atomic, non_atomic };

struct DowngradeReport {
    DowngradeRoute route;
};
enum class Creation { created, name_taken };
enum class Replacement { replaced, missing, changed };
enum class Removal { removed, absent };
enum class LockHold { alone, shared };
enum class LockStatus { held, released, invalidated, inherited };
struct LockOptions {
    LockHold hold = LockHold::alone;
    base::ByteOffset offset = base::ByteOffset::zero();
    FileAccess access = FileAccess::read_write;
};
enum class MappingAccess { read_only, read_write };

struct ByteRange {
    base::ByteOffset from;
    base::ByteCount count;
};

namespace detail {
struct IdentityAccess;
struct NameAccess;
} // namespace detail

class PhysicalFile {
    friend struct detail::IdentityAccess;
    std::array<std::uint64_t, 4> words_{};

  public:
    friend bool operator==(const PhysicalFile &, const PhysicalFile &) noexcept = default;
    friend auto operator<=>(const PhysicalFile &, const PhysicalFile &) noexcept = default;
};

class ProcessIdentity {
    friend struct detail::IdentityAccess;
    std::array<std::uint64_t, 2> words_{};

  public:
    friend bool operator==(const ProcessIdentity &, const ProcessIdentity &) noexcept = default;
};

namespace detail {
struct IdentityAccess {
    static PhysicalFile physical(std::array<std::uint64_t, 4> words) noexcept {
        PhysicalFile result;
        result.words_ = words;
        return result;
    }

    static ProcessIdentity process(std::array<std::uint64_t, 2> words) noexcept {
        ProcessIdentity result;
        result.words_ = words;
        return result;
    }
};

inline std::uint64_t raw(base::ByteCount n) noexcept {
    return base::NumberAccess::raw(n);
}

inline std::uint64_t raw(base::ByteOffset n) noexcept {
    return base::NumberAccess::raw(n);
}

inline std::uint64_t raw(base::Alignment n) noexcept {
    return base::NumberAccess::raw(n);
}

inline std::size_t size(base::ByteCount n) {
    const auto value = raw(n);
    if (value > std::numeric_limits<std::size_t>::max()) {
        throw base::InvalidArgument(base::ArgumentFault::result_does_not_fit);
    }
    return static_cast<std::size_t>(value);
}
} // namespace detail

template <class Tag> class Quantity : public base::TypedNumber<Quantity<Tag>, std::uint64_t> {
  public:
    static constexpr Quantity at(std::uint64_t n) noexcept {
        return Quantity(n);
    }

  private:
    friend struct base::NumberAccess;

    constexpr explicit Quantity(std::uint64_t n) noexcept
        : base::TypedNumber<Quantity<Tag>, std::uint64_t>(n) {}

    static constexpr Quantity from_representation(std::uint64_t n) noexcept {
        return at(n);
    }
};

class FailureOrdinal : public base::TypedNumber<FailureOrdinal, std::uint64_t> {
  public:
    static FailureOrdinal at(std::uint64_t n) {
        if (n == 0) {
            throw InvalidFaultPlan(FaultPlanFault::zero_ordinal);
        }
        return FailureOrdinal(n);
    }

  private:
    friend struct base::NumberAccess;

    explicit FailureOrdinal(std::uint64_t n) noexcept : TypedNumber(n) {}

    static FailureOrdinal from_representation(std::uint64_t n) {
        return at(n);
    }
};

class NameCount : public base::TypedNumber<NameCount, std::uint64_t> {
  public:
    static constexpr NameCount none() noexcept {
        return NameCount(0);
    }

    static constexpr NameCount one() noexcept {
        return NameCount(1);
    }

    constexpr bool is_one() const noexcept {
        return raw() == 1;
    }

    constexpr bool has_other_names() const noexcept {
        return raw() > 1;
    }

  private:
    friend struct base::NumberAccess;

    constexpr explicit NameCount(std::uint64_t n) noexcept : TypedNumber(n) {}

    static constexpr NameCount from_representation(std::uint64_t n) noexcept {
        return NameCount(n);
    }
};
using IoEventId = Quantity<struct IoEventTag>;

class AddressLimit {
  public:
    static AddressLimit none() noexcept {
        return {};
    }

    static AddressLimit below(const void *end) noexcept {
        AddressLimit result;
        result.end_ = reinterpret_cast<std::uintptr_t>(end);
        return result;
    }

    bool accepts(const void *start, base::ByteCount count) const noexcept {
        const auto address = reinterpret_cast<std::uintptr_t>(start);
        return !end_ || (address < *end_ && detail::raw(count) <= *end_ - address);
    }

  private:
    std::optional<std::uintptr_t> end_;
};

class BadMappingLength : public std::invalid_argument {
  public:
    explicit BadMappingLength(base::ByteCount count)
        : std::invalid_argument("mapping length"), count_(count) {}

    base::ByteCount requested() const noexcept {
        return count_;
    }

    base::ByteCount unit() const noexcept {
        return base::ByteCount::kibibytes(64);
    }

  private:
    base::ByteCount count_;
};

class MappingOutOfRange : public std::runtime_error {
  public:
    explicit MappingOutOfRange(AddressLimit limit)
        : std::runtime_error("mapping address limit"), limit_(limit) {}

    AddressLimit limit() const noexcept {
        return limit_;
    }

  private:
    AddressLimit limit_;
};

class BootIdentity {
  public:
    static base::ByteCount largest() noexcept {
        return base::ByteCount::bytes(64);
    }

    static BootIdentity none() noexcept {
        return {};
    }

    static BootIdentity from_bytes(base::ByteView bytes) {
        if (bytes.size() > 64) {
            throw InvalidBootIdentity(BootIdentityFault::too_long);
        }
        BootIdentity value;
        std::copy(bytes.begin(), bytes.end(), value.bytes_.begin());
        value.length_ = bytes.size();
        return value;
    }

    base::ByteView bytes() const noexcept {
        return {bytes_.data(), length_};
    }

    bool is_none() const noexcept {
        return length_ == 0;
    }

    friend bool operator==(const BootIdentity &, const BootIdentity &) noexcept = default;

  private:
    std::array<std::uint8_t, 64> bytes_{};
    std::size_t length_ = 0;
};
enum class EntryPresence { present, absent, unknown };
enum class EntryDurability { confirmed, unknown };

struct EntryObservation {
    EntryPresence presence = EntryPresence::unknown;
    EntryDurability durability = EntryDurability::unknown;
    std::optional<PhysicalFile> observed_identity;
};

struct CreationObservation {
    IoSubject attempted;
    std::optional<PhysicalFile> attempted_identity;
    EntryObservation temporary;
    EntryObservation final_name;
};

struct ReplacementReport {
    Replacement outcome;
    std::optional<PhysicalFile> installed;
};

struct TemporaryFileObservation {
    IoSubject attempted;
    std::optional<PhysicalFile> attempted_identity;
    EntryObservation temporary;
};

class TemporaryFileFailed : public std::runtime_error {
    std::exception_ptr primary_;
    std::vector<IoFailure> failures_;
    TemporaryFileObservation observed_;

  public:
    TemporaryFileFailed(std::exception_ptr primary, std::vector<IoFailure> failures,
                        TemporaryFileObservation observed)
        : std::runtime_error("temporary file operation failed"), primary_(std::move(primary)),
          failures_(std::move(failures)), observed_(std::move(observed)) {}

    std::exception_ptr primary() const noexcept {
        return primary_;
    }

    std::span<const IoFailure> cleanup_failures() const noexcept {
        return failures_;
    }

    const TemporaryFileObservation &observation() const noexcept {
        return observed_;
    }
};

struct ReplacementObservation {
    IoSubject attempted;
    PhysicalFile expected;
    std::optional<PhysicalFile> attempted_identity;
    EntryObservation temporary;
    EntryObservation final_name;
};

class ReplacementFailed : public std::runtime_error {
    std::exception_ptr primary_;
    std::vector<IoFailure> failures_;
    ReplacementObservation observed_;

  public:
    ReplacementFailed(std::exception_ptr primary, std::vector<IoFailure> failures,
                      ReplacementObservation observed)
        : std::runtime_error("file replacement failed"), primary_(std::move(primary)),
          failures_(std::move(failures)), observed_(std::move(observed)) {}

    std::exception_ptr primary() const noexcept {
        return primary_;
    }

    std::span<const IoFailure> cleanup_failures() const noexcept {
        return failures_;
    }

    const ReplacementObservation &observation() const noexcept {
        return observed_;
    }
};

class CreationFailed : public std::runtime_error {
  public:
    CreationFailed(std::exception_ptr primary, std::vector<IoFailure> failures,
                   CreationObservation observed)
        : std::runtime_error("file creation failed"), primary_(primary),
          failures_(std::move(failures)), observed_(std::move(observed)) {}

    std::exception_ptr primary() const noexcept {
        return primary_;
    }

    std::span<const IoFailure> cleanup_failures() const noexcept {
        return failures_;
    }

    const CreationObservation &observation() const noexcept {
        return observed_;
    }

  private:
    std::exception_ptr primary_;
    std::vector<IoFailure> failures_;
    CreationObservation observed_;
};

class CleanupFailed : public std::runtime_error {
  public:
    CleanupFailed(std::exception_ptr primary, std::vector<IoFailure> failures, IoSubject subject,
                  EntryObservation observation)
        : std::runtime_error("cleanup failed"), primary_(primary), failures_(std::move(failures)),
          subject_(std::move(subject)), observation_(observation) {}

    std::exception_ptr primary() const noexcept {
        return primary_;
    }

    std::span<const IoFailure> cleanup_failures() const noexcept {
        return failures_;
    }

    const IoSubject &subject() const noexcept {
        return subject_;
    }

    const EntryObservation &observation() const noexcept {
        return observation_;
    }

  private:
    std::exception_ptr primary_;
    std::vector<IoFailure> failures_;
    IoSubject subject_;
    EntryObservation observation_;
};
} // namespace gyldan::files
