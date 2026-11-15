# gyldan-files design

Status: 16 November 2026. Design for implementation, not a claim that platform
code or tests already exist. [REQUIREMENTS.md](REQUIREMENTS.md) is authoritative.
The shared [design brief](../../dev-docs/DESIGN_BRIEF.md) and
[contract record](../../dev-docs/DEPENDENCY_CONTRACTS.md) govern coordination.
Names added below are proposed API spelling; their required behavior is stated
separately from the platform mechanisms chosen to provide it.

## 1. Responsibility and scope

This repository owns the operating-system boundary: file I/O, physical file
identity, folders, staged publication of names, exclusive nonblocking locks,
address reservation and mapping, durable flush, boot identity and OS-backed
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

FILES-1 and TEST-20 through TEST-40 need one explicit interpretation: the
exclusive OS boundary applies to production database code. The test-only
gyldan-testing harness must also create temporary files and spawn/kill helper
processes under its own requirements and base-only dependency. It does not
provide a second production file/lock implementation.

## 2. Module structure

The proposed modules separate protocol from system calls:

| Module | Responsibility |
| --- | --- |
| `types.h`, `errors.h` | Opaque names and identities, typed counts, access modes and named failures. |
| `file.h`, `folder.h`, `lock.h` | Concepts, capability checks and ownership contracts. |
| `basic_file.h` | Header-only I/O loops, range checks and file-health state machine over a platform policy. |
| `basic_folder.h` | Header-only staged-create protocol and its cleanup ownership. |
| `memory_file.h`, `memory_folder.h`, `memory_lock.h` | Deterministic in-memory bindings and fault/crash controls. |
| `mapping.h`, `address_reservation.h` | Mapping and anonymous reservation ownership, growth, protection and flush contracts. |
| `system_sources.h` | Boot source and v4 UUID source over selected platform operations. |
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

All public sizes and positions use semantic types. Raw descriptors, handles,
offsets and integer error codes stay in platform adapters. `IoError` reports
both a named operation and a named reason, with optional native diagnostics;
suggested reasons include permission, absent, exhausted, unsupported,
interrupted, failed, invalid_range and poisoned. `LockBusy` has a named busy
reason. Distinguish refusal from I/O failure. Add operation names for folder
sync, positional write, protection, boot identity and entropy rather than
mislabeling them as append or lock errors. Error text is built only on a
failure, following BASE-60 through BASE-62.

## 4. File contract and health state machine

The basic `File` contract remains `length`, positional `read`, `append`,
`sync` and shrinking `truncate`. `read(at, count)` returns fewer bytes only
at EOF. Its arithmetic is checked before entering the OS; a huge requested
length is never narrowed silently. Short successful reads/writes and safe
interrupted calls are completed in the platform loop. An unrecoverable append
failure reports no completed-byte count: some bytes may have reached the file.
Append ordering assumes the caller owns the writer lock; this layer does not
make a multi-call transaction atomic.

The handle has named states:

| State | Allowed operations and transition |
| --- | --- |
| healthy | Reads, appends, sync and truncation. A successful sync records the flushed extent. |
| sync_failed | Reads and recovery truncation only. Appends, positional writes and sync refuse before making an OS call. |
| recovery_truncated | A successful shrink supplied by the owner has removed the failed append region. Only the recovery sync may make the retained state durable. |
| closed | No operation except destruction or move replacement. |

A failed sync enters `sync_failed` even if some or all bytes actually reached
storage. A successful truncation never proves the retained bytes durable;
its following sync is necessary. A failed recovery sync re-enters
`sync_failed`. A failed truncation leaves the poison intact. The owner supplies
the rollback boundary because only it knows the commit boundaries. No
`heal()` operation can clear this health state; that name controls injected
faults only. A recovered handle can become healthy after the recovery sync,
but a stopped journal writer remains stopped under JRN-34 and JRN-35.

Ordinary reads and physical-identity queries remain available after poison so
that the journal can diagnose its end. A new open has a new file object, but
that is not a declaration that the old writes succeeded: journal recovery
must still determine the state from bytes. Separate handles do not share a
process-global poison cache.

