# Files API contract

Status: 16 November 2026. Selected first-build API for implementation, following
the owner's request to settle the interface and close the scratch-probe gaps.
[REQUIREMENTS.md](REQUIREMENTS.md) governs behavior. This document selects names,
signatures and ownership rules in place of its illustrative API and the older
DESIGN proposals. Implementation and test evidence are recorded in [VALIDATION.md](VALIDATION.md);
The 18 November follow-up supplies a strict directory barrier for verified local
Windows NTFS volumes. ReFS, remote volumes and unavailable qualification routes
remain explicitly unsupported for durable recursive creation. General Windows
`Folder::sync` retains its post-name-file protocol. See
[the rationale and validation boundary](WINDOWS_DIRECTORY_DURABILITY.md).
Requirements are unchanged.
Namespace: `gyldan::files`.

## 1. Types and platform boundary

Use base's actual `ByteCount`, `ByteOffset`, `Alignment`, `Bytes`, `ByteView`,
`Uuid` and `UuidSource`. Bytes/ByteView contain uint8_t; mapping addresses below
are std::byte pointers. Byte-view conversions are explicit, allocation-free
adapters; native integer/handle conversions stay at the platform boundary.
Native sizes and offsets are range-checked before
narrowing. Public interfaces expose no descriptor, HANDLE, off_t or page flags.

```cpp
class FileName {
public:
    static FileName from_native(const std::filesystem::path& component);
    const std::filesystem::path& native() const noexcept;
    friend bool operator==(const FileName&, const FileName&) noexcept;
};
class FolderPath {
public:
    static FolderPath from_native(std::filesystem::path);
    const std::filesystem::path& native() const noexcept;
};
class TemporaryName;                 // opaque; obtained from leftovers()
class PhysicalFile;                  // equality; no persistence/raw-ID interface
class NameCount;                     // typed: none(), one(), is_one(), has_other_names()
class FailureOrdinal;                // typed: at(uint64_t), refuses zero
class IoEventId;                     // typed identity in a memory world's trace
```

FileName is one final-name component: reject empty, NUL, separators, absolute
names, `.`/`..`, and exact reserved staging forms with distinct `NameFault`
reasons through `InvalidName::fault()`. Preserve native spelling; equality is
spelling equality, not a physical-file or filesystem-case comparison. Do not
force POSIX byte names through UTF-8 conversion. No filesystem operation occurs
in a name factory. Native component-length limits are checked on creation;
never truncate/hash the intended real name silently to fit a temporary name.

PhysicalFile equality identifies an open backing object, including aliases;
identity can be reused after that object ceases to exist. Memory identities
have their own domain. NameCount can represent zero for an unnamed live file.
Its representation is reached only through base::NumberAccess. Native paths
are runtime values, not a new stored wire format.

## 2. Errors and observable OS differences

```cpp
enum class IoFault {
    open_file, length, read, append, write_at, sync_file, truncate, allocate,
    physical, name_count, make_file_read_only,
    open_folder, list, create_temporary, publish_name, sync_folder, remove,
    restore_file_guard, make_folder,
    map, reserve, protect_mapping, sync_mapping,
    acquire_lock, downgrade_lock, boot, entropy, process_tracking
};
class IoSubject;                     // file/folder native path, or named system resource
class IoFailure {
public:
    IoFault fault() const noexcept;
    std::error_code code() const noexcept;
    const IoSubject& subject() const noexcept;
};
class IoError : public std::runtime_error {
public:
    const IoFailure& failure() const noexcept;
    IoFault fault() const noexcept;
    std::error_code code() const noexcept;
    const IoSubject& subject() const noexcept;
};
class NotFound : public std::runtime_error {
public:
    const IoSubject& subject() const noexcept;
};
class LockBusy : public std::runtime_error {
public:
    const IoSubject& subject() const noexcept;
};

enum class NameFault { empty, zero_in_name, not_component, dot_name, parent_name, reserved_temporary_name };
enum class FileUseFault { closed, read_only, sync_failed, outside_length, mapped, allocation_would_shrink };
enum class MappingUseFault { closed, sync_failed, outside_length, observer_active };
enum class LockUseFault { not_held, inherited };
enum class BootIdentityFault { too_long };
enum class InspectionFault { not_append_only };
enum class FaultPlanFault { zero_ordinal, byte_cutoff_not_applicable };
enum class CrashChoiceFault { unknown_event, outside_effect, violates_guarantee, inconsistent_effects };
// InvalidName : invalid_argument; NameFault fault() const noexcept.
// InvalidFileUse, InvalidMappingUse, InvalidLockUse : logic_error;
// each exposes its corresponding fault() const noexcept.
// InvalidBootIdentity : invalid_argument; BootIdentityFault::too_long.
// InvalidInspection, InvalidFaultPlan, InvalidCrashChoice : invalid_argument;
// each exposes its corresponding fault() const noexcept.
// BadMappingLength : invalid_argument; requested()/unit() -> ByteCount.
// MappingOutOfRange : runtime_error; limit() -> AddressLimit.

enum class SyncRoute { device_barrier, ordinary_sync_fallback };
struct SyncReport { SyncRoute route; };
enum class NamespaceSyncRoute { directory_barrier, post_name_file_required };
struct NamespaceSyncReport { NamespaceSyncRoute route; };
enum class AllocationRoute { storage_reserved, length_only_unsupported };
struct AllocationReport { AllocationRoute route; };
enum class DowngradeRoute { atomic, non_atomic };
struct DowngradeReport { DowngradeRoute route; };
```

