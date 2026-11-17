# gyldan-files design

Status: 18 November 2026. Generic/memory and Linux/macOS/Windows native bindings
are implemented. [VALIDATION.md](VALIDATION.md) records test evidence and remaining
acceptance gates; this is not full requirement acceptance. Windows durable
recursive creation now uses a strict barrier on verified local NTFS. ReFS,
remote volumes and unqualified routes refuse honestly. The local acceptance
results and explicit documentation inference are recorded in
[Windows directory durability](WINDOWS_DIRECTORY_DURABILITY.md); the expanded
GCI qualification is complete for the tested configurations. Both Windows hosts
were verified as Windows 11, despite legacy `win10` aliases.
[REQUIREMENTS.md](REQUIREMENTS.md) is authoritative. The shared
[design brief](../../dev-docs/DESIGN_BRIEF.md) and
[contract record](../../dev-docs/DEPENDENCY_CONTRACTS.md) govern coordination.
[API.md](API.md) selects first-build names, signatures and ownership rules.

## 1. Responsibility and scope

This repository owns the operating-system boundary: file I/O, physical file
identity, folders, staged publication of names, shared/exclusive nonblocking locks,
address reservation and mapping, durable flush, filesystem read-only guards,
boot identity and OS-backed
random UUIDs. It understands bytes, names and handles; it never interprets a
database header, journal frame, segment, generation or model object.

Its only Gyldan production dependency is gyldan-base. Use base's UUID, byte
containers, byte counts/offsets/alignments and named representation access.
`SystemUuidSource` belongs here under BASE-24; base contains its concept and
deterministic test source. Catalog, journal, mapped and shared consume files
contracts, never platform handles. Test-only dependencies are gyldan-testing
and GoogleTest.

Implementation ownership is this repository's public contracts, generic and
memory implementations, three platform bindings and tests. Consumers retain
their formats and recovery policy. Do not add model knowledge, a new Gyldan
dependency, format migration or an external-library change to solve a local
platform problem.

FILES-1 and TEST-41 establish that the
exclusive OS boundary applies to production database code. The test-only
gyldan-testing harness must also create temporary files and spawn/kill helper
processes under its own requirements and base-only dependency. It does not
provide a second production file/lock implementation.

## 2. Module structure

The modules separate protocol from system calls; section 15 selects their paths:

| Module | Responsibility |
| --- | --- |
| `types.h`, `errors.h` | Opaque names and identities, typed counts, access modes and named failures. |
| `file.h`, `folder.h`, `lock.h` | Concepts, capability checks and ownership contracts. |
| `basic_file.h` | Header-only I/O loops, range checks and file-health state machine over a platform policy. |
| `basic_folder.h` | Header-only staged-create protocol and its cleanup ownership. |
| `memory_file.h`, `memory_folder.h`, `memory_lock.h` | Deterministic in-memory bindings and fault/crash controls. |
| `mapping.h`, `address_reservation.h` | Fixed whole-file mappings, writable zero-filled anonymous reservations, protection and flush contracts. |
| `system_sources.h` | Boot/process identities and v4 UUID source over selected platform operations. |
| `platform/<system>/` | One selected binding for macOS, Linux or Windows, with identically named headers and a platform translation unit where needed for OS calls. |
| `tests/worlds.h` | Disk and memory worlds, fault schedules and native process fixtures. |

Generic policies, containers and testable protocols are header-only templates.
The selected OS glue is the source-file boundary required by FILES-3; it is
not a reason to move protocol logic into a linked, nonsubstitutable class.
The build selects source/header paths. Project source contains no `#if`,
`#ifdef` or conditional declaration attributes. Every control-flow body is
braced. A syntax-aware check parses all platform source trees, including those
not selected for the host, and checks braces and conditional directives.

## 3. Shared types, ownership and errors

`FileName` is one directory entry, not an arbitrary path. Reject empty names,
separators, NUL, `.` and `..`. Preserve the native spelling of enumerated
entries; do not case-fold, normalize Unicode or assume all POSIX names are
UTF-8. Catalog generates its own portable lowercase ASCII names. Conversion
to OS character types happens once in the platform adapter. Diagnostics retain
native path information without making malformed text a second exception.

`PhysicalFile` is an opaque identity obtained from the open file: device and
inode on POSIX, volume identity and file ID on Windows. `LinkCount` is a typed
quantity with a named `has_other_names()` question. Neither is derived from a
path or file contents. Memory bindings assign identity to the backing object;
adding a name preserves identity, copying contents creates another identity.
Identity is meaningful while the backing file remains alive, not as a durable
database UUID.

Disk owners are movable, not implicitly copyable. A mapping retains ownership
of the backing OS file resource independently of the caller's `DiskFile`
variable. Memory-file copies share both their backing contents and the
per-open handle state; a fresh folder open creates a new handle state over
the same contents. Destructors release resources without throwing or claiming
that a close makes bytes durable. Explicit operations report failures.

All public sizes and positions use semantic types. Raw descriptors, handles
and native offsets stay in platform adapters. `IoError` retains the failed
operation, the system's error code and the file/folder subject as FILES-8
requires; additional named classifications are a design choice. Missing
names use `NotFound`, taken names use `Creation::name_taken`, and contention
uses `LockBusy`. Permission or inspection/listing/removal failure is an I/O
error, never missing or busy. Add operation names for folder
sync, positional write, protection, boot identity and entropy rather than
mislabeling them as append or lock errors. Error text is built only on a
failure, following BASE-60 through BASE-62.

## 4. File contract and health state machine

The `File` contract includes `length`, positional `read`, `append`, bounded
`write_at`, `sync`, shrinking `truncate`, `allocate` and the selected
`make_read_only()` filesystem guard. `read(at, count)`
returns fewer bytes only at EOF. Its arithmetic is checked before entering
the OS; a huge requested length is never narrowed silently. Short successful
reads/writes and safe
interrupted calls are completed in the platform loop. An unrecoverable append
failure reports no completed-byte count: some bytes may have reached the file.
Append ordering assumes the caller owns the writer lock; this layer does not
make a multi-call transaction atomic.

The handle has named states:

| State | Allowed operations and transition |
| --- | --- |
| healthy | Reads, appends, bounded writes, sync and truncation. A successful sync records the bytes made durable. |
| sync_failed | Reads, length/identity queries and cutback remain available. Appends, positional writes and sync refuse before making an OS call; no unrelated operation clears the failure. |
| closed | No operation except destruction or move replacement. |

A failed sync enters `sync_failed` even if some or all bytes actually reached
storage. A successful cutback clears the operation refusal in FILES-13 but
never proves retained bytes durable or restores overwritten bytes. A failed
cutback leaves the poison intact. The owner supplies the cutback boundary
and decides whether another sync is safe; files has no commit-boundary
knowledge. `truncate(count)` never lengthens: a count above the present length
is a no-op and does not constitute recovery cutback. `heal()` controls injected
faults only. Clearing file-handle poison never revives a stopped journal
writer under JRN-34 and JRN-35.