### Required additional capability: bounded writes

The proposed requirements interface omits an operation needed by JRN-51's
end record and MAP-21's seal header. A separate proposed `MutableFile`
capability adds `write_at(ByteOffset, ByteView)` for a range already within
the file. `File` remains sufficient for sequential framing and read-only
consumers. Both disk and memory bindings implement the extension. It cannot
grow the file, promises no atomicity and reports no partial byte count on
failure. It shares the sync-poison state.

Truncation after failed append can remove newly appended bytes; it cannot
undo earlier positional overwrites. The journal must validate redundant end
slots rather than assume its older slot was restored. A mapped-file owner
whose durable header write failed abandons trust and rebuilds/reopens through
its own protocol. Files does not claim truncation repairs arbitrary formats.

## 5. Durability and the boundary of a guarantee

`File::sync()` reaches the strongest required device-flush operation and
propagates failure. It is not implemented as a stream flush or close. Proposed
bindings are Linux `fsync`, macOS `F_FULLFSYNC`, and Windows `FlushFileBuffers`.
For mapped modifications, `Mapping::sync(range)` first completes the mapping
flush and then the file's device flush; the operation includes file metadata.
The Windows sequence is `FlushViewOfFile` followed by `FlushFileBuffers` as
documented by [Microsoft](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-flushviewoffile).
Apple documents that [F_FULLFSYNC](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/fcntl.2.html)
requests flushing of the drive cache in addition to the work of `fsync`.

These guarantees assume a filesystem/device honoring successful flushes.
Unsupported operations are reported as such, never replaced silently by a
weaker success. Loss or corruption of a volume during the same boot is not
detected by a boot identifier. Nothing here makes raw mapped loads immune to
OS page-in faults; tests isolate such faults in helper processes. Recovery
after a mapped access failure belongs to shared/mapped, not a signal handler
that pretends an arbitrary C++ dereference succeeded.

