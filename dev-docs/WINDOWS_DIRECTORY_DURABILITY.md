# Windows directory durability: rationale and acceptance

Status: 18 November 2026. Implemented and tested for **local NTFS only**.
Local production acceptance, exact ReFS refusal and the expanded GCI regressions
have passed. The [Files audit](VALIDATION.md) records 2,598 passed checks and
48 expected profile skips; [fresh Python acceptance](../../gyldan-shared-py/dev-docs/WINDOWS_CREATION_VALIDATION.md)
records 448 passed cases with no skips. This note
does not replace [VALIDATION.md](VALIDATION.md) or qualify physical power-cut
survival. ReFS is not qualified for a directory barrier.

## Contract and implementation boundary

[FILES-25, FILES-26 and FILES-27](REQUIREMENTS.md#folders-and-creating-files)
remain controlling: synchronize the containing directories deepest first;
repair the specified possibly unsynchronized chain on an existing-path retry;
preserve required failures and observed-state/cleanup diagnostics. FILES-67
requires the memory model to retain the same namespace guarantees and fault
behavior. Existence alone is not success.

The private `Ops::sync_directory(parent)` is a strict directory barrier
used by `BasicFolders::make`. Other operation sets can retain their existing
`sync_folder` behavior through a narrow optional-capability fallback. Keep the
general Windows `Folder::sync` / post-name-file publication protocol unchanged:
requiring write access to every parent during ordinary file publication would
introduce an unrelated ACL regression. OS details remain entirely in Files.

## Public documentation and the compositional inference

| Published fact | Consequence for this design |
| --- | --- |
| [CreateFileW](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew) opens directories with `FILE_FLAG_BACKUP_SEMANTICS` and accepts requested access rights subject to normal security/sharing checks. | Open the pinned directory's path with `GENERIC_WRITE`, compatible sharing and backup semantics; compare volume and file identity against the pinned original before any flush. Refuse replacement instead of flushing a different object. No privilege enablement is needed. |
| [FlushFileBuffers](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-flushfilebuffers) requires `GENERIC_WRITE`; [DispatchFlushBuffers](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/dispatchflushbuffers-routines) identifies that user-mode call as a source of `IRP_MJ_FLUSH_BUFFERS` for the filesystem. | Require the real flush to succeed on the writable directory handle. The volume-wide variant requires administrative privileges and is outside this design. |
| [MS-FSA per-file state](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fsa/20ff431e-7c4d-4098-a51c-e6d5614a1c93) defines a directory's list of child links as persistent metadata. [MS-FSA flushing](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fsa/0de7dc40-9627-437e-a4df-c4696cdc3d02) covers directory metadata, stable directory structure and the underlying physical storage. | Flush each parent holding a required child entry, rather than assuming a child's own flush covers its parent. |
| [MS-FSA higher-layer events](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fsa/ea676e28-afb1-4664-9ff7-00d187aa7cf7) assigns the operation to the object store for applications serving local or remote clients. [SMB2 FLUSH](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-smb2/026984f6-38af-4408-8200-50557eb0a286) delegates to that object store. | The documented persistence work belongs to the filesystem operation; no additional privileged server volume flush is specified. |
| [MS-FSA product note 80](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fsa/4e3695bd-7574-4f24-a223-b4679c065b63) attributes directory-structure persistence to NTFS and permits other filesystems to return success without that action. | A successful syscall on ReFS or another filesystem cannot select `directory_barrier`. |

**Inference:** the local NTFS directory flush reached through the documented
Win32 dispatch path performs the NTFS object-store operation described above.
This is a composition of public contracts, not a single Microsoft recipe for
recursive directory creation. MS-FSA's [introduction](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fsa/2a7a45f5-426a-4c93-a4a4-a2c91d6e4e91)
and [scope](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fsa/a1e69ebd-8b08-46c1-a10f-9d1a066e6147)
describe an abstract backing-store model with wire-visible behavior. The API to
filesystem identification is therefore stated explicitly rather than inferred
from a zero return code. The conditional approval applies only to that local
NTFS composition and compliant storage honoring flush requests.

The [NtCreateFile](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntcreatefile)
directory-access restrictions are not used as the opening contract: this route
uses the Win32 APIs above. [NtFlushBuffersFileEx](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntflushbuffersfileex)
normal-flush semantics corroborate the metadata/device distinction but are not
needed as a production dependency. Neither `FILE_FLAG_WRITE_THROUGH` nor
[MoveFileEx write-through](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw)
alone documents repair of an already-existing unsynchronized ancestor chain.

## Required native checks and error distinctions

The filesystem name must come from the actual directory handle. It is not an
independent locality check: a remote server can report NTFS. The selected local
guard is successful `NtQueryVolumeInformationFile(FileFsDeviceInformation)` on
the same object, with the complete eight-byte result, disk device type and
`FILE_REMOTE_DEVICE` absent, combined with NTFS identification. [The query reference](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntqueryvolumeinformationfile)
documents directory handles and this information class. [FileFsDeviceInformation](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fscc/616b66d5-b335-4e1c-8f87-b4a55e8d3e4a)
defines the remote characteristic, and [Windows redirector documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/ifs/mrxqueryvolumeinfo)
requires it in network volume results. The
[device-information probe](../build/windows-durable-probe/reopen-device-info.json)
returned eight bytes, disk device type 7 and no remote bit on C: NTFS and E:
ReFS. This verifies the local query route on those profiles; no actual
remote-volume qualification is claimed.
Query failure, incomplete output or unavailable capability must not be treated
as proof of locality. A failed `FileRemoteProtocolInfo` query is also not an
affirmative local-volume result.

Before reporting a directory barrier:

1. Validate that the pinned object is a directory and belongs to a qualified
   local NTFS volume. Preserve unsupported routes and genuine query failures.
2. Acquire a writable synchronization handle with `CreateFileW` on the directory
   path. Verify the opened object is a directory and its volume/file identity
   matches the pinned original **before** flushing; a replaced path is refused.
   Report acquisition failure as `open_folder`, retaining the native error and
   parent path. Only the applicable preexisting-parent permission failure may
   be skipped under FILES-26; a parent entry made by this call must synchronize.
3. Call `FlushFileBuffers`. Report failure as `sync_folder`; do not convert an
   actual flush failure into the existing-parent permission exception.
4. Report `directory_barrier` only after the required operation completed.
   Retain deepest-first synchronization and existing-path repair in common code.

## Recorded feasibility evidence

[Probe summary](../build/windows-durable-probe/summary.json) and
[environment/source manifest](../build/windows-durable-probe/environment.json)
record Windows build 26200, MSVC 19.44.35228.0 x64, CMake 4.4.5 and CPython 3.13.5,
with C: NTFS and E: ReFS. The process was not elevated; only
`SeChangeNotifyPrivilege` was enabled. No privileges were enabled by the probe.

- Production Files creation and retry failed with `sync_folder`, generic error
  130, while the directories could already be visible. Production Catalog
  creation failed before database files were created.
- Directory add-file/add-subdirectory access and `GENERIC_WRITE` permitted
  successful Win32 and native normal flush calls on both filesystems. Read,
  listing or write-attributes access alone did not: flush reported access denied.
- Handle-based filesystem/type/identity queries succeeded. Probe findings also
  exposed premature listing-access checks on existing ancestors and missing
  directory-type validation; both need narrow regressions before the fix.
- Although [ReOpenFile](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-reopenfile)
  documents directory reopening, the
  [follow-up matrix](../build/windows-durable-probe/reopen-matrix.json) rejected
  all 392 tested directory-reopen variants. It is not the production
  synchronization route. A path-based `CreateFileW` write handle followed by
  mandatory identity matching before `FlushFileBuffers`
  [succeeded](../build/windows-durable-probe/validated-path-open-flush.json).
  A controlled replacement had a different file ID and was refused before any
  replacement-object flush.
- These are access/operation observations. They prove neither ReFS directory
  durability nor hardware, crash or physical power-cut behavior.

## Acceptance coverage and limits

The following cases define the contract checks. Local and matrix results are
recorded in [VALIDATION.md](VALIDATION.md). Actual remote-volume execution and
injected native query/flush-system-call outcomes remain unqualified.

| Layer | Required evidence |
| --- | --- |
| Files on local Windows NTFS | Fresh several-ancestor creation; existing-path retry and interrupted-chain repair; exact FILES-26 inaccessible-parent boundary; wrong-type refusal; native synchronization failures; concurrent creators; same-object/locality checks. |
| Unsupported routes | ReFS refusal is tested. Remote/unknown/query-failure guards are reviewed and preserve refusal/errors; no actual remote-volume or injected native query/flush-system-call qualification is claimed. Common-operation tests inject required acquisition/synchronization failures. |
| Memory and POSIX | FILES-67 durability images and injected create/sync failures, deepest-first ordering and retries; Linux/macOS regressions for common changes. |
| Shared | A fresh production-path database is created, written, closed and reopened, without harness-precreated directory roots. |
| Shared Python | Fresh `Catalog.create` and `docs/examples/books.py`; typed generated objects, bigint/reference distinctions, folders, queries and historical values; verify persisted schema/data from a separate process after creator exit. |

The new `shared.fresh_creation` regression passed on local C: NTFS with MSVC
19.44.35228.0 x64 Debug. It starts with an absent owned root and several absent
ancestors, calls public `shared::create`, writes two versions, closes the creating
scope, reopens read-only and verifies current/history, then commits through a
writable reopen and verifies another read-only reopen. No directory-root fixture
is prepared and unsupported errors cannot pass the positive case. The same
binary's explicit ReFS harness profile passed the exact `sync_folder` /
`operation_not_supported` negative assertion with an empty database inventory;
this is an unsupported-profile result, not a successful ReFS creation.
Evidence: [NTFS and source-rule report](../../gyldan-shared/build/debug-native/fresh-creation-ntfs.xml),
[ReFS refusal report](../../gyldan-shared/build/debug-native/fresh-creation-refs.xml)
and [source/environment boundary](../../gyldan-shared/build/debug-native/fresh-creation-boundary.json).
This new Shared test was first built after the Files production fix landed;
the original production failure is recorded in the earlier probe evidence.

Record source hashes/revisions, filesystem, token, compiler/interpreter, commands
and results for each accepted build. Update existing creation refusal/skip
expectations only after the corresponding production path passes. Functional
tests, fault injection and ordinary reopening are not physical power-cut tests.
