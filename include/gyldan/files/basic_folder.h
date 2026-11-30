#pragma once
#include <functional>
#include <limits>
#include <gyldan/files/basic_file.h>

namespace gyldan::files {
template <class Ops> class BasicLock;

namespace detail {
inline bool directory_sync_unavailable(const IoError &error) {
    const auto code = error.code();
    // A filesystem may report EINVAL for sync on an otherwise valid directory.
    return error.fault() == IoFault::sync_folder &&
           (code == std::errc::operation_not_supported || code == std::errc::not_supported ||
            code == std::errc::function_not_supported || code == std::errc::invalid_argument);
}
} // namespace detail

template <class Folder> class LockName {
    template <class> friend class BasicLock;
    Folder folder_;
    FileName name_;

  public:
    LockName(Folder &folder, FileName name) : folder_(folder), name_(std::move(name)) {}
};

template <class Ops> class BasicFolder {
    friend class BasicFolders<Ops>;
    friend class BasicLock<Ops>;
    typename Ops::folder_handle native_;
    log::Channel logger_;
    bool best_effort_sync_ = false;

    explicit BasicFolder(typename Ops::folder_handle native, bool best_effort_sync = false)
        : native_(std::move(native)), best_effort_sync_(best_effort_sync) {}

    EntryObservation observe(const std::filesystem::path &name) const noexcept {
        try {
            auto item = Ops::open_file(native_, name, {FileAccess::read_only});
            return {EntryPresence::present, EntryDurability::unknown, Ops::physical(item)};
        } catch (const NotFound &) {
            return {EntryPresence::absent, EntryDurability::unknown, {}};
        } catch (...) {
            return {};
        }
    }

  public:
    using file = BasicFile<Ops>;
    using lock = BasicLock<Ops>;

    BasicFolder with_logger(log::Channel logger) const {
        auto result = *this;
        result.logger_ = std::move(logger);
        return result;
    }

    log::Channel logger() const {
        return logger_;
    }

    std::vector<FileName> entries() const {
        std::vector<FileName> result;
        for (const auto &name : Ops::entries(native_)) {
            if (!detail::staging_target(name)) {
                result.push_back(FileName::from_native(name));
            }
        }
        return result;
    }

    void prune_expired_identities() const
        requires requires { Ops::prune_expired_identities(); }
    {
        Ops::prune_expired_identities();
    }

    std::vector<Leftover> leftovers() const {
        std::vector<Leftover> result;
        for (const auto &name : Ops::entries(native_)) {
            if (auto target = detail::staging_target(name)) {
                result.push_back(
                    {detail::NameAccess::temporary(name), FileName::from_native(*target)});
            }
        }
        return result;
    }

    file open(const FileName &name, OpenOptions options = {}) {
        GYLDAN_LOG_DEBUG(logger_, "file.open_requested", "file", diagnostic_path(name.native()),
                         "access", options.access);
        try {
            auto result = file(Ops::open_file(native_, name.native(), options),
                               Ops::subject(native_, name.native()), options.access, logger_);
            GYLDAN_LOG_DEBUG(logger_, "file.open_completed", "file", diagnostic_path(name.native()),
                             "access", options.access);
            return result;
        } catch (const IoError &error) {
            GYLDAN_LOG_ERROR(logger_, "file.open_failed", "file", diagnostic_path(name.native()),
                             "access", options.access, "os_error", error.code().value(),
                             "error_category", error.code().category().name());
            throw;
        }
    }

    file open(const TemporaryName &name) {
        return file(Ops::open_file(native_, name.native(), {FileAccess::read_only}),
                    Ops::subject(native_, name.native()), FileAccess::read_only, logger_);
    }

    PhysicalFile physical(const TemporaryName &name) const {
        return Ops::physical(Ops::open_file(native_, name.native(), {FileAccess::read_only}));
    }

    template <class Prepare>
        requires std::invocable<Prepare &, file &> &&
                 (!std::is_reference_v<std::invoke_result_t<Prepare &, file &>>) &&
                 (std::is_void_v<std::invoke_result_t<Prepare &, file &>> ||
                  std::move_constructible<std::invoke_result_t<Prepare &, file &>>)
    std::invoke_result_t<Prepare &, file &> with_temporary_file(const FileName &target,
                                                                Prepare &&prepare) {
        auto temporary = detail::NameAccess::create(target, Ops::attempt(native_));
        auto candidate =
            file(Ops::create_file(native_, temporary.native()),
                 Ops::subject(native_, temporary.native()), FileAccess::read_write, logger_);
        std::optional<PhysicalFile> identity;
        std::optional<typename Ops::file_handle> ownership;
        bool cleanup_attempted = false;
        const auto unlink_owned = [&] {
            cleanup_attempted = true;
            const auto observed = observe(temporary.native());
            if (observed.presence == EntryPresence::absent) {
                return;
            }
            if (!identity || observed.presence != EntryPresence::present ||
                observed.observed_identity != identity) {
                throw IoError(IoFault::remove,
                              std::make_error_code(std::errc::state_not_recoverable),
                              Ops::subject(native_, temporary.native()));
            }
            Ops::remove(native_, temporary.native());
        };
        try {
            identity = candidate.physical();
            ownership.emplace(Ops::open_file(native_, temporary.native(), {FileAccess::read_only}));
            if (Ops::physical(*ownership) != identity) {
                throw IoError(IoFault::open_file,
                              std::make_error_code(std::errc::state_not_recoverable),
                              Ops::subject(native_, temporary.native()));
            }
            // The callback may move candidate into its result. Cleanup uses
            // its own physical pin and identity, never the moved-from handle.
            if constexpr (std::is_void_v<std::invoke_result_t<Prepare &, file &>>) {
                std::invoke(prepare, candidate);
                unlink_owned();
            } else {
                auto result = std::invoke(prepare, candidate);
                unlink_owned();
                return result;
            }
        } catch (...) {
            const auto primary = std::current_exception();
            std::vector<IoFailure> cleanup;
            if (!cleanup_attempted) {
                try {
                    unlink_owned();
                } catch (const IoError &error) {
                    cleanup.push_back(error.failure());
                } catch (const CleanupFailed &error) {
                    try {
                        std::rethrow_exception(error.primary());
                    } catch (const IoError &first) {
                        cleanup.push_back(first.failure());
                    }
                    for (const auto &failure : error.cleanup_failures()) {
                        cleanup.push_back(failure);
                    }
                }
            }
            throw TemporaryFileFailed(
                primary, std::move(cleanup),
                {Ops::subject(native_, temporary.native()), identity, observe(temporary.native())});
        }
    }

    template <class Prepare>
        requires std::same_as<std::invoke_result_t<Prepare &, file &>, void>
    Creation create(const FileName &name, Prepare &&prepare) {
        auto temporary = detail::NameAccess::create(name, Ops::attempt(native_));
        auto candidate =
            file(Ops::create_file(native_, temporary.native()),
                 Ops::subject(native_, temporary.native()), FileAccess::read_write, logger_);
        bool published = false;
        std::optional<PhysicalFile> identity;
        bool removed_durably = false;
        try {
            identity = candidate.physical();
            std::invoke(prepare, candidate);
            candidate.sync();
            if (Ops::publish(native_, temporary.native(), name.native()) == Creation::name_taken) {
                Ops::remove(native_, temporary.native());
                sync();
                return Creation::name_taken;
            }
            published = true;
            if (sync().route == NamespaceSyncRoute::post_name_file_required) {
                candidate.sync();
            }
            return Creation::created;
        } catch (...) {
            const auto primary = std::current_exception();
            std::vector<IoFailure> cleanup;
            const auto &owned = published ? name.native() : temporary.native();
            try {
                const auto observed = observe(owned);
                if (observed.presence == EntryPresence::present &&
                    observed.observed_identity == identity) {
                    Ops::remove(native_, owned);
                    removed_durably = sync().route == NamespaceSyncRoute::directory_barrier;
                } else if (observed.presence != EntryPresence::absent) {
                    cleanup.emplace_back(IoFault::remove,
                                         std::make_error_code(std::errc::state_not_recoverable),
                                         Ops::subject(native_, owned));
                }
            } catch (const IoError &error) {
                cleanup.push_back(error.failure());
            } catch (const CleanupFailed &error) {
                try {
                    std::rethrow_exception(error.primary());
                } catch (const IoError &first) {
                    cleanup.push_back(first.failure());
                }
                for (const auto &failure : error.cleanup_failures()) {
                    cleanup.push_back(failure);
                }
            }
            CreationObservation observed{Ops::subject(native_, name.native()), identity,
                                         observe(temporary.native()), observe(name.native())};
            if (removed_durably) {
                (published ? observed.final_name : observed.temporary).durability =
                    EntryDurability::confirmed;
            }
            throw CreationFailed(primary, std::move(cleanup), std::move(observed));
        }
    }

    Removal remove(const FileName &name) {
        return Ops::remove(native_, name.native());
    }

    template <class Prepare>
        requires std::same_as<std::invoke_result_t<Prepare &, file &>, void>
    ReplacementReport replace(const FileName &name, PhysicalFile expected, Prepare &&prepare) {
        // The caller owns namespace exclusion. This is an expected-identity
        // check, not a portable CAS against noncooperating external renames.
        std::optional<file> prior;
        try {
            prior.emplace(open(name, {FileAccess::read_only}));
            if (prior->physical() != expected) {
                return {Replacement::changed, {}};
            }
        } catch (const NotFound &) {
            return {Replacement::missing, {}};
        }
        auto temporary = detail::NameAccess::create(name, Ops::attempt(native_));
        auto candidate =
            file(Ops::create_file(native_, temporary.native()),
                 Ops::subject(native_, temporary.native()), FileAccess::read_write, logger_);
        std::optional<PhysicalFile> identity;
        bool removed_durably = false;
        try {
            identity = candidate.physical();
            std::invoke(prepare, candidate);
            candidate.sync();
            const auto outcome = Ops::replace(native_, temporary.native(), name.native(), expected,
                                              candidate.checked().native);
            if (outcome != Replacement::replaced) {
                const auto owned = observe(temporary.native());
                if (owned.presence != EntryPresence::present ||
                    owned.observed_identity != identity) {
                    throw IoError(IoFault::remove,
                                  std::make_error_code(std::errc::state_not_recoverable),
                                  Ops::subject(native_, temporary.native()));
                }
                Ops::remove(native_, temporary.native());
                removed_durably = sync().route == NamespaceSyncRoute::directory_barrier;
                return {outcome, {}};
            }
            if (sync().route == NamespaceSyncRoute::post_name_file_required) {
                candidate.sync();
            }
            return {Replacement::replaced, identity};
        } catch (...) {
            const auto primary = std::current_exception();
            std::vector<IoFailure> cleanup;
            // Never remove/reinstall the final name. A failed barrier may
            // follow a visible atomic replacement with unknown durability.
            try {
                const auto owned = observe(temporary.native());
                if (owned.presence == EntryPresence::present &&
                    owned.observed_identity == identity) {
                    Ops::remove(native_, temporary.native());
                    removed_durably = sync().route == NamespaceSyncRoute::directory_barrier;
                } else if (owned.presence != EntryPresence::absent) {
                    cleanup.emplace_back(IoFault::remove,
                                         std::make_error_code(std::errc::state_not_recoverable),
                                         Ops::subject(native_, temporary.native()));
                }
            } catch (const IoError &error) {
                cleanup.push_back(error.failure());
            } catch (const CleanupFailed &error) {
                try {
                    std::rethrow_exception(error.primary());
                } catch (const IoError &first) {
                    cleanup.push_back(first.failure());
                }
                for (const auto &failure : error.cleanup_failures()) {
                    cleanup.push_back(failure);
                }
            }
            ReplacementObservation observed{Ops::subject(native_, name.native()), expected,
                                            identity, observe(temporary.native()),
                                            observe(name.native())};
            if (removed_durably) {
                observed.temporary.durability = EntryDurability::confirmed;
            }
            throw ReplacementFailed(primary, std::move(cleanup), std::move(observed));
        }
    }

    Removal remove(const TemporaryName &name) {
        return Ops::remove(native_, name.native());
    }

    NamespaceSyncReport sync() {
        try {
            return Ops::sync_folder(native_);
        } catch (const IoError &error) {
            if (!best_effort_sync_ || !detail::directory_sync_unavailable(error)) {
                throw;
            }
            return {NamespaceSyncRoute::post_name_file_required};
        }
    }

    PhysicalFile physical(const FileName &name) const {
        return Ops::physical(Ops::open_file(native_, name.native(), {FileAccess::read_only}));
    }

    NameCount names_of(const FileName &name) const {
        return Ops::names(Ops::open_file(native_, name.native(), {FileAccess::read_only}));
    }

    void add_name(const FileName &first, const FileName &second)
        requires Ops::copyable
    {
        Ops::add_name(native_, first.native(), second.native());
    }

    void add_name(const TemporaryName &first, const FileName &second)
        requires Ops::copyable
    {
        Ops::add_name(native_, first.native(), second.native());
    }

    auto &faults() noexcept
        requires Ops::copyable
    {
        return Ops::faults(native_);
    }

    void fail_naming()
        requires Ops::copyable
    {
        faults().fail_always(IoFault::publish_name, std::make_error_code(std::errc::io_error));
    }

    void fail_syncs()
        requires Ops::copyable
    {
        faults().fail_always(IoFault::sync_folder, std::make_error_code(std::errc::io_error));
    }

    void fail_locks()
        requires Ops::copyable
    {
        faults().fail_always(IoFault::acquire_lock, std::make_error_code(std::errc::io_error));
    }

    void heal()
        requires Ops::copyable
    {
        faults().heal();
    }

    auto durable_entries() const
        requires Ops::copyable
    {
        return Ops::durable_entries(native_);
    }

    auto crash_state() const
        requires Ops::copyable
    {
        return Ops::crash_state(native_);
    }

    auto trace() const
        requires Ops::copyable
    {
        return Ops::trace(native_);
    }
};

template <class Folder> struct PreparedFolder {
    Folder folder;
    // Present only when the first pass used the ReFS best-effort route.
    std::function<void()> finish_best_effort{};
};

template <class Ops> class BasicFolders {
    typename Ops::environment environment_ = Ops::environment::make();

    static constexpr bool supports_creation_policy =
        requires(const typename Ops::folder_handle &directory, DirectoryCreationPolicy policy) {
            Ops::sync_directory(directory, policy);
        };

    static NamespaceSyncReport sync_directory(const typename Ops::folder_handle &parent,
                                              DirectoryCreationPolicy policy) {
        // Recursive directory creation needs a directory barrier even where
        // ordinary file publication uses a post-name file flush instead.
        const bool best_effort = policy == DirectoryCreationPolicy::best_effort_all_filesystems;
        try {
            if constexpr (supports_creation_policy) {
                return Ops::sync_directory(
                    parent, best_effort ? DirectoryCreationPolicy::allow_best_effort : policy);
            } else if constexpr (requires { Ops::sync_directory(parent); }) {
                return Ops::sync_directory(parent);
            } else {
                return Ops::sync_folder(parent);
            }
        } catch (const IoError &error) {
            if (!best_effort || !detail::directory_sync_unavailable(error)) {
                throw;
            }
            return {NamespaceSyncRoute::post_name_file_required};
        }
    }

    static void finish_directory(const typename Ops::folder_handle &directory,
                                 const std::filesystem::path &path, DirectoryCreationPolicy policy) {
        if (sync_directory(directory, policy).route == NamespaceSyncRoute::post_name_file_required &&
            policy != DirectoryCreationPolicy::best_effort_all_filesystems) {
            throw IoError(IoFault::sync_folder,
                          std::make_error_code(std::errc::operation_not_supported),
                          IoSubject::folder(path));
        }
    }

  public:
    using folder = BasicFolder<Ops>;

    folder open(const FolderPath &path) {
        return folder(Ops::open_folder(environment_, path.native()));
    }

    folder make(const FolderPath &path) {
        return prepare(path, DirectoryCreationPolicy::required).folder;
    }

    PreparedFolder<folder> prepare(const FolderPath &path, DirectoryCreationPolicy policy) {
        const auto absolute = Ops::absolute(environment_, path.native());
        std::vector<std::pair<std::filesystem::path, bool>> visited;
        auto current = absolute.root_path();
        for (const auto &component : absolute.relative_path()) {
            current /= component;
            visited.emplace_back(current, Ops::mkdir(environment_, current) == Creation::created);
        }
        std::vector<std::pair<typename Ops::folder_handle, std::filesystem::path>> best_effort;
        const bool allow_unsupported = policy == DirectoryCreationPolicy::best_effort_all_filesystems;
        bool repair = true;
        for (auto it = visited.rbegin(); it != visited.rend(); ++it) {
            if (!it->second && !repair) {
                continue;
            }
            typename Ops::folder_handle parent;
            try {
                parent = Ops::open_folder(environment_, it->first.parent_path());
                const auto route = sync_directory(parent, policy).route;
                if (route == NamespaceSyncRoute::best_effort_refs &&
                    policy != DirectoryCreationPolicy::required) {
                    best_effort.emplace_back(parent, it->first.parent_path());
                } else if (route != NamespaceSyncRoute::directory_barrier && !allow_unsupported) {
                    throw IoError(IoFault::sync_folder,
                                  std::make_error_code(std::errc::operation_not_supported),
                                  IoSubject::folder(it->first.parent_path()));
                }
            } catch (const IoError &error) {
                if (it->second || error.fault() != IoFault::open_folder ||
                    error.code() != std::errc::permission_denied) {
                    throw;
                }
                continue;
            }
            repair = Ops::entries(parent).size() == 1;
        }
        auto target = Ops::open_folder(environment_, absolute);
        if constexpr (supports_creation_policy) {
            if (!best_effort.empty()) {
                // Check the actual catalog too before publication, including when the
                // path resolves through a mount point. Retain all original identities.
                finish_directory(target, absolute, policy);
                return {folder(target, allow_unsupported),
                        [target, absolute, policy, directories = std::move(best_effort)] {
                            finish_directory(target, absolute, policy);
                            for (const auto &[parent, path] : directories) {
                                finish_directory(parent, path, policy);
                            }
                        }};
            }
        }
        return {folder(std::move(target), allow_unsupported)};
    }

    auto &faults() noexcept
        requires Ops::copyable
    {
        return environment_.faults();
    }

    void fail_making()
        requires Ops::copyable
    {
        faults().fail_always(IoFault::make_folder, std::make_error_code(std::errc::io_error));
    }

    void fail_syncs()
        requires Ops::copyable
    {
        faults().fail_always(IoFault::sync_folder, std::make_error_code(std::errc::io_error));
    }

    void heal()
        requires Ops::copyable
    {
        faults().heal();
    }

    auto durable_folders() const
        requires Ops::copyable
    {
        return Ops::durable_folders(environment_);
    }

    auto crash_state() const
        requires Ops::copyable
    {
        return Ops::crash_state(environment_);
    }

    auto trace() const
        requires Ops::copyable
    {
        return Ops::trace(environment_);
    }
};

template <class Ops> class BasicLock {
    typename Ops::lock_handle native_{};
    LockHold hold_;
    LockStatus status_ = LockStatus::held;
    ProcessIdentity process_;

    static auto acquire(const LockName<BasicFolder<Ops>> &name, LockOptions options) {
        if (options.access == FileAccess::read_only && options.hold != LockHold::shared) {
            throw InvalidLockUse(LockUseFault::read_only);
        }
        if (base::NumberAccess::raw(options.offset) >=
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            throw base::InvalidArgument(base::ArgumentFault::result_does_not_fit);
        }
        return Ops::lock(name.folder_.native_, name.name_.native(), options);
    }

  public:
    using name_type = LockName<BasicFolder<Ops>>;

    explicit BasicLock(const name_type &name) : BasicLock(name, LockHold::alone) {}

    BasicLock(const name_type &name, LockHold hold)
        : BasicLock(name, LockOptions{.hold = hold}) {}

    BasicLock(const name_type &name, LockOptions options)
        : native_(acquire(name, options)), hold_(options.hold), process_(Ops::process()) {}

    BasicLock(const BasicLock &) = delete;
    BasicLock &operator=(const BasicLock &) = delete;

    BasicLock(BasicLock &&other) noexcept
        : native_(std::exchange(other.native_, {})), hold_(other.hold_), status_(other.status_),
          process_(other.process_) {
        other.status_ = LockStatus::released;
    }

    BasicLock &operator=(BasicLock &&other) noexcept {
        if (this != &other) {
            release();
            native_ = std::exchange(other.native_, {});
            hold_ = other.hold_;
            status_ = other.status_;
            process_ = other.process_;
            other.status_ = LockStatus::released;
        }
        return *this;
    }

    ~BasicLock() {
        release();
    }

    LockStatus status() const noexcept {
        if (process_ != Ops::process()) {
            return LockStatus::inherited;
        }
        return status_;
    }

    LockHold hold() const {
        if (status() == LockStatus::inherited) {
            throw InvalidLockUse(LockUseFault::inherited);
        }
        if (status() != LockStatus::held) {
            throw InvalidLockUse(LockUseFault::not_held);
        }
        return hold_;
    }

    DowngradeReport make_shared() {
        if (hold() == LockHold::shared) {
            return {Ops::downgrade_route};
        }
        try {
            const auto report = Ops::share(native_);
            hold_ = LockHold::shared;
            return report;
        } catch (...) {
            native_.reset();
            status_ = LockStatus::invalidated;
            throw;
        }
    }

    void release() noexcept {
        native_.reset();
        if (status_ == LockStatus::held) {
            status_ = LockStatus::released;
        }
    }
};
} // namespace gyldan::files
