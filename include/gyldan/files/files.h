#pragma once
#include <condition_variable>
#include <gyldan/files/append_file.h>
#include <gyldan/files/detail/native.h>
#include <gyldan/files/memory.h>

namespace gyldan::files {
using DiskFile = BasicFile<detail::NativeOperations>;
using DiskFolder = BasicFolder<detail::NativeOperations>;
using DiskFolders = BasicFolders<detail::NativeOperations>;
using DiskLock = BasicLock<detail::NativeOperations>;

namespace detail {
struct ObserverState {
    std::mutex mutex;
    std::function<void(base::ByteOffset, base::ByteCount)> callback;
};
} // namespace detail

class ObserverRegistration {
    template <class> friend class BasicMapping;
    std::shared_ptr<detail::ObserverState> state_;

    explicit ObserverRegistration(std::shared_ptr<detail::ObserverState> state)
        : state_(std::move(state)) {}

  public:
    ObserverRegistration(ObserverRegistration &&) noexcept = default;

    ObserverRegistration &operator=(ObserverRegistration &&other) noexcept {
        if (this != &other) {
            reset();
            state_ = std::move(other.state_);
        }
        return *this;
    }

    ObserverRegistration(const ObserverRegistration &) = delete;
    ObserverRegistration &operator=(const ObserverRegistration &) = delete;

    ~ObserverRegistration() {
        reset();
    }

    void reset() noexcept {
        if (state_) {
            std::lock_guard guard(state_->mutex);
            state_->callback = {};
        }
        state_.reset();
    }