Folder-entry durability is separate from file-byte durability. On POSIX,
sync the containing directory after publishing/removing a name; on macOS the
selected policy must also complete the required device barrier. On Windows,
the proposed policy uses no-replace publication with write-through semantics
and flushes the affected file/namespace metadata as required by the selected
filesystem. Do not claim that `FlushFileBuffers` on an arbitrary directory
handle is a portable equivalent of POSIX directory sync: Microsoft's
[directory-handle documentation](https://learn.microsoft.com/en-us/windows/win32/fileio/obtaining-a-handle-to-a-directory)
does not establish that contract. The Windows namespace durability path is a
first implementation feasibility gate in section 13, not a silently weakened
FILES-20 guarantee.

## 6. Folder and staged-creation protocol

`Folder` supplies exact-name lookup, enumerated entries, open, staged create,
remove and namespace sync. Catalog's opens use a no-follow policy for symbolic
links/reparse points and resolve one component against the already opened
folder, so a name cannot escape the folder through a link. Ordinary physical
aliases are detected by identity/link count. Sorting is a caller decision; enumeration never
defines database replay order. Catalog controls database naming and file
headers. Files owns a reserved temporary-name namespace disjoint from names
accepted for final publication. It exposes `is_staging_name` and `leftovers`
so catalog can ignore staging entries without understanding their contents.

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
5. Make the namespace update durable, then return `Creation::created`.

Linux no-replace rename, macOS exclusive rename and Windows same-volume
no-replace move are platform bindings to the same operation; do not emulate
no-replace as “check then ordinary rename.” A supported equivalent may use
link/unlink only if its transient extra name is accounted for and final
success establishes the expected link count. The preferred rename route
avoids exposing an extra hard link to catalog's written-file checks.

Once step 4 succeeds the complete file is visible even if step 5 fails.
Report a named `namespace_outcome_unknown` I/O result; do not remove a file
that another process may already use, or report `name_taken` as if this
attempt had never published. Catalog/shared then rescan identity under their
own coordination. Cleanup errors preserve the original error, retain
recognizable leftovers, and close all handles.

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

## 7. One lock primitive, with explicit fork handling

`DiskLock` exclusively owns a separately opened lock-file handle. Taking it
is always nonblocking and returns a live owner or raises `LockBusy`. Every
attempt uses an independent open, so taking the same physical lock file a
second time in the process is refused. Moves transfer ownership; copying,
descriptor exposure and implicit duplication are prohibited. Closing another
file handle cannot release the lock. Catalog chooses the lock filename; files
never derives it from a journal or database path.

The proposed POSIX binding uses `flock` with exclusive/nonblocking flags.
The Windows binding uses `LockFileEx` with exclusive/fail-immediately flags
on a fixed nonempty byte range of a dedicated file. There is one Gyldan
primitive despite the different OS implementations. Do not introduce POSIX
process-owned record locks or an auxiliary compatibility lock.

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
operations; they do not allocate or log. Set close-on-exec on descriptors.

Windows handles are noninheritable; [LockFileEx](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-lockfileex)
also documents that inherited handles do not give a child ownership of the
locked range. Abrupt termination releases the owner's lock. Fork is exercised
inside a separately spawned POSIX helper: this tests FILES-32 without having
the main GoogleTest process fork while it owns unrelated fixtures.

Multiple-lock ordering is a consumer's policy. Shared orders unit locks by
stable identity for merge and releases any partial acquisition on refusal.
Files provides neither waiting, retry policy nor database-wide exclusion.

## 8. Address reservation and mappings

`AddressReservation` owns an aligned address range with no file backing and
initially no committed storage. It offers typed range commit/decommit for
anonymous metadata pages and releases the entire reservation at destruction.
The page-commit operation is necessary for MAP-19's sparse process address
registry; a bare reserve function would not be a sufficient interface.
It has no database or segment lookup logic.

`Mapping` owns a reservation, mapped extents and a backing file resource.
`reserved()` is immutable; `committed()` is the usable mapped prefix. Offsets,
lengths and alignment are validated against platform granularity and the
reservation. Existing mapped addresses never change. `grow(new_length)`
extends backing storage and maps only the new suffix; `follow(new_length)`
validates that another process has already extended the file and maps that
suffix without modifying it. Advance `committed()` only after the new mapping
is installed. Failure leaves the previously usable prefix and all its
addresses intact; file length may have grown and is re-read on retry.

`grow_ahead` does allocation outside a consumer's commit. Distinguish reserved
address length from actual file length; reserving addresses is not
preallocating backing storage. On Windows, retain every existing view and its
section lifetime reference. For growth, create a **new unnamed**
`CreateFileMapping` section with `PAGE_READWRITE` and the larger requested
maximum size; a larger writable section extends the backing file. Do not
reuse a named section, which can return an existing object at its original
size. Explicitly initialize new bytes before exposing the suffix: extension
does not guarantee zeros. Map only that suffix from the new section into a
split placeholder; leave all existing views untouched. The platform binding
retains the new section alongside the old extent owners. Separate sections
backed by the same local file have coherent mapped views under
[CreateFileMapping's contract](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-createfilemappinga).

A read-only follower first verifies the file is large enough, creates its own
unnamed `PAGE_READONLY` section over the current file length, and maps the
requested suffix without extending or initializing anything. The caller's
publication protocol establishes when those bytes are ready to read. Neither
path uses `SetEndOfFile` while views remain mapped; its
[contract requires unmapping and closing the sections first](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-setendoffile),
which would violate stable-prefix addresses.

Microsoft documents the exact-placeholder requirement for
[MapViewOfFile3](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile3)
and anonymous reservation/commit in
[VirtualAlloc2](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc2).
The proposed Windows baseline must provide these APIs; establish the supported
OS baseline during implementation rather than add a racy reserve/unmap/remap
fallback. POSIX reserves inaccessible anonymous pages and replaces only owned
subranges with shared file mappings.

`protect_read_only(range)` changes access in place after sealing and keeps
addresses stable. Read-only mappings expose const byte views; runtime OS
protection catches an illicit write even after a cast. Mapping flush and
protection errors carry distinct names. A file-level poison applies to a
failed mapping sync too. Do not truncate a file that still backs a usable
mapping as an improvised repair.

The mapping layer supports FILES-40 through FILES-43 even though the first
Gyldan mapped-segment design makes each segment whole at a fixed size under
MAP-12. Segment allocation therefore uses fixed-size creation and a new file
on rollover; files does not force segment growth into that design.

There is no fake memory-mapping implementation. Heap segments belong to
generations; protocol tests substitute storage above the mapping boundary.
Native mapping semantics are checked on real files and real processes.

## 9. Boot and entropy sources

`BootIdentity` is an opaque value, distinct from `Uuid`; consumers only store
and compare it. `SystemBoot::current()` must agree across processes and remain
stable for one boot. Failure is named `boot_unavailable`, never a fresh random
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
and refuses another owner. The model can expose aliases for FILES-14 and
FILES-24 tests without adding catalog policy.

For append-only use, `MemoryFile` tracks current bytes, successfully durable
bytes/length, pending writes and fault settings. `bytes()` shows the current
image that may have reached storage; `durable_bytes()` gives the immutable
durable prefix in this append-only case. A failed append writes exactly the
bytes allowed by `fail_appends_beyond`, then raises without a reported count.
A failed sync does not advance the durable guarantee and poisons the handle.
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
publication, remove, lock, boot and entropy. An event log records attempts and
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
| FILES-1, FILES-2 | Sections 1–3 | Dependency/source audit: production OS calls stay here; no model or format imports. Test-harness interpretation is recorded. |
| FILES-3, FILES-4 | Sections 2, 5, 7–9 | Build/run native suite on all three targets; parse every platform source for brace and conditional rules. |
| FILES-5 | Sections 4, 6–7, 9–10 | Every non-mapping contract runs with memory binding and injectable refusal/failure. |
| FILES-10 | Section 4 | Empty/end reads, offsets, short I/O, append ordering, successful sync and shrinking truncation. |
| FILES-11 | Sections 4, 10 | Fail after each byte of a short append; caller sees only named failure and exact modeled effects. |
| FILES-12 | Sections 5, 13 | Inspect selected syscall sequence and run supported filesystem crash/restart acceptance; no weaker fallback. |
| FILES-13 | Sections 4, 10 | Failed sync, healed fault, refused append/sync, failed/successful cutback, failed/successful recovery sync. |
| FILES-14 | Sections 3, 10 | Two names/open handles compare equal; an actual copy compares different. |
| FILES-20 | Sections 6, 10 | Same folder suite over disk/memory; namespace crash cases distinguish visible and durable entries. |
| FILES-21 | Section 6 | Interrupt after every creation step; no final name ever exposes an incomplete file. |
| FILES-22 | Section 6 | Two spawned creators race; exactly one wins and the winner's bytes remain intact. |
| FILES-23 | Section 6 | Interrupted creates are recognized; cleanup requires creator quiescence; names cannot collide with final namespace. |
| FILES-24 | Sections 3, 6 | Aliases increment link count; staging success leaves one final name; removal updates it. |
| FILES-30, FILES-31 | Section 7 | Same-process and cross-process refusal; open/close unrelated handles and aliases while held. |
| FILES-32 | Section 7 | Spawn a helper that acquires then forks: child cannot use inherited owner; parent stays locked; child exit does not unlock parent. |
| FILES-33, FILES-34, FILES-35 | Section 7 | Immediate busy result, kill owner and reacquire, source audit for alternate lock APIs outside selected adapter. |
| FILES-40, FILES-41 | Section 8 | Reserve beyond current length, grow across several extents, compare old addresses/data before and after; on Windows retain old sections while creating larger unnamed sections, and fail section/view creation independently. |
| FILES-42 | Section 8 | Native Windows writer/follower fixture: keep old views live in both processes, grow through multiple section sizes, then attach read-only suffixes and check their initialized contents, same-file coherency and unchanged prefix addresses. Repeat the generic fixture on POSIX. |
| FILES-43 | Section 8 | Pre-grow outside commit fixture; growth failure keeps old usable range and is named. |
| FILES-44 | Section 8 | Read-only initial mapping and in-place protection both cause illicit-write death in isolated helper. |
| FILES-45 | Section 8 | Reserve anonymous range, commit disjoint pages, verify only committed pages usable and release cleanly. |
| FILES-50 | Sections 9, 13 | Concurrent processes agree; injected reboot differs; native restart/hibernate behavior documented per platform. |
| FILES-51 | Section 9 | v4/variant bits, injected entropy failure, no retained PRNG state; parent/child independently request entropy. |
| FILES-60, FILES-61 | Section 10 | Exhaust short append/sync/truncate schedules; compare guaranteed and permitted crash images. |
| FILES-62, FILES-63 | Section 10 | Names, identities, create races and locks match disk conformance outcomes. |
| FILES-64 | Section 9 | Fixed boot/UUID sequences, controlled boot changes and injected source failure. |

Also test every proposed capability used by consumers: partial positional
writes and poisoned handles, mapping device flush order, sparse reservation
commit, namespace-publication outcome unknown, descriptor cleanup after every
failed create step, and registry reset across fork. Fault tests assert named
reasons and observable state, not wording or a copy of the implementation.

## 13. Implementation sequence and completion gates

1. Agree the semantic `File`, `MutableFile`, `Folder`, `DiskLock`, mapping and
   reservation capabilities with journal/catalog/mapped. Keep ordinary file
   readers independent of mutation extensions. Finalize named errors and
   lifetime contracts before consumers bake in signatures.
2. Implement pure types, the file-health state machine, memory world and
   contract tests. Demonstrate precise failed-sync and staged-create crash
   behavior without a filesystem.
3. Implement the smallest native feasibility fixtures on macOS, Linux and
   Windows: no-replace publication plus namespace durability, exclusive lock
   identity and fork cleanup where applicable, stable reserved mapping growth,
   and boot identity. In particular, establish a supported Windows boot source
   and namespace flush mechanism. Documentation inspection supports some
   primitives but does not prove the composed durability protocol. Do not
   replace failed chosen mechanisms with weaker user requirements.
4. Implement disk policies and reuse the same protocol tests. Complete RAII
   failure paths before connecting consumers. Validate positional-write and
   mapped-flush semantics with the journal/mapped owners.
5. Run real process/death tests, then consumer suites on the memory bindings
   and selected disk cases. Run source checks over all platform trees.

Completion means every coverage row passes, no descriptor/mapping survives an
exception unintentionally, and consumers can test their logic without disk.
A known unsupported filesystem/device fails explicitly; the required macOS,
Linux and Windows reference configurations must each work. No platform result
is claimed by this design pass. Windows boot and namespace durability remain
implementation verification gates, not demonstrated project impossibilities
or authorization to change infrastructure.

## 14. Coordination and scope findings

| Item | Evidence, impact and disposition |
| --- | --- |
| Bounded overwrite capability | JRN-51 and MAP-21 need updates inside existing files; the proposed append-only File interface cannot express them. MutableFile is a necessary provider contract proposal, to be validated with those consumers. |
| Mapped flush/protection and anonymous commit | MAP-19, MAP-21 and MAP-25 require these operations beyond the short requirements example. They stay OS mechanisms here; formats and registry policy remain in mapped. |
| Windows boot/namespace protocol | Primary documentation checked here does not establish the entire required combination; no native Windows test was run. First native milestone must resolve it. This is a verification gap, not a confirmed inability to meet FILES-4. |
| OS-exclusive wording and test harness | FILES-1 conflicts literally with TEST-20–40 and testing's base-only dependency. Section 1 records the production/test distinction; requirements remain unchanged. |
| Same-boot volume loss | Boot identity cannot detect it. Device/volume health policy above the files layer may need future work; it is not silently folded into the boot contract. |
| Filesystem/device matrix | Exact supported reference filesystems and minimum OS versions require implementation evidence. Recording that evidence is in scope for this component; dropping any of the three OS targets is not. |

No new reclamation policy, journal format, database lock ordering, persistent
file naming scheme or model API is introduced here. Existing requirements
defer no files capability; platform feasibility and consumer handshakes above
must be closed before declaring this repository implemented.