IoSubject factories are file(path), folder(path), and system(SystemResource).
SystemResource is boot_identity, entropy, process_identity or address_space.
kind() returns SubjectKind (file/folder/system); path() returns
optional<reference_wrapper<const filesystem::path>>; system() returns
optional<SystemResource>. These accessors are noexcept.
IoFailure owns its code/subject. Capture
the native error immediately, before cleanup calls can overwrite it. No error
is classified by parsing what(). Permission/inspection errors are IoError;
only an actual missing name is NotFound. Busy is lock-acquisition contention,
not a catch-all for open/lock failure. Arithmetic overflow retains base's
named argument error. Allocation failures in ordinary C++ bookkeeping are not
invented OS errors.

Reports describe the successful route actually used on that file/filesystem,
not merely a compile-time OS assumption. Unsupported stronger sync permits
ordinary sync; genuine device-sync errors propagate. Unsupported preallocation
permits length-only allocation; ENOSPC or other real allocation errors do not.
Tests can inspect/inject these routes without asking whether the OS is Windows.
Consumers may ignore a successful report when either required route suffices.

## 3. Files

```cpp
enum class FileAccess { read_only, read_write };
struct OpenOptions {
    FileAccess access = FileAccess::read_write;
};

// DiskFile and MemoryFile expose these signatures:
file pin() const;
base::ByteCount length() const;
base::Bytes read(base::ByteOffset at, base::ByteCount count) const;
void append(base::ByteView bytes);
void write_at(base::ByteOffset at, base::ByteView bytes);
SyncReport sync();
void truncate(base::ByteCount length);
AllocationReport allocate(base::ByteCount length);
void make_read_only();
PhysicalFile physical() const;
NameCount names() const;
```

`File<F>` checks these exact result types. Keep familiar read/append/sync/
truncate vocabulary from the probe. DiskFile is move-only; moving leaves an
explicit closed source. MemoryFile copies share one per-open handle state and
backing bytes; a new folder.open creates independent per-open state over the
same backing. Destructors close without throwing and do not imply durability.
No public constructor publishes an empty file under its final name: use Folder.

`pin()` first checks the existing process and open state, then returns an owning
file sharing that same per-open state. It neither reopens nor duplicates the OS
handle and does not allocate a new State. Access mode, process identity and
sync poisoning are shared. Closing/moving the original leaves the pin alive;
a fresh Folder::open still has independent health. Native copy construction
remains deleted. `PinnableFile<F>` names this optional capability without
strengthening the base File concept used by older test collaborators.

Read validates arithmetic before I/O and returns fewer bytes only at EOF.
Append and bounded write finish short/interrupted operations as appropriate;
on failure neither reports a completed-byte count. write_at validates the
entire range before touching bytes and never changes length. An empty write
at EOF is valid on a healthy writable file. Caller serialization governs
concurrent mutations; shared sync/mapping guarantees do not make appends atomic.