    bool active() const noexcept {
        if (!state_) {
            return false;
        }
        std::lock_guard guard(state_->mutex);
        return static_cast<bool>(state_->callback);
    }
};
template <class Observer>
concept DurableObserver =
    requires(Observer &observer, base::ByteOffset from, base::ByteCount count) {
        { observer.made_durable(from, count) } noexcept -> std::same_as<void>;
    };

template <class Ops> class BasicMapping {
    struct State {
        typename Ops::region_handle region;
        std::shared_ptr<typename BasicFile<Ops>::State> file;
        MappingAccess access;
        bool poisoned = false;
        std::shared_ptr<detail::ObserverState> observer = std::make_shared<detail::ObserverState>();

        ~State() {
            std::lock_guard guard(observer->mutex);
            observer->callback = {};
        }
    };

    std::unique_ptr<State> state_;

    explicit BasicMapping(std::unique_ptr<State> state) : state_(std::move(state)) {}

  public:
    BasicMapping(BasicMapping &&) noexcept = default;
    BasicMapping &operator=(BasicMapping &&) noexcept = default;
    BasicMapping(const BasicMapping &) = delete;
    BasicMapping &operator=(const BasicMapping &) = delete;

    static constexpr base::ByteCount unit() noexcept {
        return base::ByteCount::kibibytes(64);
    }

    static BasicMapping map(BasicFile<Ops> &file, base::Alignment alignment, MappingAccess access,
                            AddressLimit limit = AddressLimit::none()) {
        auto &original = file.checked();
        GYLDAN_LOG_DEBUG(original.logger, "file.map_requested", "file",
                         diagnostic_path(original.subject.path()->get()), "file_access",
                         original.access, "mapping_access", access);
        std::lock_guard guard(original.sync_mutex);
        const auto length = Ops::length(original.native);
        if (length.is_zero() || !length.is_multiple_of(unit())) {
            throw BadMappingLength(length);
        }
        if (original.poisoned) {
            throw InvalidFileUse(FileUseFault::sync_failed);
        }
        if (access == MappingAccess::read_write && original.access == FileAccess::read_only) {
            throw InvalidFileUse(FileUseFault::read_only);
        }
        auto state = std::make_unique<State>();
        state->file = file.state_;
        state->access = access;
        try {
            state->region = Ops::map_file(original.native, alignment, access, limit);
        } catch (const IoError &error) {
            GYLDAN_LOG_ERROR(original.logger, "file.map_failed", "file",
                             diagnostic_path(original.subject.path()->get()), "file_access",
                             original.access, "mapping_access", access, "os_error",
                             error.code().value(), "error_category",
                             error.code().category().name());
            throw;
        }
        return BasicMapping(std::move(state));
    }

    std::byte *base() const noexcept {
        return state_->region.address;
    }

    base::ByteCount length() const noexcept {
        return state_->region.length;
    }

    MappingAccess access() const noexcept {
        return state_->access;
    }

    SyncReport make_durable(base::ByteOffset from, base::ByteCount count) {
        if (!state_) {
            throw InvalidMappingUse(MappingUseFault::closed);
        }
        if (detail::raw(from + count) > detail::raw(length())) {
            throw InvalidMappingUse(MappingUseFault::outside_length);
        }
        auto &file = *state_->file;
        if (file.process != Ops::process()) {
            throw InvalidFileUse(FileUseFault::inherited);
        }
        std::lock_guard guard(file.sync_mutex);
        if (state_->poisoned || file.poisoned) {
            throw InvalidMappingUse(MappingUseFault::sync_failed);
        }
        SyncReport report{SyncRoute::device_barrier};
        GYLDAN_LOG_DEBUG(file.logger, "file.mapping_sync_requested", "file",
                         diagnostic_path(file.subject.path()->get()), "file_access", file.access,
                         "mapping_access", state_->access, "offset", detail::raw(from), "length",
                         detail::raw(count));
        try {
            Ops::flush(state_->region, from, count);
            try {
                report = Ops::sync_file(file.native);
            } catch (const IoError &) {
                file.poisoned = true;
                throw;
            }
        } catch (const IoError &error) {
            state_->poisoned = true;
            GYLDAN_LOG_ERROR(file.logger, "file.mapping_sync_failed", "file",
                             diagnostic_path(file.subject.path()->get()), "file_access",
                             file.access, "mapping_access", state_->access, "operation",
                             error.fault(), "offset", detail::raw(from), "length",
                             detail::raw(count), "os_error", error.code().value(), "error_category",
                             error.code().category().name());
            throw IoError(error.fault(), error.code(), file.subject);
        }
        GYLDAN_LOG_DEBUG(file.logger, "file.mapping_sync_completed", "file",
                         diagnostic_path(file.subject.path()->get()), "route", report.route);
        std::lock_guard callback(state_->observer->mutex);
        if (state_->observer->callback) {
            state_->observer->callback(from, count);
        }
        return report;
    }

    SyncReport make_durable() {
        return make_durable(base::ByteOffset::zero(), length());
    }

    void make_read_only() {
        if (!state_) {
            throw InvalidMappingUse(MappingUseFault::closed);
        }
        try {
            Ops::protect(state_->region);
        } catch (const IoError &error) {
            GYLDAN_LOG_ERROR(state_->file->logger, "file.mapping_protect_failed", "file",
                             diagnostic_path(state_->file->subject.path()->get()), "os_error",
                             error.code().value(), "error_category",
                             error.code().category().name());
            throw IoError(error.fault(), error.code(), state_->file->subject);
        }
        state_->access = MappingAccess::read_only;
    }

    template <DurableObserver Observer>
    [[nodiscard]] ObserverRegistration report_durable_to(Observer &observer) {
        std::lock_guard guard(state_->observer->mutex);
        if (state_->observer->callback) {
            throw InvalidMappingUse(MappingUseFault::observer_active);
        }
        state_->observer->callback = [&observer](base::ByteOffset at,
                                                 base::ByteCount count) noexcept {
            observer.made_durable(at, count);
        };
        return ObserverRegistration(state_->observer);
    }
};

using Mapping = BasicMapping<detail::NativeOperations>;

class Reservation {
    detail::NativeRegion region_;

    explicit Reservation(detail::NativeRegion region) : region_(std::move(region)) {}

  public:
    Reservation(Reservation &&) noexcept = default;
    Reservation &operator=(Reservation &&) noexcept = default;
    Reservation(const Reservation &) = delete;
    Reservation &operator=(const Reservation &) = delete;

    static Reservation reserve(base::ByteCount size) {
        return Reservation(detail::NativeOperations::reserve(size));
    }

    std::byte *base() const noexcept {
        return region_.address;
    }

    base::ByteCount size() const noexcept {
        return region_.length;
    }
};

struct SystemBoot {
    static BootIdentity current() {
        return detail::NativeOperations::boot();
    }
};

struct SystemProcess {
    static ProcessIdentity current() {
        return detail::NativeOperations::process();
    }
};

struct SystemUuidSource {
    base::Uuid next() {
        return detail::NativeOperations::uuid();
    }
};
template <class B>
concept BootSource = requires(const B &source) {
    { source.current() } -> std::same_as<BootIdentity>;
};
template <class P>
concept ProcessSource = requires(const P &source) {
    { source.current() } -> std::same_as<ProcessIdentity>;
};

class FixedBoot {
    BootIdentity value_;
    bool fail_ = false;

  public:
    explicit FixedBoot(BootIdentity value) : value_(value) {}

