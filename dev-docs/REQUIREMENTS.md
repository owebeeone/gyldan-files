# gyldan-files: requirements

Status: 16 November 2026. Requirements, with proposed interfaces. A signature
marked *proposed* is a starting point for review, not a decision.

## Purpose

gyldan-files is the only place gyldan talks to the operating system. It
supplies files, folders, locks, memory mapping, durable sync, the identity of
the current boot and a source of entropy, each behind an interface that has a
second implementation in memory. Everything above it is written against
those interfaces, so the logic of the catalogue, the journal and recovery can
be tested with no disk, and a power loss can be simulated exactly.

## Where it sits

- **Uses:** [gyldan-base](../../gyldan-base/dev-docs/REQUIREMENTS.md).
- **Used by:** gyldan-catalog, gyldan-journal, gyldan-mapped and
  gyldan-shared. See [the repository map](../../dev-docs/repo-map.md).
- **Rules for the code:**
  [C++ coding standards](../../dev-docs/CPP_CODING_STANDARDS.md). Rule 6
  governs this repository more than any other.

## Requirements

### General

- **FILES-1.** No other gyldan repository makes an operating-system call.
- **FILES-2.** It names no idea of the model and no gyldan file format. It
  does not know what a journal or a segment is.
- **FILES-3.** What differs between systems is in one source file per system,
  chosen by the build. There is no preprocessor conditional.
- **FILES-4.** It works on macOS, Linux and Windows, from the first build.
- **FILES-5.** Every interface here except mapping has an implementation in
  memory that behaves the same, and each can be made to fail on demand.

### Files

- **FILES-10.** A file offers: its length; reading bytes at an offset;
  appending bytes at the end; making everything appended so far durable; and
  cutting the file back to a length.
- **FILES-11.** An append that fails may have written some of its bytes. The
  caller is told that it failed and nothing about how far it got.
- **FILES-12.** Making a file durable means the bytes survive a power loss.
  On each system it is the call that reaches the device, not only the
  operating system's cache.
- **FILES-13.** After a sync has failed, a later sync that succeeds proves
  nothing about the bytes the failed one covered. The file object records the
  failure and refuses further appends and syncs until the caller has cut the
  file back.
- **FILES-14.** A file can be identified physically, so that two paths to one
  file are known to be the same file and a copy is known to be another.

### Folders and creating files

- **FILES-20.** A folder offers: listing its entries; opening a file by name;
  creating a file; removing a file; and making its entries durable.
- **FILES-21.** A new file is created under a temporary name, written, made
  durable, and only then given its real name. A file is never seen under its
  real name half written.
- **FILES-22.** Giving the real name does not replace an existing file. If two
  processes create the same name at once, exactly one succeeds and the other
  is told the name is taken.
- **FILES-23.** A temporary name can never be mistaken for a real one, and
  leftovers of a creation that was interrupted can be recognised and removed.
- **FILES-24.** A file's number of names can be read, so that a file with a
  second name elsewhere is detected.

### Locks

- **FILES-30.** A lock on a file belongs to the handle that took it. It is
  held until that handle is released, whatever else the process opens and
  closes.
- **FILES-31.** A second attempt to take the lock is refused, whether it comes
  from another process or from elsewhere in the same process.
- **FILES-32.** A process made by `fork` holds none of its parent's locks, and
  the parent's locks are unaffected.
- **FILES-33.** Taking a lock never waits. It succeeds or is refused at once
  with a named error.
- **FILES-34.** A lock is released when the process holding it ends, however
  it ends.
- **FILES-35.** There is one lock primitive. Nothing in gyldan uses another.

### Mapping

- **FILES-40.** A file can be mapped into memory with a range of addresses
  reserved that is larger than the file, so that the file can grow without
  moving.
- **FILES-41.** A mapped file can be made longer. Bytes already mapped keep
  their addresses.
- **FILES-42.** A process that has a file mapped can take in growth made by
  another process.
- **FILES-43.** A file can be made longer ahead of need, in a step the caller
  chooses, so that the cost of growing is not paid inside a commit. On some
  systems growing a file waits on any sync in progress on the same volume.
- **FILES-44.** A file can be mapped read-only. A write through that mapping
  faults at once.
- **FILES-45.** A range of addresses can be reserved with no file behind it.

### The system

- **FILES-50.** It gives the identity of the current boot of the system: a
  value that is the same for every process until the system restarts and
  different afterwards.
- **FILES-51.** It supplies a source of UUIDs that meets `UuidSource` of
  gyldan-base, takes each UUID from the system's entropy, and never repeats a
  parent's UUIDs in a process made by `fork`.

### The implementations in memory