Health belongs to the open handle: healthy, sync_failed, closed. A failed file
sync poisons that handle. Further append/write_at/sync/allocate refuse with
InvalidFileUse(sync_failed) before an OS call, including empty writes. Read,
identity, length and recovery cutback remain available. A successful **strict
shrink** clears poison; failed shrink, equal-length truncate, larger-length
truncate and heal() do not. Truncate never extends. Shrink does not restore an
overwritten retained byte or establish its durability; the caller must sync
and decide recovery from content. A fresh open is not evidence of old success.

allocate reserves storage through the requested total length, zero-readable
where unwritten; it may extend but never shrink. A smaller target is refused
before mutation. Mapping requires a positive 64 KiB multiple, not allocate
itself. Read-only access refuses mutation. make_read_only acts on this open
file's identity, preserves unrelated attributes and does not revoke existing
handles/mappings or prove contents durable. Its failure alone does not poison
byte-sync state.

Never resize a live mapped file. The implementation rejects mappings known
locally through aliases; callers must coordinate other processes and external
actors. This is not a new distributed mapping-lock protocol. After a mapping
sync failure, a live map is not repaired by truncation.

## 4. Folders, staged creation and compound failure

```cpp
enum class Creation { created, name_taken };
enum class Removal { removed, absent };
struct Leftover { TemporaryName temporary; FileName made_for; };

// DiskFolder and MemoryFolder:
using file = /* corresponding file binding */;
using lock = /* corresponding lock binding */;
std::vector<FileName> entries() const;
file open(const FileName&, OpenOptions = {});
file open(const TemporaryName&);                    // read-only inspection
PhysicalFile physical(const TemporaryName&) const; // metadata query
template<class Prepare> requires std::same_as<std::invoke_result_t<Prepare&, file&>, void>
Creation create(const FileName&, Prepare&&);
template<class Prepare>
std::invoke_result_t<Prepare&, file&> with_temporary_file(const FileName& target, Prepare&&);
Removal remove(const FileName&);
Removal remove(const TemporaryName&);
NamespaceSyncReport sync();
std::vector<Leftover> leftovers() const;
PhysicalFile physical(const FileName&) const;
NameCount names_of(const FileName&) const;

// DiskFolders and MemoryFolders:
using folder = /* corresponding folder binding */;
folder open(const FolderPath&);
folder make(const FolderPath&);
```

`Folder<D>` and `Folders<F>` check these operations; create is checked with a
void(file&) preparation callable. Folder handles keep their directory alive
and copies may share the directory binding. Operations resolve one component
relative to that opened directory. DiskFolders is default-constructible and
uses native paths. MemoryFolders is default-constructible and owns a separate
test filesystem domain. Folder aliases/copies remain in that domain.

Opens use ordinary filesystem filename resolution, including symbolic links.
There is no link-policy option or containment check on the resolved target.
Physical identity refers to the opened object. Removing a name removes the
named entry under ordinary filesystem semantics.

Opening a TemporaryName always requests FileAccess::read_only; it accepts no
write-access option. The returned File provides bounded reads, physical identity
and name count from the same open object. All mutating File operations, including
make_read_only, reject a read-only handle. physical(TemporaryName) supplies
metadata without reading file contents. Either operation reports NotFound if the
name has disappeared, and propagates native I/O errors. Neither removes a name.

entries returns real names; leftovers returns only exact staging forms,
including the decoded intended final name. TemporaryName cannot be constructed
as a final FileName. The private, lossless staging spelling contains an attempt
token and intended native name. New attempts use a version-two spelling with
the unchanged native target component after a fixed 32-hex-digit attempt token;
there is no per-code-unit hexadecimal expansion. Its fixed overhead is 48
native characters, so catalog's largest 157-character target stages in 205.
The complete staging component remains subject to the filesystem's component
limit. Version-one hexadecimal leftovers remain recognized and losslessly
decoded. The recognizer has exact positive/negative and Unicode fixtures.
No automatic cleanup or creator-death inference occurs. Enumeration
order is unspecified; deterministic consumers sort using their own schema.

create's protocol is fixed:

1. Validate the final name; exclusively create a unique staging entry in the
   same folder. Acquire resource/cleanup ownership immediately.
2. Call Prepare once. It may write/preallocate the file, but must not escape
   its borrowed handle, close it or leave asynchronous writes running.
