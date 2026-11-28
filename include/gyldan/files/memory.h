#pragma once
#include <gyldan/files/basic_folder.h>
#include <gyldan/files/faults.h>
#include <map>
#include <set>

namespace gyldan::files {
enum class Persistence { before, after };
enum class EffectKind { file_bytes, namespace_entry, namespace_replacement };

struct IoEvent {
    IoEventId id;
    IoFault operation;
    PhysicalFile file;
    base::Bytes before;
    base::Bytes after;
    bool durable = false;
    EffectKind kind = EffectKind::file_bytes;
    std::filesystem::path folder, name;
    bool before_present = false, after_present = false;
    std::optional<ByteRange> affected{};
    std::optional<PhysicalFile> replaced{};
    std::optional<std::filesystem::path> source_name{};
};

using CallTrace = std::vector<IoEvent>;

class CrashSelection {
    friend class CrashState;
    enum class Kind { bytes, length, entry };

    struct Choice {
        IoEventId event;
        Kind kind;
        std::optional<ByteRange> range;
        Persistence value;
    };

    std::vector<Choice> choices_;

  public:
    void choose_bytes(IoEventId id, ByteRange range, Persistence value) {
        choices_.push_back({id, Kind::bytes, range, value});
    }

    void choose_length(IoEventId id, Persistence value) {
        choices_.push_back({id, Kind::length, {}, value});
    }

    void choose_entry(IoEventId id, Persistence value) {
        choices_.push_back({id, Kind::entry, {}, value});
    }
};

class CrashImage {
    friend class CrashState;
    std::map<PhysicalFile, base::Bytes> files_;
    std::map<std::filesystem::path, std::set<std::filesystem::path>> entries_;
    std::map<std::filesystem::path, std::map<std::filesystem::path, PhysicalFile>> bindings_;

  public:
    base::ByteView bytes(PhysicalFile file) const {
        return files_.at(file);
    }

    base::ByteCount length(PhysicalFile file) const {
        return base::ByteCount::bytes(files_.at(file).size());
    }

    std::vector<FileName> entries(const FolderPath &folder) const {
        std::vector<FileName> result;
        const auto found = entries_.find(folder.native().lexically_normal());
        if (found != entries_.end()) {
            for (const auto &name : found->second) {
                if (!detail::staging_target(name)) {
                    result.push_back(FileName::from_native(name));
                }
            }
        }
        return result;
    }

    std::optional<PhysicalFile> physical(const FolderPath &folder, const FileName &name) const {
        const auto parent = bindings_.find(folder.native().lexically_normal());
        if (parent == bindings_.end()) {
            return std::nullopt;
        }
        const auto found = parent->second.find(name.native());
        return found == parent->second.end() ? std::nullopt : std::optional(found->second);
    }
};

class CrashState {
    std::map<PhysicalFile, base::Bytes> initial_;
    CallTrace events_;

  public:
    CrashState(std::map<PhysicalFile, base::Bytes> initial, CallTrace events)
        : initial_(std::move(initial)), events_(std::move(events)) {}