Ordinary reads and physical-identity queries remain available after poison so
that the journal can diagnose its end. A new open has a new file object, but
that is not a declaration that the old writes succeeded: journal recovery
must still determine the state from bytes. Separate handles do not share a
process-global poison cache.

### Bounded writes

FILES-17 requires `write_at(ByteOffset, ByteView)` on `File` for a range
already within the file. Both disk and memory bindings implement it. It
cannot grow the file, rejects an out-of-bounds range before writing,
promises no atomicity and reports no partial byte count on failure. It
shares the sync-poison state. The same file sync covers appends and these
overwrites. The journal uses it for the two end-record slots of JRN-54;
JRN-31 and JRN-55 own their durability ordering and recovery rules.

Truncation after failed append can remove newly appended bytes; it cannot
undo earlier positional overwrites. The journal must validate redundant end
slots rather than assume its older slot was restored. A mapped-file owner
whose durable header write failed abandons trust and rebuilds/reopens through
its own protocol. Files does not claim truncation repairs arbitrary formats.

### Filesystem read-only guard

FILES-18 adds `File::make_read_only()` because mapping protection and byte
writes do not change filesystem permission metadata. Apply it through the
already-open file object, retaining physical identity rather than resolving
a pathname again. The POSIX binding uses the descriptor's mode with write
bits removed via [fchmod](https://www.man7.org/linux/man-pages/man2/fchmod.2.html).
The Windows binding preserves other attributes while setting
`FILE_ATTRIBUTE_READONLY` through
[SetFileInformationByHandle with FileBasicInfo](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-setfileinformationbyhandle).
The existing handle must have the metadata access needed for that operation;
platform opening policy arranges it for files the caller may finish.

This is a filesystem guard, distinct from `Mapping::make_read_only()` and
its address-space write fault. Existing writable descriptors and mappings
may remain writable; privileges, ACLs and filesystem semantics can also
limit the guard's effect. No ACL rewriting or hostile-writer protection is
promised. The operation changes neither file bytes nor length, and supplies
no checksum, seal or durability evidence. A public permission query is not
needed and no reader may skip validation based on permission state.

Mapped owns the required sequence: make the body durable, use the existing
bounded write for its seal, sync that seal, then call this setter. Files
does not interpret that seal. Failure raises `IoError` with operation
`make_file_read_only`, native code and subject; it neither erases prior sync
success nor truncates or rewrites contents. A failed permission update is
not a failed file-byte sync and does not enter `sync_failed` by itself.
Permission metadata may need reapplication after a crash; its presence or
absence never changes content-validation rules.

## 5. Durability and the boundary of a guarantee

`File::sync()` reaches the strongest required device-flush operation and
propagates failure. It is not implemented as a stream flush or close. Proposed
bindings are Linux `fsync`, macOS `F_FULLFSYNC`, and Windows `FlushFileBuffers`.
For mapped modifications, `Mapping::make_durable(range)` first completes the mapping
flush and then the file's device flush; the operation includes file metadata.
The Windows sequence is `FlushViewOfFile` followed by `FlushFileBuffers` as
documented by [Microsoft](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-flushviewoffile).
Apple documents that [F_FULLFSYNC](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/fcntl.2.html)
requests flushing of the drive cache in addition to the work of `fsync`.

These guarantees assume a filesystem/device honoring successful flushes.
FILES-16 explicitly permits the ordinary sync when the filesystem does not
offer the stronger device-reaching call; lack of that call alone is not an
error. The platform policy distinguishes unsupported stronger sync from a
real failure of the selected operation and exposes its selected capability
to tests. Loss or corruption of a volume during the same boot is not
detected by a boot identifier. Nothing here makes raw mapped loads immune to
OS page-in faults; tests isolate such faults in helper processes. Recovery
after a mapped access failure belongs to shared/mapped, not a signal handler
that pretends an arbitrary C++ dereference succeeded.

Folder-entry durability is separate from file-byte durability. On a system
that supports it, sync the containing directory after changing names. Where
the system cannot sync a folder itself, FILES-28 makes `Folder::sync()` a
no-op and requires the newly named file to be synced after publication.
The platform binding implements this capability route rather
than inventing an unsupported-directory refusal. Microsoft's
[directory-handle documentation](https://learn.microsoft.com/en-us/windows/win32/fileio/obtaining-a-handle-to-a-directory)
does not alone establish a portable directory-flush equivalent. The general
Windows `Folder::sync` retains the FILES-28 route; recursive directory creation
uses the separate strict local-NTFS operation described below. This avoids
adding parent-directory write-access requirements to ordinary file publication.

## 6. Folder and staged-creation protocol

`Folder` supplies exact-name lookup, enumerated entries, open, staged create,
remove and namespace sync. Opens use ordinary filesystem resolution, including
symbolic-link targets; there is no link-rejection or target-containment policy.
Physical identity and link count describe the opened object. Sorting is a caller
decision; enumeration never
defines database replay order. Catalog controls database naming and file
headers. Files owns a reserved temporary-name namespace disjoint from names
accepted for final publication. It exposes `is_staging_name` and `leftovers`
so catalog can ignore staging entries without understanding their contents.
The temporary spelling encodes its intended real name and a unique attempt
token; `leftovers()` returns that real name only for an exact temporary-form
match. New attempts preserve the native target verbatim after a version-two
prefix and fixed-width attempt token (48 native characters of overhead).
Unlike the earlier per-code-unit hex encoding, this keeps the largest catalog
basename's staging component within ordinary filesystem limits. Version-one
leftovers are still decoded. Similar-looking ordinary names are not leftovers. No unasked cleanup
runs during listing or opening.

Creation is one state machine:

1. Validate the final name and exclusively create a unique staging entry in
   the same folder. Acquire its RAII owner immediately, before any callback,
   allocation or durability operation can fail.
2. Give the writer callback the file. It writes header/body bytes or
   preallocates the desired length. No final name exists yet.
3. Make that complete file durable. Failure leaves no final name.
4. Publish by a same-filesystem atomic no-replace rename. If another creator
   won, return `Creation::name_taken`; preserve the winner and clean only this
   attempt's staging entry.
5. Make the namespace update durable using folder sync, or the post-name file
   sync of FILES-28, then return `Creation::created`.

Linux no-replace rename, macOS exclusive rename and Windows same-volume
no-replace move are platform bindings to the same operation; do not emulate
no-replace as “check then ordinary rename.” A supported equivalent may use
link/unlink only if its transient extra name is accounted for and final
success establishes the expected link count. The preferred rename route
avoids exposing an extra hard link to catalog's written-file checks.

If a step after publication fails, FILES-27 requires attempting cleanup of
this attempt's real name. Retain its physical identity and cleanup ownership;
never remove a competing creator's file. A losing creator removes only its
own staging entry. Successful cleanup leaves no final name from this attempt,
so ordinary retry can create it again.

If cleanup removal or its namespace sync also fails, preserve both original
and cleanup errors, each with operation, native code and subject. The selected
CreationFailed diagnostic also carries the attempted path and any observed remaining
entry's path/physical identity when available, distinguishing that observation
from merely knowing which file was originally created. A failed inspection or uncertain
remove/sync must not become a claim that the entry is present or absent.
Even an observed current absence need not prove durable namespace absence
after a failed sync. No outcome reports success before durable naming.

The final-named file can contain the fully prepared, synced bytes from step 3;
failed name durability does not establish incomplete or corrupt contents.
On retry, an existing entry is inspected and revalidated by its owning
consumer. `create` retains no-replace behavior; neither retry nor cleanup
overwrites a winner. Files supplies compound diagnostics without interpreting
file formats or treating this as a model transaction's unknown commit outcome.
The failure semantics are settled; API.md now selects the diagnostic accessors.

`leftovers()` reports staging names, not proof that their creators have died
or permission to delete them. A creator's RAII owner removes only its own
unpublished staging entry. A general cleanup pass requires the caller to
establish creator quiescence through its maintenance protocol; files does
not guess from age or PID, and it does not race creation with an automatic
sweeper. The memory world models the same ownership. Shared owns the
database-level coordination needed to remove abandoned entries safely.

Removal changes only a named directory entry. An open mapping/handle can keep
the underlying file alive. POSIX unlinks naturally have this behavior;
Windows opens must use compatible sharing/deletion flags. This is necessary
for rebuilds while readers still hold old mappings. Identity must be checked
on the open handle rather than inferred from a name subsequently reused.

Filesystem protection must not defeat authorized removal or replacement.
Windows [DeleteFile](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-deletefilew)
rejects a file carrying its read-only attribute. The removal adapter therefore
uses an identity-bound handle operation or clears that attribute only as part
of removing that file, preserving other attributes. It never exposes a public
make-writable operation or permits rewriting a finished body. If removal then
fails, attempt to restore the guard and preserve both failure diagnostics;
do not claim deletion or protection success. Existing consumer maintenance
exclusion and stale-reader lifetime rules still govern replacement.

`Folders::make(path)` walks and creates missing ancestors, retaining which
entries this call created. It syncs the relevant parent entries deepest first
before success. Calling it for an existing folder also repairs durability of
the folder's own entry and each otherwise-empty ancestor holding only the
path down. A parent this call did not create and cannot open for sync is
skipped; inability to sync a parent whose entry it created is an error.
The memory binding records these namespace guarantees and can interrupt each
creation/sync step, so retry verifies FILES-25 through FILES-26 rather than
merely treating existence as success.

`BasicFolders::make` selects a private `Ops::sync_directory` when supplied,
otherwise retaining the existing operation set's `sync_folder`. Linux and macOS
delegate to their existing directory barriers; memory retains its durability
images and injected faults. Windows verifies NTFS plus a complete local disk
device-information result on the pinned directory. It opens the path with
`CreateFileW(GENERIC_WRITE, FILE_FLAG_BACKUP_SEMANTICS)`, compares volume serial
and file ID against the pinned original before flushing, then requires
`FlushFileBuffers` success. A different identity is refused before receiving a
barrier. Directory type validation also prevents regular-file success.

Writable synchronization-handle acquisition reports `open_folder`. Its
permission denial is skippable only for an applicable preexisting entry under
FILES-26; an actual `sync_folder` failure is never that exception. Existing
Windows ancestors are not preemptively required to grant list access during the
mkdir walk. ReFS, remote devices and unknown capabilities cannot stand in for a
directory barrier. See [the documentation chain and probe evidence](WINDOWS_DIRECTORY_DURABILITY.md).

## 7. One lock primitive, with explicit fork handling

`DiskLock` owns a separately opened lock-file handle and a shared or exclusive
hold. Its `name_type` is one value containing the folder and lock filename;
construction from that value takes the lock exclusively by default, satisfying
the named-exclusion contract of GEN-60. Taking it is always nonblocking and
returns a live owner or raises `LockBusy` only for contention. Create the lock
file if absent without changing an existing file's contents or length. Other
open/create/lock failures retain their I/O error. Every attempt uses an
independent open: exclusive holds exclude all others, while shared holds
coexist within and across processes. Moves transfer ownership; copying,
descriptor exposure and implicit duplication are prohibited. Closing another
file handle cannot release the lock. Catalog chooses the lock filename; files
never derives it from a journal or database path.

The proposed POSIX binding uses `flock` with shared/exclusive and nonblocking flags.
The Windows binding uses `LockFileEx` with the selected hold and fail-immediately flags
on a fixed nonempty byte range of a dedicated file. There is one Gyldan
primitive despite the different OS implementations. Do not introduce POSIX
process-owned record locks or an auxiliary compatibility lock.

The OS primitive arbitrates by physical file, so hard links, symbolic links
and case aliases reach the same lock. Per-owner state transitions and memory
backing lock counts are synchronized: two racing exclusive acquisitions have
exactly one winner. `make_shared()` downgrades the holder's exclusive lock in
place. Use an atomic platform conversion where available. If a platform's
conversion exposes an interval and another owner wins, report an I/O error
and treat the original hold as possibly lost; its owner gives it up. No
in-place shared-to-exclusive conversion is exposed. Tests cover failure and
the intervening-holder case rather than promising atomic downgrade everywhere.

The ownership distinction is essential: [flock's documented semantics](https://www.man7.org/linux/man-pages/man2/flock.2.html)
associate a lock with its open file description, including duplicated and
fork-inherited descriptors. It does **not** satisfy FILES-32 by itself.
Maintain a process-local registry of owned lock descriptors and register
fork handlers before the first lock is created. Serialize registry changes
against fork. In the child, close every inherited lock descriptor without
calling unlock, invalidate its C++ owner, and reset the child's registry.
No child path may execute the normal explicit-unlock destructor against an
inherited description. The parent retains its own description and lock.
Child callbacks use preallocated registry storage and async-signal-safe
operations; they do not allocate or log. Every file, folder, lock, mapping and
section handle is noninheritable across program launch; POSIX descriptors use
close-on-exec at creation. This includes resources acquired on failure paths.

Windows handles are noninheritable; [LockFileEx](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-lockfileex)
also documents that inherited handles do not give a child ownership of the
locked range. Abrupt termination releases the owner's lock, allowing the short
OS delay in FILES-34. Fork is exercised
inside a separately spawned POSIX helper: this tests FILES-32 without having
the main GoogleTest process fork while it owns unrelated fixtures.

Multiple-lock ordering is a consumer's policy. Shared orders unit locks by
stable identity for merge and releases any partial acquisition on refusal.
Files provides neither waiting, retry policy nor database-wide exclusion.

## 8. Address reservation and mappings

A mapping covers one complete, already-sized file and never changes length or
address (FILES-40/41). Validate a whole multiple of the 64 KiB mapping
unit before mapping; other lengths raise `BadMappingLength`. Reserve an
alignment-sized envelope sufficient for the full file, map at the requested
aligned start, and keep the trailing addresses through the next alignment
boundary unavailable to other allocations for the mapping's entire lifetime.
An optional upper address bound applies to the entire file mapping. Reject
an unacceptable placement with `MappingOutOfRange` and release every mapping,
section and reservation from that attempt.

No operation here grows or truncates a mapped file. A new segment is allocated
at its full requested length before mapping, through FILES-43. The first
build retains that length after sealing.
The platform allocation
policy reserves backing storage and guarantees unwritten bytes read as zero;
only where preallocation is unsupported may it fall back to setting the file
length. Lack of space on a supported preallocation route is an allocation
error, not a reason to select that fallback. Allocation can wait behind a
volume sync, so consumers prepare files ahead of their commit path.

Do not implement full-length creation or mapping by sweeping the mapped body
with reads, zero writes, explicit prefetch or prefaulting. Use the supported
zero-readable backing allocation route and let actual accesses demand pages.
Disk preallocation reserves storage; it is not a request to populate every
mapped page in resident RAM. OS caching, read-ahead and pages already resident
from another open mean exact residency is not an application guarantee.
Tests instrument application touch ranges and explicit population requests;
native residency observations supplement them without asserting an exact page
count. Consumers separately own necessary headers and explicit integrity reads.

Platform bindings may reserve and replace owned address regions or use a
native aligned-map mechanism. Exact API spelling and supported OS versions
are implementation choices to validate on all three targets. No grow/follow
API or higher Windows version becomes required merely from a chosen mapping
strategy. A mapping retains its backing handle and any platform section
resource until destruction. Independently opened shared mappings of the same
local file see one another's writes without a refresh call; consumers own
publication ordering above raw byte coherence.

Read-only access is selected when mapping. `make_read_only()` protects an
existing writable mapping in place; the address and length stay unchanged and
an illicit write faults. `make_durable(from, count)` validates its requested
range and flushes the mapped bytes plus the file's length to the required
sync boundary; it may flush additional bytes. The whole-file overload uses
the same path. Concurrent sync calls are safe while other threads/processes
read or write their own mappings. They do not imply an atomic application
snapshot or replace the consumer's writer protocol. Failed sync is reported
and invalidates durability trust; never truncate a live mapped file as repair.

A test-only durable observer receives each exact requested range after its
device sync succeeds and before the call returns (FILES-71). Retain its
explicit lifetime registration, serialize concurrent callbacks or document
an owned thread-safe observer adapter, and preserve one notification per
successful requested operation. Native tests use these notifications to
maintain the guaranteed durable image under controlled concurrent writes.
A failed sync emits no successful-range notification.

`Reservation::reserve(size)` provides an anonymous, zero-filled region that
is immediately readable and writable throughout, with physical memory used
only for pages written (FILES-45). Sparse address tables therefore need no
public commit/decommit operation. The platform adapter chooses a lazy backing
mechanism; an inaccessible reservation requiring later per-page calls would
not meet this contract. Reservation destruction releases the whole range.

There is no memory binding for mapping itself. Heap segments belong to
generations; real-file/process fixtures exercise native mapping, protection,
alignment, range flush, whole flush and address-limit cleanup on every target.

## 9. Boot and entropy sources

`BootIdentity` is an opaque value, distinct from `Uuid`; consumers only store
and compare it. `SystemBoot::current()` must agree across processes and remain
stable for one boot. Its stored representation is at most 64 bytes and
round-trips exactly. `none()` is distinct from every real identity; an oversized
representation is refused. Failure is an I/O error with `IoFault::boot`,
never a fresh random
value, current timestamp or rounded “now minus uptime.” The latter can differ
between processes or change when clocks are adjusted.

The proposed Linux source is `/proc/sys/kernel/random/boot_id`, whose
per-boot stability is described in the
[kernel documentation](https://docs.kernel.org/6.9/admin-guide/sysctl/kernel.html#random).
The macOS source is the boot-session UUID supplied by the kernel; its current
desktop availability is checked in the first native milestone. The Windows
candidate is the system boot-environment identifier, queried behind the
platform adapter; its supported access route and behavior across restart,
hibernate and Fast Startup require the targeted feasibility check in section
13. The design deliberately does not equate a process start with a system
boot. Inability to obtain a stable identity is an explicit open refusal,
not authorization to trust old unsynced pages.

`SystemUuidSource::next()` obtains fresh OS entropy for all 16 UUID bytes on
each call, then sets the v4 version and variant bits. Proposed bindings are
macOS `arc4random_buf`, Linux `getrandom`, and Windows `BCryptGenRandom` using
the system-preferred RNG. There is no userspace pseudo-random state to copy
across fork and no fallback to time or a weak seed. Partial reads and entropy
errors are handled by the platform adapter; failure returns no UUID. The
concept's in-memory implementation is base's counting source or an injected
sequence/failure source. Test boot sources return fixed identities and can
simulate a boot transition explicitly.

## 10. In-memory model and deterministic faults

`MemoryFolder` owns backing objects and a namespace of names to identities.
Open handles outlive removal of names. File contents, namespace updates and
lock state are separate so power-loss simulation can distinguish a durable
file whose final name was never made durable from a visible name whose bytes
were not flushed. `MemoryLock` is keyed by backing identity, not spelling,
and models shared counts, an exclusive owner and downgrade outcomes under a
thread-safe backing guard. The model can expose aliases for FILES-14 and
FILES-24 tests without adding catalog policy.

The FILES-18 memory setter records a filesystem guard on the backing identity
and has an injectable I/O failure. It leaves bytes, durability guarantees and
existing handle capabilities unchanged. Test controls inspect this metadata
without adding a production status API; modeled removal handles the guard
through the same authorized removal path. Mapping revocation is not simulated
by this flag.

For append-only use, `MemoryFile` tracks current bytes, successfully durable
bytes/length, pending writes and fault settings. `bytes()` shows the current
image that may have reached storage; `durable_bytes()` gives the immutable
durable prefix in this append-only case. A failed append writes exactly the
bytes allowed by `fail_appends_beyond`, then raises without a reported count.
A failed sync does not advance the durable guarantee and poisons the handle.
A positional-write failure applies the configured byte cutoff only inside the
validated range, preserves file length and reports no byte count.
`heal()` removes scheduled failures but does not remove poison. Truncation and
its sync are separately recorded effects.

Positional overwrites and namespace operations require more than a durable
prefix counter. The proposed crash model records guaranteed regions plus
old/new alternatives for pending ranges, file length and namespace entries.
An overwritten previously durable byte is not falsely reported as guaranteed
to retain its old value. Tests choose a reproducible crash image from those
alternatives, including partial writes and out-of-order persistence; a
successful sync constrains the covered choices to the new state. The simple
`durable_bytes()` view is used only where its append-prefix contract applies;
the richer named `CrashState` interface drives end-slot, seal and folder tests.

Fault schedules name the operation and ordinal, optionally a byte cutoff.
They cover read, append, positional write, truncate, file/folder sync, create,
publication, remove, lock acquisition/downgrade, file allocation, recursive
folder creation, boot and entropy. An event log records attempts and
successful effects, letting consumers count I/O without parsing messages or
depending on wall time. Tests can replay the same operation sequence exactly.
No randomness in the fault engine is implicit.

## 11. Design rationale

The reasons for each OS contract accompany its protocol above. The
[shared design rationale](../../dev-docs/DESIGN_RATIONALE.md) connects
entropy, lock ownership, failure state and durable publication across the
database's repository boundaries.

## 12. Requirement coverage and acceptance

The file/folder contract suite is owned here and instantiated over disk and
memory worlds. Tests of memory-only fault controls complement, rather than
replace, native OS acceptance. Catalog/journal/shared own their format and
recovery suites and instantiate them over these supplied bindings.

| Requirement | Design | Acceptance check |
| --- | --- | --- |
| FILES-1, FILES-2 | Sections 1–3 | Audit production OS boundary and no model/format imports; keep test-only OS helpers separate. |
| FILES-3, FILES-4 | Sections 2, 5, 7–9 | Build/run on macOS, Linux and Windows; parse every platform source for brace and conditional rules. |
| FILES-5 | Sections 4, 6–7, 9–10 | Every non-mapping interface has the same memory contract suite and demand failures. |
| FILES-6 | Sections 7–8 | Race two exclusive takes: one winner; concurrent mapping flushes during mapped readers/writers remain safe. |
| FILES-7 | Section 7 | Spawn a program while each resource kind is live; it inherits no file/lock/mapping handle and cannot prolong a lock. |
| FILES-8, FILES-9 | Section 3 | Preserve operation, native error code and subject; permission/list/remove failures are I/O, missing and contention are distinct. |
| FILES-10, FILES-11 | Sections 4, 10 | Empty/end/short reads, appends and shrinking truncation; fail every partial append cutoff without exposing count. |
| FILES-12, FILES-16 | Section 5 | Verify device-sync sequence, ordinary-sync fallback only for unsupported stronger operation, and propagation of actual sync failure. |
| FILES-13 | Sections 4, 10 | Failed sync refuses append/write/sync; healing faults does not clear poison; failed cutback preserves it, successful cutback does not restore overwritten bytes. |
| FILES-14 | Sections 3, 10 | Aliases and open handles compare physically equal; copying contents yields different physical identity. |
| FILES-15 | Section 4 | Truncating above length is unchanged; ordinary unmapped-file cutback plus sync preserves retained bytes/identity and establishes smaller EOF. Exercise journal rollback boundaries and truncate/sync failures without a rollback-of-I/O claim. |
| FILES-17 | Sections 4, 10 | Start/middle/end writes preserve all other bytes and length; bounds refusal is mutation-free; exhaust partial-write and sync/crash combinations. |
| FILES-18 | Sections 4, 6, 10 | Disk/memory setter preserves bytes/length/identity; exercise aliases, future-write guard and existing-handle/mapping limitations. Inject permission failure after byte sync; validation stays unchanged. Remove/replace a protected file; restore guard after failed removal where possible and preserve compound failure diagnostics. |
| FILES-20, FILES-21 | Section 6 | Disk/memory namespace suite; interrupt every creation step and never expose incomplete bytes under a final name. |
| FILES-22 | Section 6 | Two spawned creators race: exactly one wins and losing cleanup preserves winner identity/bytes. |
| FILES-23 | Section 6 | Exact temporary forms return intended real name; near matches are ordinary; no implicit deletion. |
| FILES-24 | Sections 3, 6 | Alias/removal updates name count and successful staged creation leaves one final name. |
| FILES-25, FILES-26 | Section 6 | Create nested folders, interrupt each sync, retry existing path, inspect deepest-first guarantees and required versus skippable inaccessible parents. |
| FILES-27, FILES-28 | Sections 5–6 | Fail post-name sync: successful cleanup removes own name; failed cleanup preserves both causes and observed path/identity facts without false namespace certainty. Retry inspects existing entries and preserves winners; unsupported folder sync uses post-name file sync. |
| FILES-29 | Sections 3, 6 | Missing opens use NotFound; existing creates are taken; neither is generic I/O failure. |
| FILES-30, FILES-31 | Section 7 | Same/cross-process exclusive refusal and ownership survives unrelated opens/closes; lock belongs to its acquiring handle. |
| FILES-32 | Section 7 | Fork helper: inherited owners hold nothing; child destruction cannot unlock/write for parent; parent remains functional. |
| FILES-33, FILES-34, FILES-35 | Section 7 | Immediate named busy, eventual acquisition after killed owner, and one primitive for both hold modes. |
| FILES-36, FILES-37 | Section 7 | Missing lock file created; taking/releasing leaves contents and length unchanged; noncontention failures preserve I/O detail. |
| FILES-38 | Sections 7, 10 | Hard-link, symbolic-link and applicable case aliases arbitrate on one physical file, with memory second-name equivalent. |
| FILES-39, FILES-72 | Section 7 | Same/cross-process shared holders coexist, exclude exclusive takes, and downgrade permits new sharers; test failed downgrade and possible loss of hold. |
| FILES-73 | Section 7 | Instantiate generic named-exclusion code using only lock type/name value; default construction from name takes exclusively. |
| FILES-40, FILES-41 | Section 8 | Whole-file aligned map, reserved trailing alignment gap, immutable addresses/length and no mapped-file resizing. |
| FILES-42 | Section 8 | Concurrent processes observe shared writes without refresh; test independently opened mappings. |
| FILES-43 | Section 8 | Preallocation failure occurs before mapping; unwritten bytes zero; unsupported-preallocation path uses full length and documents its later-space-fault limitation. |
| FILES-44, FILES-48 | Section 8 | Read-only initial map and in-place conversion preserve address/length and fault on illicit write in a helper process. |
| FILES-45 | Section 8 | Entire anonymous range immediately reads zero and permits sparse writes without any additional call; native mechanism demonstrates lazy backing. |
| FILES-46, FILES-47 | Sections 5, 8 | Range and whole sync include file length and selected device barrier while other processes retain mappings. |
| FILES-49 | Section 8 | 64 KiB multiples accepted; nonmultiples refused with BadMappingLength before any map escapes. |
| FILES-50, FILES-52 | Section 9 | Processes agree within boot; reboot source changes; unavailable identity is I/O, never invented/empty. |
| FILES-51 | Section 9 | UUID version/variant, entropy failure, no inherited PRNG sequence and independent parent/child requests. |
| FILES-53 | Section 9 | Parent token unchanged after fork, child differs, grandchild differs again; controlled source on systems without fork. |
| FILES-54 | Section 9 | Exact identity byte round trip, 64-byte maximum, oversized refusal and none distinct from every real identity. |
| FILES-60, FILES-61 | Section 10 | Exhaust append/write/sync failures; inspect guaranteed regions and old/new permitted crash images, including overwrite of durable bytes. |
| FILES-62, FILES-63 | Section 10 | Memory namespace/lock outcomes match disk suite including same-process shared and exclusive holds/downgrade. |
| FILES-64 | Section 9 | Fixed UUID/boot/process values, controlled fork/reboot and boot failure. |
| FILES-65 | Sections 6, 10 | Inject naming and namespace-sync failures and inspect guaranteed/permitted entries at each stage. |
| FILES-66 | Sections 7–10 | Inject allocation, lock acquisition and downgrade I/O failures with unchanged required ownership/cleanup invariants. |
| FILES-67 | Sections 6, 10 | Memory recursive-folder creation/retry reproduces guaranteed entries and each configured failure. |
| FILES-68 | Sections 3, 7, 10 | Memory second name preserves identity, increments count and reaches the same lock. |
| FILES-70 | Section 8 | Refused placement at/past bound leaves no map/section/reservation; accepted complete map lies below bound. |
| FILES-71 | Section 8 | Each successful requested range reaches observer before return; durable-image fixture matches reported ranges under controlled writes. |

Journal owns tests proving its two end-record slots protect acknowledged
commits through two syncs; files supplies bounded-write fault/counter evidence
without knowing journal framing. Catalog/mapped retain header readers, CRC-32C,
ancestry and directory inventory algorithms. Fault tests here assert named
errors and observable effects, not message wording or those consumers' formats.

## 13. Implementation sequence and completion gates

1. Implement the API.md contracts and compile consumer-facing fixtures for
   File/Folder/Lock/mapping/reservation, including FILES-17 bounded writes and
   named errors/lifetimes. Coordinate necessary amendments explicitly with
   journal/catalog/mapped rather than inventing parallel API spellings.
2. Implement pure types, the file-health state machine, memory world and
   contract tests. Demonstrate precise failed-sync and staged-create crash
   behavior without a filesystem.
3. Implement the smallest native feasibility fixtures on macOS, Linux and
   Windows: no-replace publication with FILES-27 cleanup/compound errors and FILES-28 sync,
   shared/exclusive lock identity and downgrade, fork cleanup where applicable,
   fixed aligned mapping and lazy writable reservation, and boot/process
   identities. Establish a supported Windows boot source and verify the
   existing allowed sync route before proposing any dependency change. Documentation inspection supports some
   primitives but does not prove the composed durability protocol. Do not
   replace failed chosen mechanisms with weaker user requirements.
4. Implement disk policies and reuse the same protocol tests. Complete RAII
   failure paths before connecting consumers. Validate positional-write and
   mapped-flush semantics with the journal/mapped owners.
   Add the same-open-file permission setter, its memory failure control and
   protected-file removal checks; mapped owns seal ordering and validation.
   Inject creation failure followed by remove/sync failure; verify compound
   diagnostics, fully prepared surviving entries and retry without overwrite.
   Keep generic file truncation and journal cutback tests in the first build.
5. Run real process/death tests, then consumer suites on the memory bindings
   and selected disk cases. Run source checks over all platform trees.

Completion means every coverage row passes, no descriptor/mapping survives an
exception unintentionally, and consumers can test their logic without disk.
The required macOS, Linux and Windows local-filesystem configurations must
each work, including the specified fallback routes of FILES-16, FILES-28 and
FILES-43. Network filesystems and unverified locking/mapping filesystems remain
outside the guarantee. No platform result
was claimed by the original design pass. The subsequent local NTFS directory
route is now separately qualified in [VALIDATION.md](VALIDATION.md); remaining
boot/hardware acceptance is not authorization to change infrastructure.

## 14. Coordination and scope findings

| Item | Evidence, impact and disposition |
| --- | --- |
| Bounded overwrite capability | FILES-17 requires bounded writes on File for the two journal end-record slots of JRN-54. The capability is settled; exact API spelling is proposed. JRN-31 and JRN-55 specify ordering and recovery protection. |
| Mapping and anonymous reservation | FILES-40–49 define fixed whole-file mappings and immediately usable lazy zero-filled reservations. MAP-19's registry consumes these primitives; it does not justify growable maps or a mandatory public page-commit API. |
| Windows boot/sync integration | This design does not establish native behavior. The first native milestone checks a supported boot source and FILES-28's post-name sync route. This verification gap does not demonstrate a blocked requirement or authorize broader changes. |
| OS boundary and test harness | FILES-1 explicitly permits TEST-41's test-only process/filesystem helpers. No dependency conflict or requirement change remains. |
| Same-boot volume loss | A stable boot identity cannot detect volume loss within that boot. Higher-level health handling may need separate review; this limitation does not block FILES-50/52 and authorizes no change here. |
| Creation and cleanup both fail | FILES-27 defines compound errors and evidence-based namespace reporting. The contract ambiguity is resolved: implement fault fixtures for original failure plus failed removal/sync, known versus unknown remaining entries, and safe retry. No requirement blocker remains; exact diagnostic accessors are an implementation handshake. |
| Filesystem/device matrix | Exact supported reference filesystems and minimum OS versions require implementation evidence. Recording that evidence is in scope for this component; dropping any of the three OS targets is not. |

Sealed-segment tail truncation is deferred in full, including for any future
automatically oversized segments; that allocation feature is also deferred
by the segment providers. No first-build permission adjustment,
quiescence mechanism, tail-trim tests or maintenance work is required for it.
The normal `File::truncate`/`sync` contract remains required for ordinary
unmapped files and journal recovery; fixed mapping lengths and the required
post-seal filesystem read-only guard are unchanged. Deferred storage policy
adds no current file API or reader-lock requirement.

No new reclamation policy, journal format, database lock ordering, persistent
file naming scheme or model API is introduced here. All listed file primitives,
platform feasibility and consumer handshakes above remain required before
this repository is declared implemented.

## 15. Selected implementation boundary and API

The owner requested an exact first-build interface after comparison with the
macOS scratch probes. [API.md](API.md) records it. Header-only generic
protocols depend on substitutable operations; the selected native implementation
is a compiled OS boundary. Memory-only consumers need no native object file.
Export `gyldan::files` for generic/memory code and `gyldan::files_native` for
the selected native binding, which links files and its system libraries.

Selected source layout:

```text
include/gyldan/files/
  types.h, names.h, faults.h
  basic_file.h, basic_folder.h, memory.h, files.h
  detail/native.h
platform/linux/native_operations.cpp
platform/macos/native_operations.cpp
platform/windows/native_operations.cpp
platform/posix/native.inc
cmake/gyldan-files-config.cmake.in
tests/
```

CMake selects exactly one native translation unit. The Linux and macOS files
share a private POSIX-only implementation fragment for descriptors, flock,
fork tracking and mmap; their sync, allocation, publication, boot and entropy
operations are separate. The fragment includes its own prerequisites and has no
OS branches. Win32 APIs exist only in the Windows source. The common native
header declares opaque RAII resource owners without OS headers or raw handles.
`BasicMapping<Operations>` shares validation, poison, sync serialization and
observer lifetime with fault-injecting native fixtures; `Mapping` aliases the
selected real operations policy.

There are **no authored C++ conditional-compilation directives**, including a
shared file with large platform branches. No include-selection shim is needed:
the build selects it. SDK macro settings such as NOMINMAX are private build
definitions. Native SDK/standard-library internals are not authored source.
Check every authored OS file, including inactive ones. Generic headers include
no OS headers and make no filesystem/system calls through std::filesystem;
portable path values do not authorize generic filesystem inspection.

Shared code owns checked ranges, short-I/O loops over policy operations, handle
health, staging/publication/cleanup protocol and memory fault schedules. Each
native operation captures its error code immediately, before cleanup can change
it. Adopt resources into nonthrowing RAII ownership before a later allocation,
callback or sync can fail. Destruction is cleanup, never implicit durability.

### Named OS differences

Do not expose an OS-name switch to consumers. Selected API results describe
the operation actually completed:

| Result | Meaning and protocol consequence |
| --- | --- |
| SyncReport | Device barrier, or ordinary sync only because the stronger route is genuinely unsupported on this filesystem. Real failure is an exception. |
| NamespaceSyncReport | Directory barrier completed, or creation must perform post-name file sync. The generic creator completes that route before returning success. |
| AllocationReport | Backing storage reserved, or unsupported-preallocation length-only fallback. Ordinary allocation failure never selects fallback. |
| DowngradeReport | Successful atomic or non-atomic conversion; failed conversion invalidates/releases the owner and throws. |

These routes can vary by filesystem, not just by compilation target. The memory
binding can exercise them explicitly. Native policies classify only documented,
validated unsupported responses; do not turn all EINVAL/EIO results into a
fallback. Retry interruptible calls as specified without losing the original
failure. A directory no-op is not by itself proof that recursive folder creation
or final-name durability has succeeded.

### Contracts made explicit

- File sync failure poisons that open handle; append/write_at/sync/allocate
  refuse without further native calls. Only successful strict shrinking cutback
  clears refusal. Equal/larger truncate and clearing an injected fault do not.
- write_at validates its entire range before effects, and truncate never
  grows. The disk/memory behavior is identical. File read-only guard operations
  are independent of mapping protection and byte-durability evidence.
- Folders expose create(name, void(file&)) with owned staging, no-replace
  publication and route-complete namespace durability. CreationFailed preserves
  the original exception, every cleanup error, and evidence-based observations.
  Cleanup never removes a known competing identity; caller namespace exclusion
  remains necessary against unrelated replacement races.
- Locks expose one named shared/exclusive primitive, never blocking acquisition,
  a byte-range query or an upgrade. POSIX uses handle-owned flock; Windows uses
  LockFileEx. Do not retain legacy fcntl compatibility locks or path-keyed
  ownership registries. Native fork hooks close child copies without unlocking
  the parent's description and without allocating/freeing C++ containers in
  the child callback.
- Mapping uses one complete preallocated file with fixed address/length. There
  is no extend/follow operation. Alignment envelope, upper-address limit,
  read-only creation/protection and exception cleanup are mandatory on all OSes.
  Applications never sweep/prefault the body merely to create the map.
- Observer registration is an explicit RAII token; exact requested ranges are
  notified after completed durability. Callbacks are serialized and nonthrowing.
  Detachment waits for in-flight calls; a failed flush emits no success event.
  Per-open sync health checks, barriers and notification are serialized so a
  queued flush cannot silently turn a previous failure into a claimed success.
- Process identity first-use setup may fail; SystemProcess::current is not
  falsely noexcept. Boot and entropy errors have their own operations/subjects.
  No boot-source uncertainty is hidden with a generated/time-based identity.
- Memory worlds model per-open poison separately from backing bytes, physical
  aliases, namespace durability, downgrade failure and old/new overwrite crash
  alternatives. A durable-prefix shortcut refuses inspection after overwrites;
  CrashState is the required route for those tests.

## 16. Probe reuse and identified divergences

Inspected read-only on macOS:
`gyldan-files/scratch/probe-src/`.
The inspected subset has fifteen C++ headers/sources with no conditional
directives. It is not a complete files implementation or acceptance suite.
The older Python region-lock notes report primitive checks on Windows NTFS,
WSL ext4 and native macOS APFS; that is historical primitive evidence, not a
fresh passing run of the selected API. No scratch directories were copied.

| Probe material | Reuse | Required changes / exclusions |
| --- | --- | --- |
| prop4/platform_windows.cpp | Native RAII outline, shared mapping primitives, mapped-page then file flush ordering, nonblocking LockFileEx calls | Fixed whole-file map only; remove growth/follow/multiple-growth-view protocol. Add shared/downgrade route, full backing allocation proof, read-only protection, address bounds and complete exception cleanup. |
| prop4/platform_posix.cpp | Aligned reservation/map outline, EINTR-aware positional reads, CLOEXEC and preallocation helpers | Split Linux/macOS native implementations; remove segment_header/slice/SegmentError imports, growing mappings, blocking/query byte-lock API and process-owned lock registry. |
| prop4/posix_macos/posix_backing.h | F_PREALLOCATE and mapped flush/full-sync mechanism | Stronger-sync fallback must distinguish unsupported operation from real errors; do not reuse its unconditional fallback. Preserve zero-readable storage without touching the whole mapping. |
| prop4/posix_linux/posix_backing.h | posix_fallocate retry/fallback mechanism | Retain only unsupported fallback; use the selected native file barrier and checked typed sizes. Verify all-zero unwritten bytes and physical exhaustion behavior. |
| journal/include/gyld_journal/file.h | Read/append loops, disk/memory behavioral pairing, partial-append fault scenario | Extract POSIX calls from generic/memory headers; add bounded writes, structured failures, health poison and shrinking-only truncate. Current PosixFile::truncate can grow while MemoryFile clamps. |
| journal/platform/{linux,macos} | Selected-include-directory precedent and native sync calls | Complete three-platform coverage; capture native errors, including directory sync, and fix macOS fallback. |
| journal/include/gyld_journal/lock.h | Historical ownership/alias counterexamples | Do not transplant process-owned locks or journal-specific publication offsets. |
| prop8/api/gyld8/file_lock.h and platform lock helpers | Later handle-owned/shared lock semantics, downgrade and fork-close reasoning | Move OS calls into native files; remove legacy journal interoperability and two-file JournalLock policy. Rework child-hook cleanup to avoid container freeing and verify fork races. Implement the Windows equivalent. |
| prop8/platform/{linux,macos}/gyld8_boot_platform.h | Kernel boot-ID sources | Wrap in typed BootIdentity/IoError, check failures and add a verified Windows source. These helpers alone do not implement entropy/process/test-source contracts. |
| prop8/tests/heap_lock.h | Simple contention scenario | Replace path-only exclusive set with backing-identity shared/exclusive state, downgrade and injected I/O failures. |
| region_lock_probe.py and locking notes | Primitive-behavior scenarios and historical evidence | Port relevant checks into native acceptance fixtures. Their mixed-OS exploratory Python is not the production C++ architecture or a composed-durability proof. |

Keep the actual useful native operations, not old namespaces and dependency
boundaries: files owns no segment header, journal role/format or database model.
Generic protocols and native adapters use base's semantic quantities and error
representation. Port behavioral tests rather than importing the old mini-test
framework. No claim is made that the old Windows mapping source supplies the
later file/lock/boot APIs.

## 17. Implementation gates for the selected API

1. Implement pure types, concepts and memory bindings against API.md. Exercise
   exact return types and misuse errors before consumers adopt the interface.
   Share file/folder/lock protocol suites across disk and memory worlds.
2. Build the selected native declarations and RAII resources on macOS, Linux
   and Windows. Keep all other OS sources in the source-rule audit. Native
   call shims preserve operation/code/subject and allow deterministic fault
   injection without message parsing.
3. Prove strongest-sync success, unsupported fallback and EIO failure separately.
   Fail file sync, heal the native fault, and verify poison still refuses calls;
   successful strict cutback then sync is a separate recovery test. Check
   equal/larger truncate, bounded writes and native-size overflow before I/O.
4. Prove no-replace publication under two spawned creators, winner preservation,
   every post-name failure and cleanup/removal/restoration/sync combination.
   Verify native Windows post-name file sync and recursive folder durability;
   do not declare FILES-25/27/28 met from a no-op Folder::sync alone.
5. Run same/cross-process shared/exclusive locks, unrelated-handle closes,
   aliases, downgrade success/failure, killed owners, spawn inheritance and
   POSIX child/grandchild cleanup under concurrent parent activity. Check
   failed owners never continue to report a live hold.
6. Test native fixed mappings: positive 64 KiB units, required alignments and
   reserved gaps, whole-extent address limits, independent-process coherence,
   read-only faults, protection-in-place, full/range flush and observer lifetime.
   Inject every reservation/map/section/tracking-allocation failure and verify
   complete cleanup. No full-body application touch/prefault is permitted.
7. Establish and record a stable Windows boot source and its restart/hibernate/
   Fast Startup behavior, plus Linux/macOS native sources and all entropy
   failure paths. An API choice is not evidence that a native route works.
8. Run consumer suites over memory worlds, then required native fixtures and
   the seven configured GCI environments in parallel, Debug and Release.
   Record exact OS/filesystem/toolchain versions. Native Linux/Pi supplements
   WSL; neither Windows nor POSIX-only results stand for another platform.

The preexisting requirement-coverage table remains the completion checklist.
This section remains the acceptance checklist. See VALIDATION.md for executed
checks and the remaining native feasibility/hardware validation gates.


## 18. Implemented native routes and remaining acceptance

Linux uses fsync, posix_fallocate, renameat2(RENAME_NOREPLACE), flock and mmap.
macOS uses F_FULLFSYNC with ordinary fsync fallback only for unsupported requests,
F_PREALLOCATE, renameatx_np(RENAME_EXCL), flock and mmap. POSIX fork hooks close
child lock descriptors without unlocking shared parent descriptions or freeing
containers; the native identity registry is quiesced across fork too.

Windows uses FlushFileBuffers, allocation/EOF information classes, MoveFileExW
without replacement and with WRITE_THROUGH, LockFileEx, VirtualAlloc2 placeholders
and MapViewOfFile3. Alignment gaps remain reserved until mapping destruction.
Protected-file removal uses a deletion handle and POSIX-semantics disposition so
existing open handles do not leave the name delete-pending. Guard restoration
failures are retained as compound diagnostics.

Windows Folder::sync retains the documented post-name-file route. Recursive
make instead calls the private strict directory operation: local NTFS is
qualified by handle-based filesystem/locality checks, identity-checked writable
directory acquisition and FlushFileBuffers. The common code flushes required
parents deepest first and preserves FILES-26's exact retry permission boundary.
ReFS and remote/unqualified routes refuse the strict barrier. Fresh native
Files, Shared and Python tests exercise absent ancestors; other fixtures still
prepare existing directories to test operations inside them. See
[the rationale and acceptance boundary](WINDOWS_DIRECTORY_DURABILITY.md).

Windows boot identity uses the boot-environment GUID returned by dynamically
resolved NtQuerySystemInformation. This native-system interface is not a stable
public SDK contract. Same-boot cross-process checks pass; restart, hibernate and
Fast Startup boundaries still require acceptance. Unsupported queries report
IoError(boot), with no generated replacement identity.

Native barrier calls plus functional GCI tests do not establish hardware
power-loss survival. Record these remaining gates rather than marking every
coverage-table row complete. Native sources adapt the useful mechanisms listed
in section 16; scratch trees were not copied into this project.


## Temporary-file inspection

Folder exposes physical(TemporaryName) for metadata-only alias checks and
open(TemporaryName) for explicit read-only inspection. The latter accepts no
access option; bounded reads, physical identity and name count use one retained
open object. The read-only File refuses all mutation, including filesystem
read-only metadata changes. Both operations follow ordinary filesystem naming
semantics and report a missing entry through NotFound.

Catalog inventory may query temporary identity to distinguish staging aliases;
it reads no temporary contents and never turns a temporary name into published
membership. Catalog's explicit leftover administration may read a bounded common
header under its existing writer-exclusion and creator-quiescence contract.
The memory test binding supports a temporary-to-published add_name control so
consumer fixtures can model a real staging alias without private provider APIs.