3. Sync completed file bytes; record that identity, not merely its path.
4. Publish with an atomic same-filesystem no-replace operation. Never emulate
   this with exists-then-rename. A competing name is Creation::name_taken only
   after this attempt's staging cleanup succeeds; preserve the winner.
5. Obtain namespace durability: directory barrier where supported; otherwise
   sync this same file **after** it has its final name. Only then return created.

If preparation/publication/durability fails after owning a staging entry,
attempt cleanup of only this attempt's entries. After publication, revalidate
identity before removing the final entry; if ownership cannot be established,
leave it and report uncertainty. A cleanup ownership check does not promise
race-free removal against unrelated actors replacing names concurrently;
callers maintain their namespace/maintenance exclusion. Native identity-bound
operations are preferred where available. Losing creators never remove winners.

```cpp
enum class EntryPresence { present, absent, unknown };
enum class EntryDurability { confirmed, unknown };
struct EntryObservation {
    EntryPresence presence;
    EntryDurability durability;
    std::optional<PhysicalFile> observed_identity;
};
struct CreationObservation {
    IoSubject attempted;
    std::optional<PhysicalFile> attempted_identity;
    EntryObservation temporary;
    EntryObservation final_name;
};
class CreationFailed : public std::runtime_error {
public:
    std::exception_ptr primary() const noexcept;
    std::span<const IoFailure> cleanup_failures() const noexcept;
    const CreationObservation& observation() const noexcept;
};
```

Before any staging resource is obtained, native failure is IoError. Afterwards,
CreationFailed preserves the original callback exception or I/O failure plus
all observed cleanup/restoration/sync failures, even if cleanup succeeded.
Rethrow primary() for the original type. No unobserved entry is labelled absent
or present. Visibility and namespace durability are separate. A surviving
final file may be completely prepared; it is not automatically corrupt. Retry
never overwrites an existing entry: its consumer inspects/revalidates it.

Normal remove reports visible removal/absence; folder.sync establishes namespace
durability separately. Remove of a protected file may temporarily clear its
guard solely to delete that same identity. On failure, attempt restoration.
An ordinary single failure is IoError. If restoration/cleanup also fails,
`CleanupFailed` exposes the same primary()/cleanup_failures() accessors and an
EntryObservation for the subject. Never offer general make_writable().

Its exact inspectors are `primary() -> exception_ptr`,
`cleanup_failures() -> span<const IoFailure>`, `subject() -> const IoSubject&`,
and `observation() -> const EntryObservation&`, all const noexcept. The
exception owns the referenced values; primary can be the preparation callback's
exception rather than an IoError.

make(path) creates missing ancestors and makes their entries durable deepest
first. Repeating it repairs the specified existing-path durability. Required
parent-sync failure propagates; an inaccessible preexisting parent is skipped
only under FILES-26. A private strict directory operation is separate from the
ordinary folder namespace-sync route. On verified local Windows NTFS, it opens
a write handle, matches its volume/file identity against the pinned directory
before flushing, and requires the actual directory flush to succeed. Only an
`open_folder` permission failure can qualify for the preexisting-parent
exception; flush, metadata-query, identity and listing failures propagate.
ReFS and remote/unqualified routes cannot report a directory barrier. The
[Windows rationale](WINDOWS_DIRECTORY_DURABILITY.md) identifies the public
contracts, explicit compositional inference and tested platform boundaries.

## 5. One lock primitive

```cpp
enum class LockHold { alone, shared };
enum class LockStatus { held, released, invalidated, inherited };
template<class Folder> class LockName {
public:
    LockName(Folder&, FileName);
};

// DiskLock and MemoryLock:
using name_type = LockName</* corresponding folder */>;
explicit DiskLock(const name_type&);                 // alone
DiskLock(const name_type&, LockHold);
LockHold hold() const;                              // refuses if not held/inherited
LockStatus status() const noexcept;
DowngradeReport make_shared();
void release() noexcept;
```

The MemoryLock constructors have corresponding names/signatures. FileLock<L>
checks both constructors and these methods. Owners are move-only; release and
destruction are idempotent. Name values retain the folder's binding and can be
copied. Each take opens an independent native owner, creates the file if absent,
and never changes its contents/length. Names/aliases are resolved by physical
file, including symbolic-link targets through ordinary filesystem resolution.
Access failures remain I/O errors.