    BootIdentity current() const {
        if (fail_) {
            throw IoError(IoFault::boot, std::make_error_code(std::errc::io_error),
                          IoSubject::system(SystemResource::boot_identity));
        }
        return value_;
    }

    void set(BootIdentity value) {
        value_ = value;
    }

    void fail() noexcept {
        fail_ = true;
    }

    void heal() noexcept {
        fail_ = false;
    }
};

class ScriptedUuidSource {
    std::vector<base::Uuid> values_;
    std::size_t next_ = 0;
    FaultSchedule faults_;

  public:
    explicit ScriptedUuidSource(std::vector<base::Uuid> values) : values_(std::move(values)) {}

    FaultSchedule &faults() noexcept {
        return faults_;
    }

    base::Uuid next() {
        const auto failure = faults_.next(IoFault::entropy);
        if (failure.code) {
            throw IoError(IoFault::entropy, failure.code,
                          IoSubject::system(SystemResource::entropy));
        }
        if (next_ == values_.size()) {
            throw IoError(IoFault::entropy, std::make_error_code(std::errc::no_buffer_space),
                          IoSubject::system(SystemResource::entropy));
        }
        return values_[next_++];
    }
};

class FixedProcess {
    ProcessIdentity value_;
    std::uint64_t forks_ = 0;

  public:
    static FixedProcess identified_by(base::Uuid uuid) {
        std::uint64_t identity = 0;
        for (const auto byte : uuid.bytes()) {
            identity = identity * 131 + byte;
        }
        FixedProcess source;
        source.value_ = detail::IdentityAccess::process({identity, 0});
        return source;
    }

    ProcessIdentity current() const noexcept {
        return value_;
    }

    void set(ProcessIdentity value) noexcept {
        value_ = value;
    }

    void simulate_fork() noexcept {
        value_ = detail::IdentityAccess::process({1, ++forks_});
    }
};
template <class F>
concept File = requires(F &file, const F &reader, base::ByteView bytes, base::ByteOffset at,
                        base::ByteCount count) {
    { reader.length() } -> std::same_as<base::ByteCount>;
    { reader.read(at, count) } -> std::same_as<base::Bytes>;
    { file.append(bytes) } -> std::same_as<void>;
    { file.write_at(at, bytes) } -> std::same_as<void>;
    { file.sync() } -> std::same_as<SyncReport>;
    { file.truncate(count) } -> std::same_as<void>;
    { file.allocate(count) } -> std::same_as<AllocationReport>;
    { file.make_read_only() } -> std::same_as<void>;
    { reader.physical() } -> std::same_as<PhysicalFile>;
    { reader.names() } -> std::same_as<NameCount>;
};
template <class L>
concept FileLock = std::constructible_from<L, const typename L::name_type &> && requires(L &lock) {
    { lock.hold() } -> std::same_as<LockHold>;
    { lock.make_shared() } -> std::same_as<DowngradeReport>;
};
template <class F>
concept PinnableFile = File<F> && requires(const F &file) {
    { file.pin() } -> std::same_as<F>;
};
template <class D>
concept Folder = File<typename D::file> && FileLock<typename D::lock> &&
                 requires(D &folder, const D &reader, FileName name, TemporaryName temporary) {
                     { folder.open(name) } -> std::same_as<typename D::file>;
                     { folder.open(temporary) } -> std::same_as<typename D::file>;
                     { reader.physical(temporary) } -> std::same_as<PhysicalFile>;
                     { reader.leftovers() } -> std::same_as<std::vector<Leftover>>;
                     {
                         folder.create(name, [](typename D::file &) {})
                     } -> std::same_as<Creation>;
                     { folder.sync() } -> std::same_as<NamespaceSyncReport>;
                     { folder.entries() } -> std::same_as<std::vector<FileName>>;
                 };
template <class F>
concept Folders = Folder<typename F::folder> && requires(F &folders, FolderPath path) {
    { folders.open(path) } -> std::same_as<typename F::folder>;
    { folders.make(path) } -> std::same_as<typename F::folder>;
};
template <class D>
concept ReplaceableFolder = Folder<D> && requires(D &folder, FileName name, PhysicalFile expected) {
    {
        folder.replace(name, expected, [](typename D::file &) {})
    } -> std::same_as<ReplacementReport>;
};
template <class D>
concept TemporaryFolder = Folder<D> && requires(D &folder, FileName target) {
    {
        folder.with_temporary_file(target, [](typename D::file &) {})
    } -> std::same_as<void>;
};
} // namespace gyldan::files
