# gyldan-files validation report

## Directory fix: complete GCI follow-up, 18 November 2026

The final independent audit accepts **15 configured aliases, 30 effective
Debug/Release XML reports: 2,646 registered checks, 2,598 passed, 48 expected
filesystem-profile skips, zero failures**. NTFS runs pass 90/91 with one
ReFS-only skip; ReFS runs pass 86/91 with five NTFS-only skips; every POSIX run
passes all 85 checks. The aliases cover 11 distinct compiler/target/filesystem
combinations, including WSL GCC/Clang on ext4, both Mac targets on APFS and Pi
GCC on actual ext4/XFS/Btrfs. Rosetta is not separate Intel hardware.

Windows runs use MSVC 19.44.35228.0 and 19.33.31630.0 on two hosts, each with
NTFS/ReFS profiles. Native OS probes identify **both as Windows 11 build
26200.9974, 25H2**. Legacy aliases named `win10` do not establish Windows 10
execution; an actual Windows 10 environment remains unverified.

Snapshot `675da1dcaae6489dc5f75aa3a33ea534d72e2d5889e744a29490b6ac62e78f4a`
contains 151 Files/Base/Log/Testing inputs. All 151 cached files match on all
15 effective targets. Current source/test/CMake inputs still match; later
documentation changes are separate. The
[final audit](../build/gci-windows-durable-evidence/final.json) records XML
paths/hashes, compilers, actual filesystems and source verification.

One initial Windows consumer compiler-detection attempt failed in MSBuild's
scratch-directory creation. The original controller's failure is retained.
An exact source/worker replay with only a shorter private NTFS cache path passed
the complete Debug and Release suite. The
[retry evidence](../build/gci-windows-durable-short-retry/summary.json) and
original log referenced by the audit remain distinct; no precise path-length
ceiling or production filesystem defect is inferred.

The related installed Python acceptance also passed **448/448 cases across
eight profiles and both configurations, with no skips**. See
[full fresh-creation validation](../../gyldan-shared-py/dev-docs/WINDOWS_CREATION_VALIDATION.md)
for public C++ Shared, typed Python objects, independent-process persisted data,
the books example, exact commands, source and environment boundaries.
ReFS/remote/unqualified routes remain unsupported for strict creation. These
functional results do not certify physical power-cut survival. No GitHub Actions
were run or checked.

## Local Windows directory-creation acceptance, 18 November 2026

The strict recursive-directory route has completed local acceptance on Windows
build 26200 with MSVC 19.44.35228.0 x64 Debug, using an ordinary non-administrator
account. This qualifies the tested local NTFS route and the observed ReFS
refusal. The expanded platform/configuration matrix is recorded above.
Requirements are unchanged. See
[the rationale, public references and explicit compositional inference](WINDOWS_DIRECTORY_DURABILITY.md).

| Local check | Result | Evidence |
| --- | --- | --- |
| Complete Files suite on C: NTFS | 90 passed, one ReFS-only profile skip; zero failures/errors, 91 registered checks | [NTFS XML](../build/windows-durable-regressions/files-suite-ntfs.xml) |
| Same complete Files suite on E: ReFS | 86 passed, five NTFS-only profile skips; zero failures/errors, 91 registered checks | [ReFS XML](../build/windows-durable-regressions/files-suite-refs.xml) |
| Public Shared fresh creation on NTFS | Fresh missing ancestors and `.gyldan`, writes, close/reopen and current/historical values passed; source rules passed | [Shared XML](../../gyldan-shared/build/debug-native/fresh-creation-ntfs.xml) |
| Public Shared ReFS refusal | Exact `sync_folder` / `operation_not_supported` and empty database inventory passed | [Shared refusal XML](../../gyldan-shared/build/debug-native/fresh-creation-refs.xml) |
| Fresh installed Python acceptance on NTFS | Two passed: production `Catalog.create`, generated typed objects/references/folders/queries/history with separate-process verification, and the fresh-path books example | [Python XML](../../gyldan-shared-py/build/windows-directory-native/python-checks/pytest.xml) |
| Same installed Python module on ReFS | Two exact unsupported-capability checks passed | [Python refusal XML](../../gyldan-shared-py/build/windows-directory-native/fresh-python-refs.xml) |