Taking always fails immediately on contention; there is no blocking lock,
byte-range API, held(name) query, upgrade or legacy compatibility primitive.
hold() describes this owner's mode, not an arbitration query. make_shared on
an already shared owner is a no-op returning the platform's conversion route.
An atomic successful downgrade retains continuous ownership; a non-atomic
successful downgrade owns a shared hold again on return. If conversion fails,
invalidate and release this owner before throwing IoError(downgrade_lock),
including contention during the conversion. Do not report LockBusy there or
leave hold() claiming an exclusive lock. Moves preserve fork/lifetime identity.

Native POSIX implementations use the selected handle-owned flock primitive;
Windows uses nonblocking LockFileEx on one private fixed range. Do not bring
the old process-owned fcntl registry or mixed-lock interoperability forward.
Fork hooks close child copies without issuing an explicit unlock on the
parent's shared description. They do not allocate or clear/free C++ containers
in the child hook. Destroying an inherited owner neither unlocks nor writes for
the parent. Native owners are non-inheritable across program execution.

## 6. Mapping and reservation

```cpp
enum class MappingAccess { read_only, read_write };
class AddressLimit {
public:
    static AddressLimit none() noexcept;
    static AddressLimit below(const void* exclusive_end) noexcept;
};
class ObserverRegistration {
public:
    ObserverRegistration(ObserverRegistration&&) noexcept;
    ObserverRegistration& operator=(ObserverRegistration&&) noexcept;
    ~ObserverRegistration();
    void reset() noexcept;
    bool active() const noexcept;
    ObserverRegistration(const ObserverRegistration&) = delete;
    ObserverRegistration& operator=(const ObserverRegistration&) = delete;
};
template<class Observer>
concept DurableObserver = requires(Observer& observer, base::ByteOffset from, base::ByteCount count) {
    { observer.made_durable(from, count) } noexcept -> std::same_as<void>;
};
class Mapping {
public:
    static base::ByteCount unit() noexcept;          // 64 KiB
    static Mapping map(DiskFile&, base::Alignment, MappingAccess,
                       AddressLimit = AddressLimit::none());
    std::byte* base() const noexcept;
    base::ByteCount length() const noexcept;
    MappingAccess access() const noexcept;
    SyncReport make_durable(base::ByteOffset, base::ByteCount);
    SyncReport make_durable();
    void make_read_only();
    template<DurableObserver Observer>
    [[nodiscard]] ObserverRegistration report_durable_to(Observer&);
};
class Reservation {
public:
    static Reservation reserve(base::ByteCount);
    std::byte* base() const noexcept;
    base::ByteCount size() const noexcept;
};
```

Mapping/Reservation are move-only RAII owners. Their data/length/access getters
require a live owner. A mapping retains backing native resources independently
of DiskFile lifetime, covers the positive full file length and never moves,
grows or follows another mapping. Refuse bad length before native mapping.
Alignment and the trailing address envelope are owned until destruction. The
entire mapped extent must lie below AddressLimit; reject arithmetic overflow
and release every section/view/reservation on failed placement or construction.

Create the file at its full length/backing before map. No body sweep, explicit
prefault or eager zero-write loop is used to make a mapping resident. Initial
read-only and later protection changes are native protection, distinct from
the file's filesystem guard. The raw address does not promise writable access
when access()==read_only; an illicit write faults. Failed protection leaves no
claim that protection succeeded.

Range flush validates before native calls; an empty in-bounds range still syncs
the file's length. Complete the required mapped-page and file-device barriers,
then return SyncReport. Concurrent calls are supported without a stable-snapshot
promise for concurrently changing bytes. Failed mapping sync latches refusal
of later make_durable calls and never emits a success notification. File-device
sync failure also poisons the retained file state. Destroy mappings before any
recovery cutback; callers own recovery policy.

Serialize sync health checks, barriers and success notification through the
retained open-file state. Concurrent calls may queue; they need not perform
native flushes simultaneously. Once an earlier call fails, a queued call
refuses before native I/O; successful calls never clear poison. This is
per-open state, not a process-global claim that another newly opened handle
can repair the failed one. Other processes' mapped access is not blocked by
this local serialization, nor is an atomic byte snapshot promised.

