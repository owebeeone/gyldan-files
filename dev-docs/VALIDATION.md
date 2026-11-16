# gyldan-files validation report

17 November 2026.

## Result and scope

The functional validation matrix passes on eleven environments in Debug and
Release. Each build passes 38 CTest checks, including native file operations,
shared memory/disk protocols, source rules, and source and installed-package
consumers. Public headers compile independently and native code and tests build
with warnings treated as errors.

Clang AddressSanitizer and UndefinedBehaviorSanitizer also pass all 38 checks
on Linux ext4. These results establish the functional coverage below; they do
not constitute complete acceptance of every durability requirement.

## Environment matrix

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

Filesystem coverage refers to the volume containing actual test files.
Filesystem-specific profiles select both build and test storage; the native
process suite independently verifies ReFS, ext4, XFS and Btrfs expectations.
The Rosetta result is execution on Apple Silicon, not separate Intel hardware.

## Validated behavior

| Area | Checks |
| --- | --- |
| File operations | Bounded reads and overwrites, append, strict shrinking, zero-readable allocation, physical identity, name counts and filesystem read-only guards. |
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

## Acceptance limitations

1. **Windows durable recursive directory creation remains unsupported.**
   FILES-25/26 require a durability guarantee that the selected post-name-file
   route does not establish for directory ancestors. `DiskFolders::make`
   reports `IoError(sync_folder, operation_not_supported)` rather than claim
   success; directories may have been created before the error. A fixture
   verifies this refusal. Windows file/lock/mapping tests use harness-prepared
   directories, so passing results do not close this requirement.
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

## Evidence and configuration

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
