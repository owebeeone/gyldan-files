# gyldan-files

C++23 file, folder, lock, mapping and identity services. Generic protocols and
memory bindings are header-only; CMake selects a compiled Linux, macOS or Windows
adapter. Authored C++ contains no preprocessor conditionals.
Opens follow ordinary filesystem filename resolution, including symbolic-link
targets. There is no separate link policy or target-containment check.

```cmake
find_package(gyldan-files CONFIG REQUIRED)
target_link_libraries(memory_client PRIVATE gyldan::files)
target_link_libraries(native_client PRIVATE gyldan::files_native)
```

Include `<gyldan/files/files.h>`. Native objects are move-only; copying a
`MemoryFile` shares its open state. Reopening a name gets independent health state
and the same backing bytes. Exceptions expose typed reasons, operations, native
error codes and owned subjects.

```cpp
namespace files = gyldan::files;
namespace base = gyldan::base;
files::MemoryFolders folders;
auto folder = folders.make(files::FolderPath::from_native("example"));
auto name = files::FileName::from_native("data");
folder.create(name, [](auto& file) { file.append(base::view_of("hello")); });
auto file = folder.open(name);
auto bytes = file.read(base::ByteOffset::zero(), file.length());
```

Recognized leftover names support `folder.physical(temporary)` for identity-only
checks and `folder.open(temporary)` for explicit read-only inspection. The latter
provides bounded reads, identity and name count from one opened object; mutation
is refused. Removal remains a separate explicit operation.

Mappings retain their backing open state, have fixed lengths in 64 KiB units,
and support durable-range observers. `BasicMapping<Operations>` supplies the
same protocol to scripted native-operation fixtures; `Mapping` selects the real
adapter. There is deliberately no memory-only substitute for native mappings.

## Build and test

Diagnostic output uses the separate `AppendFile` resource. It creates missing
parent directories, opens for native atomic append, and writes each complete
rendered record with one OS write. A short write throws `PartialAppend` with
requested/written counts and is never retried as a second append. There is no
implicit durability barrier. The POSIX and Windows implementations remain in
their platform files; ordinary database `File::append` keeps its existing
positioned-write contract.

`folder.with_logger(channel)` returns a folder retaining that diagnostic route;
opened/created files and their mappings keep it. Default folders are silent.
The normal logging macros gate file/access/range/error field capture, while
the diagnostic append sink itself has no logger and cannot recursively log.

`BasicLock` accepts the same named `LockOptions` on every platform. Each
offset selects one independent byte, including beyond the end of an empty
lock file. The original constructor selects byte zero.

```cpp
files::DiskLock::name_type key(folder, lock_name);
files::DiskLock reader(key, files::LockOptions{
    .hold = files::LockHold::shared,
    .offset = base::ByteOffset::at(1),
    .access = files::FileAccess::read_only,
});
```

Read-only acquisition requires an existing file and a shared hold. Keep
opens of operational lock files within the Gyldan Files API so POSIX can
retain any descriptor whose closure would release another active hold.

Use installed `gyldan-base`/`gyldan-log`/`gyldan-testing` packages, or point
`GYLDAN_DEPENDENCY_ROOT` at a directory containing those repositories.

```sh
cmake --preset debug -DGYLDAN_DEPENDENCY_ROOT=..
cmake --build --preset debug
ctest --preset debug
```

Run the workspace's private host/compiler matrix concurrently:

```sh
gyldan-gci --repo gyldan-files --dependency gyldan-base=gyldan-base --dependency gyldan-testing=gyldan-testing --platforms rpi,rpi-xfs,rpi-btrfs,win11-x64-ntfs,win10-x64-ntfs,win11-x64-refs,win10-x64-refs,macos-arm,macos-x86,wsl-gcc,wsl-clang --parallel
```

GCI obtains login, toolchain and Debug/Release details from `~/.gci/config.yml`.
Credentials and local machine configuration stay outside the source tree.

The filesystem matrix covers Windows x64 with NTFS and ReFS,
macOS with APFS, Raspberry Pi with ext4, XFS and Btrfs, and WSL with ext4 using
GCC and Clang. Filesystem-specific profiles select both build and test storage;
the test suite independently verifies the filesystem containing actual test data.
Host mappings, credentials and storage locations are held in private GCI
configuration on all four controllers.

The latest directory-creation qualification verified both Windows hosts as
Windows 11 build 26200; legacy `win10` aliases do not establish Windows 10
coverage. Exact compiler versions and evidence are in
[validation](dev-docs/VALIDATION.md).

## Current platform limits

Windows file creation uses no-replace, write-through publication followed by a
flush of the same file. Folder sync returns `post_name_file_required` there.
That general file-publication route does **not** prove directory-ancestor
durability. `DiskFolders::make` now uses a separate strict directory barrier on
verified local NTFS, with ordinary directory write permissions. Fresh production
Shared/Python creation and deepest-first/retry behavior pass. ReFS and remote or
unqualified routes still report `IoError(sync_folder, operation_not_supported)`;
directories may already be visible after refusal. See the
[NTFS rationale](dev-docs/WINDOWS_DIRECTORY_DURABILITY.md) and
[fresh-creation evidence](../gyldan-shared-py/dev-docs/WINDOWS_CREATION_VALIDATION.md).

The Windows boot source queries the kernel boot-environment GUID dynamically.
It fails explicitly if unavailable. Same-boot stability is tested between
processes; restart, hibernation and Fast Startup acceptance remain outstanding.
Physical power-loss and full-device tests are also outside ordinary GCI runs.

See [API](dev-docs/API.md), [design](dev-docs/DESIGN.md) and
[validation](dev-docs/VALIDATION.md) for contracts, evidence and outstanding gates.