Native coverage includes fresh recursive make, existing-path repair, the
FILES-26 inaccessible-parent boundary, wrong-type rejection, changed/missing
pinned paths and identity validation before flushing. Common/memory coverage
checks deepest-first order, interrupted creation and barriers, retry, error
operation/path preservation, and strict acquisition versus actual flush
failure. The ordinary Windows file-publication route remains unchanged.
Source rules check inactive platform sources; clang-format 19.1.5 checks passed.

[Before-fix native tests](../build/windows-durable-probe/windows-directory-before-ntfs.xml)
and [their source boundary](../build/windows-durable-probe/windows-directory-before-boundary.json)
record the failing fresh/type/permission cases before the Windows implementation
changed. [API probe evidence](../build/windows-durable-probe/summary.json) records
the original Files and Catalog refusals, actual filesystems and enabled
privileges. [Shared source/environment evidence](../../gyldan-shared/build/debug-native/fresh-creation-boundary.json)
records the tested production source hashes. The newly added Shared regression
was first built after the fix; it is not represented as an observed pre-fix
failure.

ReFS and remote/unqualified volumes do not receive directory-barrier success.
Actual remote-volume execution is not qualified. Functional tests, controlled
faults and ordinary separate-process reopening do not certify hardware or
physical power-cut survival. No GitHub Actions were run or checked.

## Archived Shared-handoff provider evidence

Audit updated 18 November 2026. The archived standalone Files suite passed
**67 tests in Debug and 67 in Release on all eleven normal profiles**:
Windows 10 and 11 on NTFS/ReFS, WSL GCC 14.3.0 and Clang 18.1.8 on ext4,
native ARM64 macOS, x86-64 macOS through Rosetta, and native ARM64 Raspberry Pi
GCC 14.2.0 with ext4, XFS and Btrfs fixtures. The audit accepted **22 fresh
JUnit files and 1,474 tests**, with zero failures, errors or skips. Rosetta
executes on Apple Silicon, not separate native Intel hardware; the current Mac
profiles do not assert a filesystem type.

Pi primary builds ran once per configuration on XFS. The same verified primary
artifacts then executed the **complete unfiltered Debug and Release CTest suite
on actual ext4 and Btrfs fixtures**; these are runtime filesystem qualifications,
not separate primary compilations. Source rules and both consumer tests run in
every phase, including their normal nested configure/build/test checks. The
proofs bind source, compiler, flags, primary binaries, installed-file origins
and before/after hashes, with separate fresh XML for every execution.

Pi work ran serially with one compiler/test job, Debug `-g1` symbols and
assertions retained, no `-pipe`, and compiler intermediates/build caches on
XFS. Runtime `TMPDIR` and the expected-filesystem variable select the real
ext4/XFS/Btrfs mount; no other effective compiler/runtime environment changes
are admitted. Process-only descriptor limits are recorded (actual soft 4096,
hard 524288); no global limit was changed. The pinned private toolchain SHA is
`2cdcbd014362a63ddc4a1cf04d7d0a88f8c63e1cb69857cf2e52423bf7889958`.