    CrashImage materialize(const CrashSelection &selection) const {
        for (const auto &choice : selection.choices_) {
            if (std::none_of(events_.begin(), events_.end(),
                             [&](const auto &event) { return event.id == choice.event; })) {
                throw InvalidCrashChoice(CrashChoiceFault::unknown_event);
            }
        }
        for (auto first = selection.choices_.begin(); first != selection.choices_.end(); ++first) {
            for (auto second = std::next(first); second != selection.choices_.end(); ++second) {
                if (first->event != second->event || first->kind != second->kind ||
                    first->value == second->value) {
                    continue;
                }
                const bool overlaps =
                    !first->range || (detail::raw(first->range->from) <
                                          detail::raw(second->range->from + second->range->count) &&
                                      detail::raw(second->range->from) <
                                          detail::raw(first->range->from + first->range->count));
                if (overlaps) {
                    throw InvalidCrashChoice(CrashChoiceFault::inconsistent_effects);
                }
            }
        }
        CrashImage image;
        image.files_ = initial_;
        for (const auto &event : events_) {
            auto &bytes = image.files_[event.file];
            if (event.kind == EffectKind::file_bytes && event.durable) {
                bytes = event.after;
            }
            auto entry = [&](bool present) {
                if (present) {
                    image.entries_[event.folder].insert(event.name);
                    image.bindings_[event.folder][event.name] = event.file;
                } else {
                    image.entries_[event.folder].erase(event.name);
                    image.bindings_[event.folder].erase(event.name);
                }
            };
            auto replacement = [&](Persistence value) {
                if (!event.replaced || !event.source_name) {
                    throw InvalidCrashChoice(CrashChoiceFault::outside_effect);
                }
                image.entries_[event.folder].insert(event.name);
                image.bindings_[event.folder][event.name] =
                    value == Persistence::after ? event.file : *event.replaced;
                if (value == Persistence::after) {
                    image.entries_[event.folder].erase(*event.source_name);
                    image.bindings_[event.folder].erase(*event.source_name);
                }
            };
            if (event.kind == EffectKind::namespace_entry && event.durable) {
                entry(event.after_present);
            }
            if (event.kind == EffectKind::namespace_replacement && event.durable) {
                replacement(Persistence::after);
            }
            for (const auto &choice : selection.choices_) {
                if (choice.event != event.id) {
                    continue;
                }
                if (event.durable && choice.value == Persistence::before) {
                    throw InvalidCrashChoice(CrashChoiceFault::violates_guarantee);
                }
                if (choice.kind == CrashSelection::Kind::entry) {
                    if (event.kind == EffectKind::namespace_replacement) {
                        replacement(choice.value);
                        continue;
                    }
                    if (event.kind != EffectKind::namespace_entry) {
                        throw InvalidCrashChoice(CrashChoiceFault::outside_effect);
                    }
                    entry(choice.value == Persistence::after ? event.after_present
                                                             : event.before_present);
                    continue;
                }
                if (event.kind != EffectKind::file_bytes) {
                    throw InvalidCrashChoice(CrashChoiceFault::outside_effect);
                }
                const auto &source =
                    choice.value == Persistence::after ? event.after : event.before;
                if (choice.kind == CrashSelection::Kind::length) {
                    bytes.resize(source.size());
                    continue;
                }
                const auto start = detail::raw(choice.range->from);
                const auto end = detail::raw(choice.range->from + choice.range->count);
                if (!event.affected || start < detail::raw(event.affected->from) ||
                    end > detail::raw(event.affected->from + event.affected->count) ||
                    end > source.size()) {
                    throw InvalidCrashChoice(CrashChoiceFault::outside_effect);
                }
                if (end > bytes.size()) {
                    throw InvalidCrashChoice(CrashChoiceFault::inconsistent_effects);
                }
                for (auto at = start; at < end; ++at) {
                    if (at < event.before.size() && at < event.after.size() &&
                        event.before[static_cast<std::size_t>(at)] ==
                            event.after[static_cast<std::size_t>(at)]) {
                        continue;
                    }
                    bytes[static_cast<std::size_t>(at)] = source[static_cast<std::size_t>(at)];
                }
            }
        }
        return image;
    }
};

namespace detail {
struct MemoryLockRegion {
    unsigned sharers = 0;
    bool exclusive = false;
};

struct MemoryFileNode {
    PhysicalFile identity;
    base::Bytes initial, bytes, durable;
    bool overwritten = false, read_only = false;
    std::uint64_t names = 1;
    std::map<base::ByteOffset, MemoryLockRegion> locks;
    FaultSchedule faults;
    std::optional<std::uint64_t> append_limit;
    CallTrace events;
};

struct MemoryFolderNode {
    std::filesystem::path path;
    std::map<std::filesystem::path, std::shared_ptr<MemoryFileNode>> entries, durable;
    FaultSchedule faults;
};

struct MemoryDomain {
    std::mutex mutex;
    FaultSchedule faults;
    std::map<std::filesystem::path, std::shared_ptr<MemoryFolderNode>> folders;
    std::set<std::filesystem::path> durable_folders;
    base::CountingUuidSource attempts;
    std::uint64_t next = 1;
    std::uint64_t next_event = 1;
    CallTrace events;
    std::map<PhysicalFile, std::shared_ptr<MemoryFileNode>> files;
};

struct MemoryHandle {
    std::shared_ptr<MemoryFileNode> node;
    std::shared_ptr<MemoryDomain> domain;
    std::filesystem::path path;
};

struct MemoryDirectory {
    std::shared_ptr<MemoryFolderNode> node;
    std::shared_ptr<MemoryDomain> domain;
};

struct MemoryLock {
    std::shared_ptr<MemoryDirectory> folder;
    std::shared_ptr<MemoryFileNode> node;
    LockHold hold;
    base::ByteOffset offset = base::ByteOffset::zero();