At most one observer registration is active per mapping. The caller retains
the observer and registration; callbacks use the exact requested range after
successful sync and before return. Callbacks are serialized, nonthrowing and
must not recurse/unregister themselves. Test observers preallocate any image
storage. Destroy/reset registration detaches it and waits for in-flight calls;
none starts after detachment returns. Tokens track stable state through mapping
moves and are harmless after mapping destruction. There is no memory mapping
substitute; native helper-process tests exercise actual protection/coherence.

Reservation is immediately zero-readable and writable throughout with lazy
physical backing, and releases its entire range. No public commit/decommit or
per-page activation API is introduced.

## 7. Boot, process and entropy

```cpp
class BootIdentity {
public:
    static base::ByteCount largest() noexcept;       // 64 bytes
    static BootIdentity none() noexcept;
    static BootIdentity from_bytes(base::ByteView);
    base::ByteView bytes() const noexcept;
    bool is_none() const noexcept;
    friend bool operator==(const BootIdentity&, const BootIdentity&) noexcept;
};
class ProcessIdentity;                              // equality, no numeric/PID accessor
struct SystemBoot { static BootIdentity current(); };
struct SystemProcess { static ProcessIdentity current(); };
class SystemUuidSource { public: base::Uuid next(); };
```

BootSource<B>/ProcessSource<P> check source.current() on a const source and
the exact identity result; static native current() also satisfies that form.
FixedBoot/FixedProcess are instance-based test sources with current() const and
set(identity). FixedBoot is explicitly constructed from a BootIdentity and
additionally exposes fail()/heal(). FixedProcess::identified_by(base::Uuid)
creates a deterministic test token without OS access; simulate_fork() changes
that instance's token, preserving copies retained for comparison. These are
test-source administration, not a serialized native process-ID format. Base's counting
UUID source and `ScriptedUuidSource(std::vector<base::Uuid>)` supply deterministic
values. The scripted source exposes faults(), does not consume a value on entropy
failure, and reports IoError(entropy) on exhaustion.

Empty BootIdentity bytes are none; real boot sources must return a nonempty,
stable value. More than 64 bytes raises InvalidBootIdentity(too_long). Native
missing/malformed/unavailable identity raises IoError(boot), never a random or
time-based substitute. Do not equate process startup with boot or silently
change the identity during hibernation/Fast Startup; native behavior is verified
against the agreed boot boundary.

SystemProcess::current() is deliberately not noexcept: first-use native fork
tracking setup may fail with IoError(process_tracking). Native lock/resource
construction establishes tracking before exposing a live owner. Thereafter
the parent token stays unchanged and each child/grandchild differs. Native
calls and fork callbacks live exclusively in the selected platform source.

SystemUuidSource gets fresh native entropy for every request, handles partial
results and sets v4/variant bits through base's UUID API. Entropy failure is
IoError(entropy), with no generated UUID returned and no weak fallback/state
inherited across fork. Windows boot-source feasibility is an implementation
gate, not permission to substitute an unstable identifier.

## 8. Memory controls and crash inspection

File/Folder/Folders concepts and the protocol are shared by disk and memory.
Memory bindings have the same named health, namespace and ownership behavior.
Memory lock identity is its backing object, not a path string. Second names
are explicit controls; do not emulate every native Unicode case rule by an
invented lowercasing scheme.

```cpp
// MemoryFile:
static MemoryFile holding(base::Bytes);
void fail_appends_beyond(base::ByteCount);
void fail_writes_after(base::ByteCount);
void fail_syncs();
void fail_allocations();
void fail_make_read_only();
void heal() noexcept;
base::Bytes bytes() const;                          // snapshot of current bytes
base::Bytes durable_bytes() const;                  // append-prefix inspection only

// MemoryFolder:
void add_name(const FileName& existing, const FileName& second);
void add_name(const TemporaryName& existing, const FileName& second);
void fail_naming();
void fail_syncs();
void fail_locks();
void heal() noexcept;
std::vector<FileName> durable_entries() const;

// MemoryFolders:
void fail_making();
void fail_syncs();
void heal() noexcept;
std::vector<FolderPath> durable_folders() const;

// Each memory owner also exposes:
FaultSchedule& faults() noexcept;
CrashState crash_state() const;
CallTrace trace() const;

class FaultSchedule {
public:
    void fail_on(IoFault, FailureOrdinal, std::error_code);
    void fail_after_bytes(IoFault, FailureOrdinal, base::ByteCount, std::error_code);
    void fail_always(IoFault, std::error_code);
    void heal() noexcept;
};
```