- **FILES-60.** A file in memory keeps count of which bytes have been made
  durable. A test can ask for the bytes a power loss is sure to keep, and for
  the bytes it might keep.
- **FILES-61.** A file in memory can be told to fail appends past a given
  length, after writing the bytes that fit, and to fail syncs.
- **FILES-62.** A folder in memory holds files in memory, with the same rules
  for creating and naming as a folder on disk.
- **FILES-63.** A lock in memory refuses a second holder in the same process,
  as the real one does.
- **FILES-64.** A boot identity and a UUID source can be given fixed values by
  a test.

## Interface (proposed)

Namespace `gyldan::files`.

```cpp
// ---- files
template<class F>
concept File = requires(F& file, const F& reader, base::ByteView bytes, base::ByteOffset at, base::ByteCount count) {
    { reader.length() } -> std::same_as<base::ByteCount>;
    { reader.read(at, count) } -> std::same_as<base::Bytes>;     // fewer at the end of the file
    file.append(bytes);                                          // throws IoError
    file.sync();                                                 // throws IoError
    file.truncate(count);
};

class DiskFile;                 // meets File
class MemoryFile {              // meets File; copies share one content
public:
    static MemoryFile holding(base::Bytes bytes);
    void fail_appends_beyond(base::ByteCount length);
    void fail_syncs();
    void heal();
    const base::Bytes& bytes() const;         // what a power loss might keep
    base::Bytes durable_bytes() const;        // what a power loss is sure to keep
};

class PhysicalFile;             // FILES-14: compares equal for one file

// ---- folders
enum class Creation { created, name_taken };

template<class D>
concept Folder = requires(D& folder, const D& reader, const FileName& name) {
    typename D::file;                                            // meets File
    { reader.entries() } -> std::same_as<std::vector<FileName>>;
    { folder.open(name) } -> std::same_as<typename D::file>;
    { folder.create(name, /* a function that writes the new file */) } -> std::same_as<Creation>;   // FILES-21, FILES-22
    folder.remove(name);
    folder.sync();
    { reader.leftovers() } -> std::same_as<std::vector<FileName>>;   // FILES-23
};

class DiskFolder;               // meets Folder
class MemoryFolder;             // meets Folder

// ---- locks
template<class L>
concept FileLock = std::destructible<L>;      // taken when made, released when destroyed

class DiskLock;                 // made from a file in a DiskFolder; throws LockBusy
class MemoryLock;               // made from a file in a MemoryFolder; throws LockBusy

// ---- mapping
class Mapping {
public:
    static Mapping map(DiskFile&, base::ByteCount reserved, MappingAccess access);
    std::byte* base() const noexcept;
    base::ByteCount committed() const noexcept;
    void grow(base::ByteCount new_committed);          // FILES-41
    void follow(base::ByteCount new_committed);        // FILES-42
};
enum class MappingAccess { read_only, read_write };
void grow_ahead(DiskFile&, base::ByteCount new_length);   // FILES-43

// ---- the system
class BootIdentity;             // compares equal within one boot
template<class B> concept BootSource = requires { { B::current() } -> std::same_as<BootIdentity>; };
struct SystemBoot { static BootIdentity current(); };

class SystemUuidSource {        // meets base::UuidSource; FILES-51
public:
    base::Uuid next();
};

// ---- errors
enum class IoFault { read, append, sync, truncate, create, map, grow, lock };
class IoError  : public std::runtime_error { public: IoFault fault() const noexcept; };
class LockBusy : public std::runtime_error {};
```

## Tests required

- One suite for the `File` and `Folder` concepts, run on disk and in memory.
- Creation: a file interrupted before it has its real name is not found; two
  creators at once, one wins.
- Locks: refused in the same process and from another; held across the
  opening and closing of other handles to the same file; a forked child holds
  none; released when the holder is killed.
- Mapping: growth in place; a second process follows it; a write through a
  read-only mapping faults.
- FILES-13: after a failed sync the file refuses until cut back.
- The memory file's two views of its bytes, after appends, syncs and failures
  in every order.

## Out of scope

- The header at the front of a gyldan file, and which files make a database:
  [gyldan-catalog](../../gyldan-catalog/dev-docs/REQUIREMENTS.md).
- Segments and address lookup:
  [gyldan-mapped](../../gyldan-mapped/dev-docs/REQUIREMENTS.md).

## Settled choices

Choices that need no further decision.

- **A lock is taken on a lock file,** not on the file it guards. The catalogue
  says which lock file (CAT-61 there).
- **Mapping has no implementation in memory.** The heap segments of
  gyldan-generations serve that purpose.

## Open decisions

None.