    ~MemoryLock() {
        if (!node) {
            return;
        }
        std::lock_guard guard(folder->domain->mutex);
        auto region = node->locks.find(offset);
        if (hold == LockHold::alone) {
            region->second.exclusive = false;
        } else {
            --region->second.sharers;
        }
        if (!region->second.exclusive && region->second.sharers == 0) {
            node->locks.erase(region);
        }
    }
};

struct MemoryOperations {
    static constexpr bool copyable = true;
    static constexpr DowngradeRoute downgrade_route = DowngradeRoute::atomic;
    using file_handle = std::shared_ptr<MemoryHandle>;
    using folder_handle = std::shared_ptr<MemoryDirectory>;
    using lock_handle = std::shared_ptr<MemoryLock>;

    struct environment {
        std::shared_ptr<MemoryDomain> domain;

        static environment make() {
            auto domain = std::make_shared<MemoryDomain>();
            auto folder = std::make_shared<MemoryFolderNode>();
            folder->path = "/";
            domain->folders[folder->path] = folder;
            return {domain};
        }

        FaultSchedule &faults() {
            return domain->faults;
        }
    };

    static ProcessIdentity process() noexcept {
        return IdentityAccess::process({0, 1});
    }

    static void namespace_event(const folder_handle &folder, const std::filesystem::path &name,
                                PhysicalFile id, IoFault operation, bool before, bool after) {
        IoEvent event{IoEventId::at(folder->domain->next_event++),
                      operation,
                      id,
                      {},
                      {},
                      false,
                      EffectKind::namespace_entry,
                      folder->node->path,
                      name,
                      before,
                      after};
        folder->domain->events.push_back(std::move(event));
    }

    static void byte_event(const file_handle &file, IoFault operation, base::Bytes before,
                           std::optional<ByteRange> affected = {}) {
        IoEvent event{IoEventId::at(file->domain->next_event++),
                      operation,
                      file->node->identity,
                      std::move(before),
                      file->node->bytes,
                      false,
                      EffectKind::file_bytes,
                      {},
                      {},
                      false,
                      false};
        event.affected = affected;
        file->node->events.push_back(event);
        file->domain->events.push_back(std::move(event));
    }

    static void check(FaultSchedule &faults, IoFault operation, const IoSubject &subject) {
        const auto decision = faults.next(operation);
        if (decision.code) {
            throw IoError(operation, decision.code, subject);
        }
    }

    static PhysicalFile new_identity(const std::shared_ptr<MemoryDomain> &domain) {
        return IdentityAccess::physical(
            {0, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(domain.get())),
             domain->next++, 0});
    }

    static std::filesystem::path absolute(const environment &, const std::filesystem::path &path) {
        return (std::filesystem::path("/") / path).lexically_normal();
    }

    static folder_handle open_folder(const environment &env, const std::filesystem::path &path) {
        const auto target = absolute(env, path);
        std::lock_guard guard(env.domain->mutex);
        check(env.domain->faults, IoFault::open_folder, IoSubject::folder(target));
        const auto found = env.domain->folders.find(target);
        if (found == env.domain->folders.end()) {
            throw NotFound(IoSubject::folder(target));
        }
        return std::make_shared<MemoryDirectory>(MemoryDirectory{found->second, env.domain});
    }