Ordinals start at one when armed, per selected operation in that administration
scope. heal removes schedules, never health poison. Faults distinguish acquire
from downgrade, file sync from folder sync and primary from cleanup calls;
tests can fail both a primary operation and later cleanup. Every matching
attempt is counted, including refusal. Byte cutoffs apply only to operations
with partial byte effects; an inappropriate schedule raises InvalidFaultPlan.
The memory backend uses explicit deterministic error codes, never message
classification or an implicit random fault engine.

`bytes()` is not a durable guarantee. durable_bytes gives an append-only prefix;
after positional overwrites use CrashState, and refuse that shortcut with
InvalidInspection(not_append_only). CrashState owns guaranteed regions, pending
old/new byte alternatives, file lengths and namespace effects. It neither
asserts that a pending overwrite retains its old byte nor assumes atomic writes.

CrashSelection chooses before/after effects by IoEventId through
choose_bytes(event, ByteRange, Persistence), choose_length(event, Persistence)
and choose_entry(event, Persistence). ByteRange is {ByteOffset from, ByteCount
count}; Persistence is before/after. `CrashState::materialize(selection)` returns
an owned CrashImage after validating completed-sync constraints and causal
dependencies; impossible choices raise InvalidCrashChoice. It never rewinds or
mutates live handles. CrashImage exposes bytes(PhysicalFile), length(PhysicalFile)
and entries(FolderPath) for oracle checks. Pending disjoint ranges can persist
out of order; successful barriers constrain all covered choices. CallTrace is
an owned sequence of typed operation/effect records, not an OS log parser.
Inspection is quiescent; memory lock arbitration itself is thread-safe.

### Private temporary files

`with_temporary_file(target, callback)` uses the existing owned staging-name
grammar; `target` is only a naming hint. It never publishes a final name or
changes an existing target. The callback receives a writable file and may
return a move-only value retaining that file and a mapping, or return void.
Reference results are rejected because the callback argument is temporary.
After callback completion, Files removes only the staging name whose physical
identity matches the capture taken before the callback. The callback may move
the file; cleanup does not access the moved-from handle. Retained file/mapping
pins remain usable after unlink. Files also keeps its own independent read-only
physical pin through cleanup, even if the callback moves and closes its file;
native identity reuse cannot make a foreign replacement appear owned.
No file sync or namespace durability barrier
is implied for this private intermediate.

`TemporaryFileFailed` retains `primary()`, `cleanup_failures()` and
`observation()`. The observation carries the attempted temporary subject,
captured physical identity and current name presence/identity with unknown
durability. Callback errors retain their exact exception. Cleanup errors never
delete a foreign physical file substituted under the staging name. A failed
unlink can leave a recognizable leftover for explicit administration.
`TemporaryFolder<D>` is the optional capability concept; the base Folder
contract remains usable by bindings that do not supply this operation.

## 9. Native policy and package contract

Generic BasicFile/BasicFolder/protocols remain header-only templates over an
operations policy. The operations seam provides opaque RAII file/folder/lock/
mapping/reservation owners and native read/write, barrier, publication, identity,
protection and source operations. Raw values exist only inside the selected
adapter. MemoryOperations and scripted operations implement the same seam.
Shared health and creation protocols must not be reimplemented independently
inside each OS source.

`gyldan::files` exports generic/memory headers and depends only on base.
`gyldan::files_native` adds the selected compiled OS glue, selected include path
and system libraries, and links files. Disk aliases require files_native;
memory-only consumers need no native object file. No virtual OS-dispatch layer
or new external library is required.

Native source selection, probe reuse and mandatory first-build verification
are specified in DESIGN sections 15–17. No requirement is met merely because
an API has now been selected.


Implementation note: if recursive make encounters a namespace-sync route that
requires a post-name **file** barrier, it throws IoError(sync_folder,
operation_not_supported). It cannot use that route as evidence that a directory
ancestor is durable. Windows recursive make now has a separate strict barrier on
verified local NTFS; ReFS and remote/unqualified routes retain this refusal.
Opening existing directories remains available subject to normal permissions.
This distinction does not change the ordinary file-publication protocol.
