# Atomic staged replacement

Status: implemented; local validation below, 17 November 2026. This is the Files
seam needed by Mapped/Shared's single sealed-segment repair. It does not define
any journal, Catalog header, segment certificate or model format.

## Public API

```cpp
enum class Replacement { replaced, missing, changed };
struct ReplacementReport {
    Replacement outcome;
    std::optional<PhysicalFile> installed;
};

template<class Prepare>
ReplacementReport Folder::replace(const FileName& target,
                                  PhysicalFile expected,
                                  Prepare&& prepare);
// prepare(File&) -> void, exactly as create's preparation callback.

struct ReplacementObservation {
    IoSubject attempted;
    PhysicalFile expected;
    std::optional<PhysicalFile> attempted_identity;
    EntryObservation temporary;
    EntryObservation final_name;
};
class ReplacementFailed : public std::runtime_error {
public:
    std::exception_ptr primary() const noexcept;
    std::span<const IoFailure> cleanup_failures() const noexcept;
    const ReplacementObservation& observation() const noexcept;
};
```

`replaced` means the complete candidate and the replacement namespace effect
have passed this binding's durability protocol. `installed` is its already-known
physical identity; there is no fallible identity query after success. `missing`
and `changed` mean this operation installed nothing. An initial mismatch invokes
no callback and creates no temporary file. A mismatch found after preparation
removes only the owned temporary file and completes cleanup before returning.
Cleanup failure throws rather than returning a misleading clean refusal.

The caller holds unit/maintenance exclusion covering the target namespace and
all participating protocol writers. Files acquires no hidden application lock.
The expected physical identity is checked again immediately before native
replacement. This is **not** a portable kernel compare-and-swap against arbitrary
noncooperating renames between that check and the native call. A stronger hostile
namespace CAS is not available from the common platform interface.

## Ordering and failure rules

1. Open the target read-only and compare its physical identity with `expected`.
2. Create a fresh, owned same-directory staging file through the existing
   staging-name grammar. Capture its identity before the callback.
3. Invoke the callback, then sync the complete candidate. Preparation owns every
   header/body/checksum check; Files knows no private file format.
4. Revalidate the target and the owned source, then replace the target in one
   native namespace operation. Never remove the target first.
5. Complete the binding's namespace protocol: directory barrier on POSIX;
   post-name sync of the retained candidate handle on the Windows route.
6. Return the captured identity and confirmed result.

After any exception, retain the exact primary exception and cleanup failures.
Inspect the temporary and final names read-only and report their current physical
identities with confirmed/unknown durability. A visible replacement followed by
a failed barrier is an installed but **durability-unknown** result, represented
by `ReplacementFailed`; it is never called a clean nonreplacement.

Cleanup removes only the owned staging name if it still denotes the captured
candidate. It never deletes the final name, reinstalls the old target, or erases
an installed replacement after an ambiguous native result. Existing handles and
mappings retain their old physical backing. The old file's read-only guard stays
intact; a platform fallback that temporarily changes it must restore it on both
success and failure, preserving restoration errors as additional evidence.

Add the named fault `IoFault::replace_name`; retain `create_temporary`, `sync_file`,
`sync_folder`, `remove`, and `restore_file_guard` for their existing operations.
The post-failure observations are facts, not a claim that the old bytes or name
were made durable by this attempt.

## Native binding assessment

Linux and macOS can use same-directory `renameat` replacement while retaining
directory descriptors. It preserves open old backing and introduces no missing
target interval. The old inode's write permissions need not be changed. Reuse
the existing Linux fsync and macOS full-sync/fallback namespace routes.

Windows needs the handle-based extended rename with replacement and POSIX
semantics so existing old mappings can remain pinned. The ignore-read-only flag
can preserve the old guard without clearing it. Unsupported capability must
refuse safely; never fall back to remove/create. If a supported filesystem needs
the existing guarded attribute-clear route, restore through the pinned old handle
and preserve compound failures. All path/native machinery stays in Files.

The current Windows binding already uses delete-sharing handles, extended paths,
handle-based POSIX disposition and a post-name file-sync route. The implementation
must prove replacement with a live read-only mapping on both NTFS and ReFS;
ordinary unpinned rename tests are insufficient. Microsoft's APIs document
[extended rename flags](https://learn.microsoft.com/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information)
and [file metadata flushing](https://learn.microsoft.com/en-us/windows/win32/fileio/file-caching).
The POSIX interface's atomic target replacement is specified by
[rename/renameat](https://pubs.opengroup.org/onlinepubs/9799919799/functions/rename.html).

## Memory binding and crash oracle

The oracle records physical bindings as well as namespace presence and file
contents. An atomic replacement event contains old identity, candidate identity,
target and owned source name. A crash chooses the target's old or new binding as
one effect, never an absent target or a mixed replacement. A durable replacement
cannot be selected as old. Candidate bytes are already durable before this event.

Normal memory namespace state changes under one domain mutex. Existing old
handles remain attached to their original node and guard. Folder sync commits
the new physical binding as well as its name. Failure tests cover preparation,
candidate sync, expected-target change, native rename, post-name barrier, owned
staging cleanup and compound failures, plus every oracle cut around replacement.

## Catalog boundary

The implemented wrapper is:

```cpp
template<class WriteBody>
files::ReplacementReport Catalog::replace_file(const Inventory&, DatabaseId,
                                               FileId, WriteBody&&);
// write_body(File&, const KnownFile& original) -> void; writes COMPLETE image.
```

It uses its own scoped observation and strict lookup, preserving physical/common
identity and kind validation. The callback writes a complete candidate, and
Catalog revalidates its bounded header, exact original common bytes, header/layout
and good owner kind metadata before installation. The logical FileId and
coordinates remain unchanged. The owning Mapped callback supplies its public
private-header/repair image codec and validates the complete sealed image.
Neither Shared nor Catalog copies private Mapped parsing. Distinct-physical
duplicates and changed observations refuse. Only explicitly authorized repair
calls this operation; ordinary creation retains absent-name semantics.

`catalog::ReplacementRefused::reason()` retains the named LookupState for a
preparation refusal. A refused candidate appears as the exact primary exception
inside Files' ReplacementFailed. Strict lookup plus actual name-count validation
prevents selecting an alias as a write winner, even when that alias was added
after the observation. Missing targets are never silently created.

## Local validation

The complete Files suite passes **56/56** checks on Windows 11 x64 NTFS with
MSVC 19.44 Debug and on WSL x86_64 with GCC 14.3 Debug. The Catalog suite passes
**51/51** checks on MSVC 19.44 Debug. These runs include source rules, isolated
headers and source/install consumers, in addition to replacement behavior.

The native tests retain a live read-only mapping of the old physical file while
installing and reading the new physical file. Fault tests prove that a failed
post-name barrier leaves the installed name intact with unknown durability.
Memory crash choices retain either the old or new physical binding atomically;
candidate preparation, sync, target-identity changes and invalid Catalog images
leave the original target untouched. Catalog tests also refuse alias winners.

These are local extension results, not a new cross-platform matrix. ReFS,
Windows 10, macOS and Raspberry Pi evidence for this replacement route remains
to be collected through GCI. No GitHub Actions run was started or checked.