    static Creation mkdir(const environment &env, const std::filesystem::path &path) {
        std::lock_guard guard(env.domain->mutex);
        check(env.domain->faults, IoFault::make_folder, IoSubject::folder(path));
        if (!env.domain->folders.contains(path.root_path())) {
            auto root = std::make_shared<MemoryFolderNode>();
            root->path = path.root_path();
            env.domain->folders[root->path] = root;
        }
        if (env.domain->folders.contains(path)) {
            return Creation::name_taken;
        }
        const auto parent = env.domain->folders.find(path.parent_path());
        if (parent != env.domain->folders.end() &&
            parent->second->entries.contains(path.filename())) {
            throw IoError(IoFault::make_folder, std::make_error_code(std::errc::file_exists),
                          IoSubject::folder(path));
        }
        auto node = std::make_shared<MemoryFolderNode>();
        node->path = path;
        env.domain->folders[path] = node;
        env.domain->events.push_back({IoEventId::at(env.domain->next_event++),
                                      IoFault::make_folder,
                                      {},
                                      {},
                                      {},
                                      false,
                                      EffectKind::namespace_entry,
                                      path.parent_path(),
                                      path.filename(),
                                      false,
                                      true});
        return Creation::created;
    }

    static IoSubject subject(const folder_handle &folder, const std::filesystem::path &name) {
        return IoSubject::file(folder->node->path / name);
    }

    static std::vector<std::filesystem::path> entries(const folder_handle &folder) {
        std::lock_guard guard(folder->domain->mutex);
        check(folder->node->faults, IoFault::list, IoSubject::folder(folder->node->path));
        std::vector<std::filesystem::path> result;
        for (const auto &item : folder->node->entries) {
            result.push_back(item.first);
        }
        for (const auto &item : folder->domain->folders) {
            if (item.first != folder->node->path &&
                item.first.parent_path() == folder->node->path) {
                result.push_back(item.first.filename());
            }
        }
        return result;
    }

    static base::Uuid attempt(const folder_handle &folder) {
        std::lock_guard guard(folder->domain->mutex);
        return folder->domain->attempts.next();
    }

    static file_handle open_file(const folder_handle &folder, const std::filesystem::path &name,
                                 OpenOptions options) {
        std::lock_guard guard(folder->domain->mutex);
        check(folder->node->faults, IoFault::open_file, subject(folder, name));
        const auto found = folder->node->entries.find(name);
        if (found == folder->node->entries.end()) {
            if (folder->domain->folders.contains(folder->node->path / name)) {
                throw IoError(IoFault::open_file, std::make_error_code(std::errc::is_a_directory),
                              subject(folder, name));
            }
            throw NotFound(subject(folder, name));
        }
        if (options.access == FileAccess::read_write && found->second->read_only) {
            throw IoError(IoFault::open_file, std::make_error_code(std::errc::permission_denied),
                          subject(folder, name));
        }
        return std::make_shared<MemoryHandle>(
            MemoryHandle{found->second, folder->domain, folder->node->path / name});
    }

    static file_handle create_file(const folder_handle &folder, const std::filesystem::path &name) {
        std::lock_guard guard(folder->domain->mutex);
        check(folder->node->faults, IoFault::create_temporary, subject(folder, name));
        if (folder->node->entries.contains(name)) {
            throw IoError(IoFault::create_temporary, std::make_error_code(std::errc::file_exists),
                          subject(folder, name));
        }
        auto node = std::make_shared<MemoryFileNode>();
        node->identity = new_identity(folder->domain);
        folder->node->entries[name] = node;
        folder->domain->files[node->identity] = node;
        namespace_event(folder, name, node->identity, IoFault::create_temporary, false, true);
        return std::make_shared<MemoryHandle>(
            MemoryHandle{node, folder->domain, folder->node->path / name});
    }

    static Creation publish(const folder_handle &folder, const std::filesystem::path &temporary,
                            const std::filesystem::path &final) {
        std::lock_guard guard(folder->domain->mutex);
        check(folder->node->faults, IoFault::publish_name, subject(folder, final));
        if (folder->node->entries.contains(final)) {
            return Creation::name_taken;
        }
        const auto id = folder->node->entries.at(temporary)->identity;
        auto node = folder->node->entries.extract(temporary);
        node.key() = final;
        folder->node->entries.insert(std::move(node));
        namespace_event(folder, temporary, id, IoFault::publish_name, true, false);
        namespace_event(folder, final, id, IoFault::publish_name, false, true);
        return Creation::created;
    }