These results qualify the immutable 18-repository, 697-file source capsule
`bfdf2b78bf05ebbffd1ba30e2c9b8b59fcc452be6136c0425558627db8f5366a`, capture
`20261117-192820-i3ens2ni`. Non-Pi evidence is under
`~/.gci/runs/providers-non-pi-akd661_k/gyldan-files/`; Pi evidence is under
`~/.gci/runs/providers-pi-reuse-20261117-233713-_m_b9jvb/gyldan-files/`.
The independent aggregate audit is
`gyldan-shared/build/private.gci/audits/providers-BFDF-final-01/qualification.json`:
**88 XML files, 5,918 tests, zero failures, errors or skips** across the four
providers. All 615 entries in the 17 non-Shared members are byte/mode-identical
to Shared D and the one-test-only derived Shared E capsule. The exact hashes,
projection and matrix are in
[Shared validation](../../gyldan-shared/dev-docs/Validation.md#standalone-provider-gci).

Later workspace logging/dependency edits are **not qualified by these archived
results**. Earlier Pi or sanitizer results below retain their checkpoint scope;
no current provider sanitizer result is claimed here. That captured source
retained the Windows durable recursive-directory limitation; its precreated
directory tests did not qualify production creation. The local follow-up above
is separate evidence for the later NTFS implementation. Controlled faults and
process exits do not establish device power-cut survival. No GitHub Actions
were run or checked.

## Earlier checkpoint evidence

17 November 2026.

### Result and scope

The functional validation matrix passes on eleven environments in Debug and
Release. Each build passes 47 CTest checks, including native file operations,
shared memory/disk protocols, source rules, and source and installed-package
consumers. Public headers compile independently and native code and tests build
with warnings treated as errors.

Clang AddressSanitizer and UndefinedBehaviorSanitizer also pass all 47 checks
on Linux ext4. These results establish the functional coverage below; they do
not constitute complete acceptance of every durability requirement.

### Environment matrix

| Operating system | Architecture | Compiler | Filesystem | Debug | Release |
| --- | --- | --- | --- | --- | --- |
| Windows 10 | x64 | MSVC 19.33.31630.0 | NTFS | Pass | Pass |
| Windows 10 | x64 | MSVC 19.33.31630.0 | ReFS | Pass | Pass |
| Windows 11 | x64 | MSVC 19.44.35228.0 | NTFS | Pass | Pass |
| Windows 11 | x64 | MSVC 19.44.35228.0 | ReFS | Pass | Pass |
| macOS, Darwin 25.6.0 | ARM64 | AppleClang 21.0.0.21000099 | APFS | Pass | Pass |
| macOS, Darwin 25.6.0 | x86-64 under Rosetta | AppleClang 21.0.0.21000099 | APFS | Pass | Pass |
| Raspberry Pi Linux 6.12.62 | ARM64 | GCC 14.2.0 | ext4 | Pass | Pass |
| Raspberry Pi Linux 6.12.62 | ARM64 | GCC 14.2.0 | XFS | Pass | Pass |
| Raspberry Pi Linux 6.12.62 | ARM64 | GCC 14.2.0 | Btrfs | Pass | Pass |
| WSL Linux 6.18.33.2 | x86-64 | GCC 14.3.0 | ext4 | Pass | Pass |
| WSL Linux 6.18.33.2 | x86-64 | Clang 18.1.8 | ext4 | Pass | Pass |

All 47 checks execute without skips in every listed build. The native link
fixture succeeds on both tested Windows versions as well as Linux and macOS.
Opens follow ordinary filesystem resolution; no link policy or containment
restriction is applied.

Filesystem coverage refers to the volume containing actual test files.
Filesystem-specific profiles select both build and test storage; the native
process suite independently verifies ReFS, ext4, XFS and Btrfs expectations.
The Rosetta result is execution on Apple Silicon, not separate Intel hardware.

### Validated behavior

| Area | Checks |
| --- | --- |
| File operations | Bounded reads and overwrites, append, strict shrinking, zero-readable allocation, physical identity, name counts and filesystem read-only guards. |
| Temporary inspection | Public read-only temporary opens, metadata identity queries, refusal of all mutation, disappearing entries, retained open identity, genuine temporary aliases and unrelated attempts sharing an intended name. |
| Filename resolution | Normal symbolic-link resolution for ordinary and temporary names, including targets outside the folder; removal deletes the named entry and leaves its target intact; dangling names report NotFound on open. |
| Sync health | Failed sync remains latched after fault controls are healed; equal/larger truncate does not clear poison; copies share open health and separate opens have independent health. |
| Creation and cleanup | Prepared publication without replacement, competing creators, winner preservation, preparation and post-publication failures, compound cleanup diagnostics and recognizable leftovers. |
| Memory bindings | Namespace and directory durability inspection, repair, aliases, operation-specific faults, partial writes, owned crash images and invalid crash-choice rejection. |
| Locks | Shared/exclusive contention within and across processes, racing threads, hard-link aliases, unrelated opens, moves, downgrade, failed conversion and killed holders. |
| POSIX process behavior | Child/grandchild identities and child cleanup that does not release the parent's lock. |
| Mappings and reservation | Fixed length, alignment, address limits, zero-readable lazy reservations, alias resize refusal, retained backing lifetime, coherent independent views, range/file barriers and observer lifetime. |
| Native fault protocol | Scripted page/file barrier failures latch refusal, suppress success notifications, prevent subsequent native I/O and preserve the operation, error and file subject. |
| Helper processes | Mapped writes are visible when the file is reopened; writes through read-only or protected mappings fault. |
| Identity and entropy | Same-boot identity agrees between processes; generated UUIDs have v4/variant bits and fresh values; scripted failure does not consume a value. |
| Packaging and source rules | Memory-only consumers link without native objects; native consumers link the selected adapter; multi-translation-unit consumers and isolated headers compile; inactive OS sources are audited for conditional compilation. |

Generic failure-injection tests establish protocol behavior. They do not
establish every kernel, driver or device failure path. Mapping tests cover
separate views and helper-process writes; broader concurrent multi-process
mapping stress remains acceptance work.

### Acceptance limitations

1. **At this earlier checkpoint, Windows durable recursive creation was unsupported.**
   FILES-25/26 require a durability guarantee that the selected post-name-file
   route does not establish for directory ancestors. `DiskFolders::make`
   reports `IoError(sync_folder, operation_not_supported)` rather than claim
   success; directories may have been created before the error. A fixture
   verifies this refusal. Windows file/lock/mapping tests use harness-prepared
   directories, so those passing results did not close this requirement. The
   later local-NTFS implementation and acceptance are recorded above; ReFS and
   remote/unqualified routes remain unsupported for a directory barrier.
2. The Windows boot source uses a dynamically resolved native boot-environment
   query. Same-boot agreement is established on Windows 10 and Windows 11;
   restart, hibernation, Fast Startup and future-version compatibility require
   acceptance. The interface is not a stable public SDK contract. Failures
   retain their native NTSTATUS domain and code.
3. Actual device power-loss survival, physical storage exhaustion,
   filesystem-specific unsupported allocation/full-sync routes, and exhaustive
   native syscall failure injection are not established by this matrix.
4. Expanded concurrent-fork/exec-inheritance stress, every native resource or
   tracking-allocation failure, and integration with catalog, journal, mapped
   and shared consumers remain on the design acceptance checklist.

Requirements are unchanged. Functional results do not weaken the outstanding
acceptance criteria or establish that a missing native route is impossible.

### Evidence and configuration

GCI records compiler identities and versions, build configurations, test
results, source snapshots and detailed logs. The validation captures have
matching C++, Python-test and CMake input hashes; documentation differences do
not change the code under test. Full evidence is retained in private GCI
reports. No GitHub Actions run was triggered or checked for this validation.

Platform-to-host mappings, login details, caches and temporary storage locations
are held in private GCI configuration on all four controllers. This report
identifies results by operating system, architecture, compiler and filesystem.

Primary platform references: [MoveFileEx](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexa),
[FlushFileBuffers](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-flushfilebuffers),
[MapViewOfFile3](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile3),
and [NtQuerySystemInformation compatibility notice](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntquerysysteminformation).

### Catalog integration follow-up

Catalog testing exposed a Files staging-name expansion bug. The fix is part
of the catalog work authorized on 17 November:

- New temporary names preserve the native final basename rather than
  hexadecimal-encoding every native code unit. The 48-character fixed
  version-two prefix/token overhead makes catalog's maximum 157-character
  basename a 205-character staging component. The older version-one form
  remains recognized for interrupted creations. Native component limits still
  apply to the combined staging name.
- Windows folder handles retain extended-length absolute API paths, including
  the UNC spelling, so a valid component does not fail merely because its full
  path exceeds the legacy Win32 limit. This is solely Windows backend code.
- Windows publication recognizes an already existing destination before
  MoveFileEx, including a hard link of the candidate. MoveFileEx still omits
  REPLACE_EXISTING, preserving the atomic no-replace guard if another distinct
  file wins after that observation.

New Files fixtures cover literal/native Unicode round trips, legacy decoding,
near-match rejection, native/memory long-name publication and leftover identity.
The shared source and platform checks still prohibit preprocessor conditionals.
Post-fix Debug and Release both pass all 47 checks in each of the eleven listed environments. WSL Clang ASan/UBSan passes all 47 checks too. No test is skipped. Private GCI evidence: `20261117-101508-ypox19k5` (matrix) and `20261117-101719-ci20j2ef` (sanitizers), both using source `fddf803ef574`.

### Shared sealed-repair extension, 17 November 2026

Atomic staged replacement passes the complete **56/56** checks locally on
Windows 11 x64 NTFS with MSVC 19.44 Debug (`build/replacement-agent`) and WSL
x86_64 with GCC 14.3 Debug (`build/replacement-agent-wsl`). Tests include live
read-only mapped old backing, exact expected-target revalidation, preparation
and candidate-sync refusal, post-name barrier failure without deleting the
installed name, owned cleanup facts and atomic old/new physical-name crash
choices. Source rules, isolated headers and source/install consumers pass too.

The new replacement route has not yet been revalidated on ReFS, Windows 10,
macOS or Raspberry Pi. These local results do not extend the earlier GCI
matrix above. See [the replacement contract](STAGED_REPLACEMENT_API.md).

### Private temporary-file extension, 17 November 2026

The complete **63/63** checks pass on Windows 11 x64 NTFS with MSVC 19.44
Debug (`build/replacement-agent`) and WSL x86_64 with GCC 14.3 Debug
(`build/replacement-agent-wsl`). New Memory/native fixtures return moved file
ownership after unlink, retain pins after callback failure, preserve original
callback and cleanup errors with exact leftover identity, and leave an existing
target untouched. Actual native writable mappings survive unlink, remain
readable/writable, and can become read-only afterward. A foreign physical file
substituted under the staging name is retained; Files holds an independent old
physical pin even when the callback moves and closes its own handle.

This operation adds no publication or namespace-durability promise. The runs
include isolated headers, source rules and source/install consumers. The new
temporary route still needs the remaining native GCI environments; these local
results do not extend the earlier matrix.

### Explicit file pins, 17 November 2026

The complete **67/67** checks pass on Windows 11 x64 NTFS with MSVC 19.44
Release, warnings treated as errors (`build/replacement-agent`), and WSL
x86_64 with GCC 14.3 Debug. Native and Memory fixtures prove that a pin
retains the same open state after the original is moved or closed, preserves
read-only access, and shares sync-failure poisoning while a fresh open remains
independent. The POSIX helper also checks inherited pin creation and access
refusal before native work. Source rules, isolated headers and source/install
consumers pass. These results cover the new pin, temporary and replacement
interfaces on those hosts; they do not qualify the later local-NTFS directory
route. Its local acceptance and remaining matrix boundaries are recorded above.