    static Removal remove(const folder_handle &folder, const std::filesystem::path &name) {
        std::lock_guard guard(folder->domain->mutex);
        check(folder->node->faults, IoFault::remove, subject(folder, name));
        const auto found = folder->node->entries.find(name);
        if (found == folder->node->entries.end()) {
            return Removal::absent;
        }
        namespace_event(folder, name, found->second->identity, IoFault::remove, true, false);
        --found->second->names;
        folder->node->entries.erase(found);
        return Removal::removed;
    }

    static Replacement replace(const folder_handle &folder, const std::filesystem::path &temporary,
                               const std::filesystem::path &target, PhysicalFile expected,
                               const file_handle &candidate) {
        std::lock_guard guard(folder->domain->mutex);
        check(folder->node->faults, IoFault::replace_name, subject(folder, target));
        const auto old = folder->node->entries.find(target);
        if (old == folder->node->entries.end()) {
            return Replacement::missing;
        }
        if (old->second->identity != expected) {
            return Replacement::changed;
        }
        const auto owned = folder->node->entries.find(temporary);
        if (owned == folder->node->entries.end() || owned->second != candidate->node) {
            throw IoError(IoFault::replace_name,
                          std::make_error_code(std::errc::state_not_recoverable),
                          subject(folder, temporary));
        }
        IoEvent event{IoEventId::at(folder->domain->next_event),
                      IoFault::replace_name,
                      candidate->node->identity,
                      {},
                      {},
                      false,
                      EffectKind::namespace_replacement,
                      folder->node->path,
                      target,
                      true,
                      true};
        event.replaced = expected;
        event.source_name = temporary;
        auto key = target;
        folder->domain->events.reserve(folder->domain->events.size() + 1);
        // All allocations precede the one in-memory namespace transition.
        auto node = folder->node->entries.extract(owned);
        --old->second->names;
        folder->node->entries.erase(old);
        node.key().swap(key);
        folder->node->entries.insert(std::move(node));
        ++folder->domain->next_event;
        folder->domain->events.push_back(std::move(event));
        return Replacement::replaced;
    }

    static NamespaceSyncReport sync_folder(const folder_handle &folder) {
        std::lock_guard guard(folder->domain->mutex);
        check(folder->node->faults, IoFault::sync_folder, IoSubject::folder(folder->node->path));
        check(folder->domain->faults, IoFault::sync_folder, IoSubject::folder(folder->node->path));
        folder->node->durable = folder->node->entries;
        for (auto &event : folder->domain->events) {
            if ((event.kind == EffectKind::namespace_entry ||
                 event.kind == EffectKind::namespace_replacement) &&
                event.folder == folder->node->path) {
                event.durable = true;
            }
        }
        for (const auto &item : folder->domain->folders) {
            if (item.first != folder->node->path &&
                item.first.parent_path() == folder->node->path) {
                folder->domain->durable_folders.insert(item.first);
            }
        }
        return {NamespaceSyncRoute::directory_barrier};
    }

    static file_handle holding(base::Bytes bytes) {
        auto env = environment::make();
        auto node = std::make_shared<MemoryFileNode>();
        node->identity = new_identity(env.domain);
        node->initial = bytes;
        node->durable = bytes;
        node->bytes = std::move(bytes);
        env.domain->files[node->identity] = node;
        return std::make_shared<MemoryHandle>(MemoryHandle{node, env.domain, "memory"});
    }

    static base::ByteCount length(const file_handle &file) {
        std::lock_guard guard(file->domain->mutex);
        check(file->node->faults, IoFault::length, IoSubject::file(file->path));
        return base::ByteCount::bytes(file->node->bytes.size());
    }

    static base::ByteCount read(const file_handle &file, base::ByteOffset at,
                                std::span<std::uint8_t> out) {
        std::lock_guard guard(file->domain->mutex);
        check(file->node->faults, IoFault::read, IoSubject::file(file->path));
        const auto start = static_cast<std::size_t>(raw(at));
        const auto count = std::min(out.size(), file->node->bytes.size() - start);
        std::copy_n(file->node->bytes.begin() + static_cast<std::ptrdiff_t>(start), count,
                    out.begin());
        return base::ByteCount::bytes(count);
    }

    static base::ByteCount write(const file_handle &file, base::ByteOffset at, base::ByteView bytes,
                                 IoFault operation) {
        std::lock_guard guard(file->domain->mutex);
        auto &node = *file->node;
        const auto decision = node.faults.next(operation);
        std::size_t count = bytes.size();
        std::error_code failure = decision.code;
        if (failure) {
            count = decision.cutoff ? std::min(count, size(*decision.cutoff)) : 0;
        }
        if (operation == IoFault::append && node.append_limit) {
            const auto available = raw(at) >= *node.append_limit ? 0 : *node.append_limit - raw(at);
            if (available < count) {
                count = static_cast<std::size_t>(available);
                failure = std::make_error_code(std::errc::no_space_on_device);
            }
        }
        auto before = node.bytes;
        const auto start = static_cast<std::size_t>(raw(at));
        if (operation == IoFault::write_at && count != 0) {
            node.overwritten = true;
        }
        if (start + count > node.bytes.size()) {
            node.bytes.resize(start + count);
        }
        std::copy_n(bytes.begin(), count, node.bytes.begin() + static_cast<std::ptrdiff_t>(start));
        byte_event(file, operation, std::move(before),
                   ByteRange{at, base::ByteCount::bytes(count)});
        if (failure) {
            throw IoError(operation, failure, IoSubject::file(file->path));
        }
        return base::ByteCount::bytes(count);
    }

    static SyncReport sync_file(const file_handle &file) {
        std::lock_guard guard(file->domain->mutex);
        check(file->node->faults, IoFault::sync_file, IoSubject::file(file->path));
        file->node->durable = file->node->bytes;
        for (auto &event : file->node->events) {
            event.durable = true;
        }
        for (auto &event : file->domain->events) {
            if (event.kind == EffectKind::file_bytes && event.file == file->node->identity) {
                event.durable = true;
            }
        }
        return {SyncRoute::device_barrier};
    }

    static void truncate(const file_handle &file, base::ByteCount count) {
        std::lock_guard guard(file->domain->mutex);
        check(file->node->faults, IoFault::truncate, IoSubject::file(file->path));
        auto before = file->node->bytes;
        file->node->bytes.resize(size(count));
        file->node->durable.resize(std::min(file->node->durable.size(), size(count)));
        byte_event(file, IoFault::truncate, std::move(before));
    }

    static AllocationReport allocate(const file_handle &file, base::ByteCount count) {
        std::lock_guard guard(file->domain->mutex);
        check(file->node->faults, IoFault::allocate, IoSubject::file(file->path));
        auto before = file->node->bytes;
        file->node->bytes.resize(size(count));
        const auto from = base::ByteOffset::at(before.size());
        const auto added = base::ByteCount::bytes(file->node->bytes.size() - before.size());
        byte_event(file, IoFault::allocate, std::move(before), ByteRange{from, added});
        return {AllocationRoute::storage_reserved};
    }

    static void make_read_only(const file_handle &file) {
        std::lock_guard guard(file->domain->mutex);
        check(file->node->faults, IoFault::make_file_read_only, IoSubject::file(file->path));
        file->node->read_only = true;
    }

    static PhysicalFile physical(const file_handle &file) {
        std::lock_guard guard(file->domain->mutex);
        check(file->node->faults, IoFault::physical, IoSubject::file(file->path));
        return file->node->identity;
    }

    static NameCount names(const file_handle &file) {
        std::lock_guard guard(file->domain->mutex);
        check(file->node->faults, IoFault::name_count, IoSubject::file(file->path));
        return base::NumberAccess::make<NameCount>(file->node->names);
    }

    static bool mapped(const file_handle &) noexcept {
        return false;
    }

    static lock_handle lock(const folder_handle &folder, const std::filesystem::path &name,
                            LockOptions options) {
        std::lock_guard guard(folder->domain->mutex);
        check(folder->node->faults, IoFault::acquire_lock, subject(folder, name));
        if (options.access == FileAccess::read_only && !folder->node->entries.contains(name)) {
            throw NotFound(subject(folder, name));
        }
        auto &node = folder->node->entries[name];
        if (!node) {
            node = std::make_shared<MemoryFileNode>();
            node->identity = new_identity(folder->domain);
            folder->domain->files[node->identity] = node;
            namespace_event(folder, name, node->identity, IoFault::acquire_lock, false, true);
        }
        auto owner = std::make_shared<MemoryLock>();
        auto &region = node->locks[options.offset];
        if (region.exclusive || (options.hold == LockHold::alone && region.sharers != 0)) {
            throw LockBusy(subject(folder, name));
        }
        owner->folder = folder;
        owner->node = node;
        owner->hold = options.hold;
        owner->offset = options.offset;
        if (options.hold == LockHold::alone) {
            region.exclusive = true;
        } else {
            ++region.sharers;
        }
        return owner;
    }

    static DowngradeReport share(const lock_handle &owner) {
        std::lock_guard guard(owner->folder->domain->mutex);
        check(owner->folder->node->faults, IoFault::downgrade_lock,
              IoSubject::file(owner->folder->node->path));
        auto &region = owner->node->locks.at(owner->offset);
        region.exclusive = false;
        ++region.sharers;
        owner->hold = LockHold::shared;
        return {DowngradeRoute::atomic};
    }

    static FaultSchedule &faults(const file_handle &file) {
        return file->node->faults;
    }

    static FaultSchedule &faults(const folder_handle &folder) {
        return folder->node->faults;
    }

    static void append_limit(const file_handle &file, base::ByteCount length) {
        file->node->append_limit = raw(length);
    }

    static void clear_append_limit(const file_handle &file) {
        file->node->append_limit.reset();
    }

    static base::Bytes bytes(const file_handle &file) {
        std::lock_guard guard(file->domain->mutex);
        return file->node->bytes;
    }

    static base::Bytes durable_bytes(const file_handle &file) {
        if (file->node->overwritten) {
            throw InvalidInspection(InspectionFault::not_append_only);
        }
        return file->node->durable;
    }

    static CallTrace trace(const file_handle &file) {
        return file->node->events;
    }

    static CrashState crash_state(const file_handle &file) {
        return {{{file->node->identity, file->node->initial}}, file->node->events};
    }

    static std::vector<FileName> durable_entries(const folder_handle &folder) {
        std::vector<FileName> result;
        for (const auto &entry : folder->node->durable) {
            if (!staging_target(entry.first)) {
                result.push_back(FileName::from_native(entry.first));
            }
        }
        return result;
    }

    static CrashState crash_state(const environment &env) {
        std::map<PhysicalFile, base::Bytes> initial;
        for (const auto &item : env.domain->files) {
            initial[item.first] = item.second->initial;
        }
        return {std::move(initial), env.domain->events};
    }

    static CrashState crash_state(const folder_handle &folder) {
        return crash_state(environment{folder->domain});
    }

    static CallTrace trace(const environment &env) {
        return env.domain->events;
    }

    static CallTrace trace(const folder_handle &folder) {
        return folder->domain->events;
    }

    static void add_name(const folder_handle &folder, const std::filesystem::path &existing,
                         const std::filesystem::path &second) {
        std::lock_guard guard(folder->domain->mutex);
        if (folder->node->entries.contains(second)) {
            throw IoError(IoFault::publish_name, std::make_error_code(std::errc::file_exists),
                          subject(folder, second));
        }
        auto node = folder->node->entries.at(existing);
        folder->node->entries[second] = node;
        ++node->names;
        namespace_event(folder, second, node->identity, IoFault::publish_name, false, true);
    }

    static std::vector<FolderPath> durable_folders(const environment &env) {
        std::vector<FolderPath> result;
        for (const auto &path : env.domain->durable_folders) {
            result.push_back(FolderPath::from_native(path));
        }
        return result;
    }
};
} // namespace detail

using MemoryFile = BasicFile<detail::MemoryOperations>;
using MemoryFolder = BasicFolder<detail::MemoryOperations>;
using MemoryFolders = BasicFolders<detail::MemoryOperations>;
using MemoryLock = BasicLock<detail::MemoryOperations>;
} // namespace gyldan::files
