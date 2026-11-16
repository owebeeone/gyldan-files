# gyldan-files: requirements

Status: 16 November 2026. Requirements, with proposed interfaces. A signature
marked *proposed* is a starting point, not a decision.

## Purpose

gyldan-files is the only place gyldan talks to the operating system. It
supplies files, folders, locks, memory mapping, durable sync, the identity of
the current boot, a value that tells a child of `fork` from its parent, and a
source of entropy, each behind an interface that has a second implementation
in memory. Everything above it is written against those interfaces, so the
logic of the catalogue, the journal and recovery can be tested with no disk,
and a power loss can be simulated exactly.

## Where it sits

- **Uses:** [gyldan-base](../../gyldan-base/dev-docs/REQUIREMENTS.md).
- **Used by:** gyldan-catalog, gyldan-journal, gyldan-mapped and
  gyldan-shared. See [the repository map](../../dev-docs/repo-map.md).
- **Rules for the code:**
  [C++ coding standards](../../dev-docs/CPP_CODING_STANDARDS.md). Rule 6
  governs this repository more than any other.

## Requirements

### General

- **FILES-1.** No other repository that is part of the database makes an
  operating-system call. gyldan-testing, which is test support and is used
  by nothing that ships, makes its own for starting and killing processes
  and for temporary files and folders (TEST-41 there), because the tests of
  this repository use it.
- **FILES-2.** It names no idea of the model and no gyldan file format. It
  does not know what a journal or a segment is.
- **FILES-3.** What differs between systems is in one source file per system,
  chosen by the build. There is no preprocessor conditional.
- **FILES-4.** It works on macOS, Linux and Windows, from the first build.
- **FILES-5.** Every interface here except mapping has an implementation in
  memory that behaves the same, and each can be made to fail on demand.
- **FILES-6.** Taking and releasing locks is safe from several threads at
  once: of two threads that race to take one lock alone, exactly one gets
  it. Making a mapping durable is safe from several threads at once, and
  while other threads and other processes read and write through mappings of
  the same file.
- **FILES-7.** No file, lock or mapping handle is inherited by a program the
  process starts. So a lock is never kept alive by such a program after its
  holder has ended.
- **FILES-8.** A failure of the operating system is an I/O error that carries
  which operation failed, the system's own error code, and the name of the
  file or folder. Being refused a lock that another holds, and asking for a
  name that is not there, are errors of their own and never I/O errors.
- **FILES-9.** A file or folder that cannot be looked at, opened, listed or
  removed, for want of permission say, is an I/O error. It is never reported
  as missing.

### Files

- **FILES-10.** A file offers: its length; reading bytes at an offset;
  appending bytes at the end; writing bytes at an offset within its length;
  making everything written so far durable; and cutting the file back to a
  length.
- **FILES-11.** An append that fails may have written some of its bytes. The
  caller is told that it failed and nothing about how far it got.
- **FILES-12.** Making a file durable means the bytes survive a power loss.
  On each system it is the call that reaches the device, not only the
  operating system's cache.
- **FILES-13.** After a sync has failed, a later sync that succeeds proves
  nothing about the bytes the failed one covered. The file object records the
  failure and refuses further appends, writes at an offset and syncs until
  the caller has cut the file back. Cutting back does not undo an overwrite
  of bytes that remain in the file.
- **FILES-14.** A file can be identified physically, so that two paths to one
  file are known to be the same file and a copy is known to be another.
- **FILES-15.** Cutting a file to a length greater than its own leaves the
  file as it is, on disk and in memory alike. Cutting never lengthens a file.
- **FILES-16.** Where a file system does not offer the call that reaches the
  device, the system's ordinary sync is used instead, and the sync does not
  fail for that reason.
- **FILES-17.** Writing bytes at an offset changes only the requested range
  and never changes the file's length. A range outside the file is refused
  before any byte is written. The write need not be atomic; if it fails,
  some of its bytes may have been written, and the caller is told only that
  it failed. The file's sync makes these writes durable together with its
  appends (FILES-12).
- **FILES-18.** An already-open file can be marked read-only in the
  filesystem through that same file object, without changing its bytes,
  length or physical identity. On POSIX this removes the write permission
  bits; on Windows it sets the file's read-only attribute. This is an extra
  guard against accidental writes under the filesystem's rules, not a new
  security or ACL guarantee. It does not promise to revoke access already
  held by file handles or mappings, and is separate from mapping protection
  (FILES-48).
  Success is never evidence that contents, a checksum or a seal are valid
  or durable; it permits no validation bypass. Failure reports an I/O error
  naming this operation and does not undo previously durable bytes. The
  in-memory implementation supports the same metadata operation and an
  injected failure. Authorized removal of a protected file remains supported;
  a platform may clear the guard solely as part of removing that same file.
  If removal fails, restoration is attempted and any restoration failure is
  reported too. This permits no body/header rewrite or general make-writable
  operation.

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
  A folder lists its temporary names apart from its entries, each with the
  real name it was made for. Only a name of exactly the temporary form is
  listed there, and gyldan-files removes none unasked.
- **FILES-24.** A file's number of names can be read, so that a file with a
  second name elsewhere is detected.
- **FILES-25.** A folder can be made, together with every ancestor that is
  missing. The making is durable when the call returns: the parent of each
  folder made has had its entries made durable, deepest first.
- **FILES-26.** Making a folder that is already there succeeds. It makes
  durable again what an earlier attempt that was interrupted may have left
  unsynced: the folder's own entry in its parent, and the entry of each
  ancestor that holds nothing but the way down. A parent whose entry this
  call did not make and which cannot be opened to sync is passed over; a
  parent whose entry this call made must sync, or the call fails.
- **FILES-27.** A creation reports success only once the new name is durable.
  If it fails after the name was given, cleanup attempts to remove that
  attempt's name. When cleanup succeeds, no file remains under that name and
  creation can be tried again. If cleanup also fails, report both the original
  failure and the cleanup failure, with the attempted path and any known
  remaining entry's path and physical identity when available. Report only
  observed facts:
  removal or namespace-sync failure may leave the namespace outcome unknown,
  so neither absence nor a remaining entry is asserted without evidence.
  The named file may already be fully prepared even when name durability is
  uncertain; it is not automatically incomplete or corrupt. A retry inspects
  and revalidates an existing entry rather than overwriting it or a competing
  creator's file. File-creation uncertainty is separate from a database
  transaction's commit outcome. Compound diagnostic spelling is proposed.
- **FILES-28.** On a system that cannot make a folder durable by itself,
  making a folder's entries durable does nothing, and a new name is made
  durable by making the file durable after it has its real name.
- **FILES-29.** Opening a name that is not there is refused by an error of
  its own. Creating a name that is there is refused as taken (FILES-22).

### Locks

- **FILES-30.** A lock on a file belongs to the handle that took it. It is
  held until that handle is released, whatever else the process opens and
  closes.
- **FILES-31.** A lock is held alone or shared (FILES-39). While it is held
  alone, every other attempt to take it, in either way, is refused, whether
  it comes from another process or from elsewhere in the same process.
- **FILES-32.** A process made by `fork` holds none of its parent's locks, and
  the parent's locks are unaffected, whatever the child then does.
  Destroying in the child a lock object that the parent made releases
  nothing of the parent's and writes nothing.
- **FILES-33.** Taking a lock never waits. It succeeds or is refused at once
  with a named error. Trying to take a lock is the only way to learn whether
  it is held.
- **FILES-34.** A lock is released when the process holding it ends, however
  it ends. On some systems the release comes a short time after the holder
  has ended, so a refusal just after a holder's death is not permanent.
- **FILES-35.** There is one lock primitive, held alone or shared. Nothing in
  gyldan uses another.
- **FILES-36.** Taking a lock makes the lock file if it is not there. A
  failure to open or lock it for any reason other than another holder is an
  I/O error, never "busy".
- **FILES-37.** A lock file carries exactly one lock. Taking and releasing
  the lock never change the file's contents or its length.
- **FILES-38.** A lock is refused whatever path the second attempt reaches
  the lock file by: a second name of the file, a symbolic link, or the same
  name in another letter case where the file system ignores case.
- **FILES-39.** A lock can be held shared. Any number of holders, in one
  process or several, hold it shared together. An attempt to take it shared
  is refused only while a holder has it alone, and an attempt to take it
  alone is refused while anyone holds it in either way. FILES-30, FILES-32
  to FILES-34 and FILES-36 to FILES-38 hold for a shared hold as for a hold
  alone.
- **FILES-72.** A lock held alone can be made shared in place, by its holder,
  without releasing it first. Where the system makes the change in one step,
  the lock is never free in between. Where it does not, another holder can
  take the lock during the change, and the call then fails. A call that
  fails does so with an I/O error and leaves the lock possibly not held, so
  the holder gives it up. A shared hold is never made a hold alone in place:
  its holder releases it and takes the lock again.
- **FILES-73.** A lock is made from one value that names it: the folder and
  the name of its lock file. The lock's type says what that value is. So
  code that knows only that a lock is taken when made from its name and
  released when destroyed uses a file lock as it is, as the writer of
  gyldan-generations does (GEN-60 there).

### Mapping

- **FILES-40.** A file is mapped into memory whole. The mapping covers the
  file's full length, is shared with every other mapping of the file, and
  starts at an address aligned to an alignment the caller gives. The
  addresses from the end of the mapping up to the next multiple of that
  alignment are kept free for as long as the mapping lives. Establishing the
  mapping does not scan, clear, prefetch or prefault the entire file body.
  Application access leaves unused body pages untouched; the operating system
  manages residency and read-ahead. File storage allocation (FILES-43) is
  separate from requiring all mapped pages to be resident in memory.
- **FILES-41.** A mapping never moves and never changes length. Nothing here
  lengthens or shortens a file that is mapped.
- **FILES-42.** A process that has a file mapped sees what any other process
  writes through its own mapping of the file, with no further call.
- **FILES-43.** A file that will be mapped is made at its full length with
  its storage allocated, so that running out of space is an error from that
  call and never a fault on a later write through a mapping. The bytes not
  yet written read as zero. On a file system that cannot allocate storage
  ahead, the file is made at its length without it; only there can a later
  write fail for want of space. Making such a file can wait on a sync in
  progress on the same volume, so a caller makes it ahead of need.
- **FILES-44.** A file can be mapped read-only. A write through that mapping
  faults at once.
- **FILES-45.** A range of addresses can be reserved with no file behind it.
  It reads as zero everywhere from the start, can be read and written
  anywhere with no further call, and uses memory only for the pages that are
  written.
- **FILES-46.** A range of a mapping can be made durable. The call returns
  only when the device has those bytes and the file's length, and it may
  write more than the range asked for. It can be called while other
  processes have the file mapped.
- **FILES-47.** A whole mapped file can be made durable in one call.
- **FILES-48.** A mapping made for reading and writing can be made read-only
  in place. Its addresses do not change, and from then on a write through it
  faults at once.
- **FILES-49.** The length of a file that is mapped is a whole multiple of
  one unit, 64 KiB, which is a multiple of every page size in use and is
  valid as a mapping length on every supported system. Mapping a file of any
  other length is refused by name.
- **FILES-70.** A mapping can be asked to lie wholly below an address the
  caller gives. If the system places it at or past that address, nothing
  stays mapped and the call is refused by name.
- **FILES-71.** A test can be told of each range of a mapping as it is made
  durable: the range that was asked for, once the device has it and before
  the call returns. With that a test keeps a copy of the file holding only
  what a power loss is sure to keep, which stands in for the count a file in
  memory keeps (FILES-60).

### The system

- **FILES-50.** It gives the identity of the current boot of the system: a
  value that is the same for every process until the system restarts and
  different afterwards.
- **FILES-51.** It supplies a source of UUIDs that meets `UuidSource` of
  gyldan-base, takes each UUID from the system's entropy, and never repeats a
  parent's UUIDs in a process made by `fork`.
- **FILES-52.** If the system cannot give the identity of the current boot,
  the call fails with an I/O error. It never returns a made-up or empty
  identity.
- **FILES-53.** It gives a value that is the same for the life of a process
  and differs in every process made from it by `fork`. A value recorded
  before a fork equals the current one in the parent and differs from it in
  the child, so anything opened before a fork can tell that it is being used
  in the child.
- **FILES-54.** A boot identity is a run of at most 64 bytes that can be
  written to a file and made again from those bytes. There is a distinct
  value for "no boot recorded", which equals no real boot.

### The implementations in memory

- **FILES-60.** A file in memory keeps count of which bytes have been made
  durable. A test can ask for the bytes a power loss is sure to keep, and for
  the bytes it might keep, including old and new bytes from writes at an
  offset.
- **FILES-61.** A file in memory can be told to fail appends past a given
  length, after writing the bytes that fit, to fail a write at an offset
  after writing a chosen number of its bytes, and to fail syncs.
- **FILES-62.** A folder in memory holds files in memory, with the same rules
  for creating and naming as a folder on disk.
- **FILES-63.** A lock in memory is a lock on a file of a folder in memory.
  It is held alone or shared, refuses a holder in the same process exactly
  as the real one does (FILES-31, FILES-39), and can be made shared in place
  (FILES-72).
- **FILES-64.** A boot identity, a UUID source and the value of FILES-53 can
  be given fixed values by a test. A test can change the boot identity to
  stand for a restart and the value of FILES-53 to stand for a fork, and can
  make the boot identity fail.
- **FILES-65.** A folder in memory keeps count of which names have been made
  durable. A test can ask for the entries a power loss is sure to keep, and
  for the entries it might keep. The folder can be told to fail giving a real
  name and to fail making its entries durable.
- **FILES-66.** A file in memory can be told to fail being made at a length,
  as a full disk does. A lock in memory can be told to fail with an I/O
  error, when it is taken and when it is made shared.
- **FILES-67.** Folders in memory can be made as FILES-25 and FILES-26 make
  them on disk, with the same count of what a power loss is sure to keep,
  and the making can be told to fail.
- **FILES-68.** A file in a folder in memory can be given a second name, so
  that FILES-14, FILES-24 and FILES-38 are tested in memory.

## Interface (proposed)

Namespace `gyldan::files`.

```cpp
// ---- names
class FileName;                 // one name in a folder; made from text, refused if it is not one name
class FolderPath;               // where a folder is: a path on disk, or a path in a MemoryFolders
class NameCount;                // FILES-24: typed number: one(), is_one()
class PhysicalFile;             // FILES-14: compares equal for one file, whatever name reached it

// ---- files
template<class F>
concept File = requires(F& file, const F& reader, base::ByteView bytes, base::ByteOffset at, base::ByteCount count) {
    { reader.length() } -> std::same_as<base::ByteCount>;
    { reader.read(at, count) } -> std::same_as<base::Bytes>;     // fewer at the end of the file
    file.append(bytes);                                          // throws IoError
    file.write_at(at, bytes);                                    // FILES-17: within current length; throws IoError
    file.sync();                                                 // throws IoError
    file.make_read_only();                                       // FILES-18: filesystem guard, not mapping protection
    file.truncate(count);                                        // FILES-15: never lengthens
    file.allocate(count);                                        // FILES-43: to this length, storage allocated; throws IoError
};

class DiskFile;                 // meets File
class MemoryFile {              // meets File; copies share one content
public:
    static MemoryFile holding(base::Bytes bytes);
    void fail_appends_beyond(base::ByteCount length);
    void fail_writes_after(base::ByteCount count);                // FILES-61: bytes of each write_at before failure
    void fail_syncs();
    void fail_allocations();                  // FILES-66
    void fail_make_read_only();              // FILES-18: injected IoError
    void heal();
    const base::Bytes& bytes() const;         // what a power loss might keep
    base::Bytes durable_bytes() const;        // what a power loss is sure to keep
};

// ---- folders
enum class Creation { created, name_taken };
struct Leftover { FileName temporary; FileName made_for; };      // FILES-23

template<class D>
concept Folder = requires(D& folder, const D& reader, const FileName& name) {
    typename D::file;                                            // meets File
    typename D::lock;                                            // meets FileLock; named by LockName<D>
    { reader.entries() } -> std::same_as<std::vector<FileName>>; // real names only
    { folder.open(name) } -> std::same_as<typename D::file>;     // throws NotFound, IoError
    { folder.create(name, /* a function that writes the new file */) } -> std::same_as<Creation>;   // FILES-21, FILES-22, FILES-27
    folder.remove(name);
    folder.sync();
    { reader.leftovers() } -> std::same_as<std::vector<Leftover>>;   // FILES-23
    { reader.physical(name) } -> std::same_as<PhysicalFile>;     // FILES-14
    { reader.names_of(name) } -> std::same_as<NameCount>;        // FILES-24
};

class DiskFolder;               // meets Folder
class MemoryFolder {            // meets Folder; copies share one content
public:
    void fail_naming();                                          // FILES-65
    void fail_syncs();
    void fail_locks();                                           // FILES-66: IoError, not LockBusy
    void heal();
    std::vector<FileName> durable_entries() const;               // what a power loss is sure to keep
    void add_name(const FileName& existing, const FileName& second);   // FILES-68
};

// Where folders are opened and made (FILES-25, FILES-26, FILES-67).
template<class T>
concept Folders = requires(T& folders, const FolderPath& path) {
    typename T::folder;                                          // meets Folder
    { folders.open(path) } -> std::same_as<typename T::folder>;  // throws NotFound, IoError
    { folders.make(path) } -> std::same_as<typename T::folder>;  // with missing ancestors, durably
};

class DiskFolders;              // meets Folders; its folder is DiskFolder
class MemoryFolders {           // meets Folders; its folder is MemoryFolder
public:
    void fail_making();
    void fail_syncs();
    void heal();
    std::vector<FolderPath> durable_folders() const;             // what a power loss is sure to keep
};

// ---- locks
enum class LockHold { alone, shared };                           // FILES-31, FILES-39

template<class D>
class LockName {                // FILES-73: the folder and the name of a lock file
public:
    LockName(D& folder, FileName name);
};

// Taken when made from what names it, released when destroyed.
template<class L>
concept FileLock = std::destructible<L> &&
    std::constructible_from<L, const typename L::name_type&> &&             // FILES-73: taken alone
    std::constructible_from<L, const typename L::name_type&, LockHold> &&   // FILES-39
    requires(L& lock, const L& held) {
        { held.hold() } -> std::same_as<LockHold>;
        lock.make_shared();                                      // FILES-72; throws IoError
    };

class DiskLock {                // meets FileLock; making one makes the file (FILES-36)
public:
    using name_type = LockName<DiskFolder>;
    explicit DiskLock(const name_type& name);                    // alone; throws LockBusy, IoError
    DiskLock(const name_type& name, LockHold hold);              // throws LockBusy, IoError
    LockHold hold() const noexcept;
    void make_shared();                                          // FILES-72; throws IoError
};
class MemoryLock;               // meets FileLock; its name_type is LockName<MemoryFolder>; throws LockBusy, IoError

// ---- mapping
enum class MappingAccess { read_only, read_write };
class AddressLimit;             // FILES-70: an address a mapping must lie wholly below; none(), below(address)

template<class O>               // FILES-71: for tests
concept DurableObserver = requires(O& observer, base::ByteOffset from, base::ByteCount count) {
    observer.made_durable(from, count);                // the range asked for; called before make_durable returns
};

class Mapping {
public:
    static base::ByteCount unit() noexcept;                                    // FILES-49
    // FILES-40, FILES-70; throws IoError, BadMappingLength, MappingOutOfRange.
    static Mapping map(DiskFile&, base::Alignment start, MappingAccess access,
                       AddressLimit limit = AddressLimit::none());
    std::byte* base() const noexcept;
    base::ByteCount length() const noexcept;           // the file's full length; never changes
    MappingAccess access() const noexcept;
    void make_durable(base::ByteOffset from, base::ByteCount count);   // FILES-46; throws IoError
    void make_durable();                               // FILES-47: the whole file
    void make_read_only();                             // FILES-48
    template<DurableObserver Observer>
    void report_durable_to(Observer& observer);        // FILES-71
};

class Reservation {                                    // FILES-45
public:
    static Reservation reserve(base::ByteCount size);  // throws IoError
    std::byte* base() const noexcept;
    base::ByteCount size() const noexcept;
};

// ---- the system
class BootIdentity {                                   // FILES-50, FILES-54
public:
    static base::ByteCount largest() noexcept;         // 64 bytes
    static BootIdentity none() noexcept;               // no boot recorded
    static BootIdentity from_bytes(base::ByteView bytes);   // throws if longer than largest()
    base::ByteView bytes() const noexcept;
    bool is_none() const noexcept;
    friend bool operator==(const BootIdentity&, const BootIdentity&) noexcept;
};
template<class B> concept BootSource = requires { { B::current() } -> std::same_as<BootIdentity>; };
struct SystemBoot { static BootIdentity current(); };  // throws IoError (FILES-52)

class ProcessIdentity;          // FILES-53: equal within one process, different in a child of fork
template<class P> concept ProcessSource = requires { { P::current() } -> std::same_as<ProcessIdentity>; };
struct SystemProcess { static ProcessIdentity current() noexcept; };

class SystemUuidSource {        // meets base::UuidSource; FILES-51
public:
    base::Uuid next();
};

// ---- errors
enum class IoFault {
    open, read, append, sync, truncate, allocate, create, name, list, remove, make_folder,
    map, protect, make_file_read_only, lock, share_lock, boot,
};
class IoError  : public std::runtime_error {
public:
    IoFault fault() const noexcept;                    // which operation failed
    std::error_code code() const noexcept;             // the system's own error code
    const std::string& subject() const noexcept;       // the name of the file or folder
};
class NotFound : public std::runtime_error {};         // FILES-29
class LockBusy : public std::runtime_error {};
class BadMappingLength : public std::invalid_argument {};   // FILES-49
class MappingOutOfRange : public std::runtime_error {};     // FILES-70
```

A test supplies its own `BootSource` and `ProcessSource` for FILES-64.

## Tests required

- One suite for the `File`, `Folder` and `Folders` concepts, run on disk and
  in memory.
- Creation: a file interrupted before it has its real name is not found; two
  creators at once, one wins; a creation that fails after the name was given
  leaves no file under that name when cleanup succeeds and can be tried again.
  Also fail cleanup removal and namespace sync: both failures and known
  identity/path facts are retained, unknown namespace state is explicit,
  fully prepared bytes are not labelled corrupt, and retry inspects and
  revalidates existing entries while preserving no-replace creation.
- Leftovers: each is listed with the real name it was made for; names that
  only resemble the temporary form are not listed.
- A file made at a length: it reads as zero; on a full disk the call fails
  and no later write does. In memory the failure is asked for.
- Cutting a file to a length greater than its own leaves it as it is, on disk
  and in memory.
- Opening a name that is not there is refused by its own error; a file or
  folder that cannot be looked at is an I/O error and not "missing". Each I/O
  error carries its operation, the system's code and the name.
- Making a folder: every missing ancestor is made; making one that is there
  succeeds; an attempt interrupted before its syncs, then made again, leaves
  every entry durable. In memory, what a power loss is sure to keep is
  checked at each step.
- Locks: refused in the same process and from another; held across the
  opening and closing of other handles to the same file; a forked child holds
  none, and a lock object of the parent's destroyed in the child leaves the
  parent holding its lock; released when the holder is killed, allowing for
  a short delay; taking one makes the lock file and leaves its length as it
  was; refused through a second path to the same file, on disk and in
  memory; two threads racing, one wins; a program the holder starts does not
  keep the lock; a failure that is not another holder is an I/O error.
- Shared locks, on disk and in memory: several holders share one lock, in one
  process and across processes; a hold alone is refused while anyone shares,
  and a shared hold while one holds alone; a hold alone made shared lets
  other sharers in and still refuses a hold alone; a shared holder that is
  killed releases its hold; a failure to make a lock shared is an I/O error
  (FILES-39, FILES-72).
- A lock is made, from the one value that names it, by code that knows
  nothing else of it (FILES-73).
- Mapping: the start is aligned as asked; a file whose length is not a
  multiple of the unit is refused by name; a second process sees what the
  first writes; a write through a read-only mapping faults; a mapping made
  read-only in place keeps its addresses and then faults on a write; a range
  and a whole file made durable, from several threads at once and while
  another process has the file mapped; a mapping asked to lie below an
  address that the system places it past is refused by name with nothing
  left mapped (FILES-70).
- Each range of a mapping made durable is reported to the test as it was
  asked for, before the call returns, and a copy of the file kept from those
  reports holds what was made durable (FILES-71).
- A reserved range reads as zero and can be written anywhere.
- The boot identity: out to bytes and back; more than 64 bytes refused; "no
  boot recorded" equals no real one; a source that fails is an I/O error.
- The value of FILES-53: unchanged in the parent after a fork, different in
  the child and different again in a child of the child.
- FILES-13: after a failed sync the file refuses until cut back.
- Writing at the start, middle and end of an existing file changes only the
  requested range and preserves the length. An out-of-bounds range changes
  nothing. Failure after each possible partial write, then sync or power
  loss, is tested in memory (FILES-17, FILES-60, FILES-61).
- The memory file's two views of its bytes, after appends, writes at an
  offset, syncs and failures in every order.
- FILES-18 on disk and in memory: marking the already-open file changes no
  bytes, length or physical identity; aliases still name that same file.
  Exercise the platform's permission guard, retained descriptors/mappings,
  injected failure after a successful sync, and authorized removal/replacement
  of a protected file. Permission state never changes validation or durability
  decisions. Test mapping protection separately.
- The memory folder's two views of its entries, after creations, removals,
  syncs and failures in every order.

## Out of scope

- The header at the front of a gyldan file, and which files make a database:
  [gyldan-catalog](../../gyldan-catalog/dev-docs/REQUIREMENTS.md).
- Segments and address lookup:
  [gyldan-mapped](../../gyldan-mapped/dev-docs/REQUIREMENTS.md).
- The writer's lock of a database held in process memory. It is not an
  operating-system matter:
  [gyldan-generations](../../gyldan-generations/dev-docs/REQUIREMENTS.md).
- A network file system, or any file system on which locks and shared
  mappings have not been verified. Locks and shared mappings are guaranteed
  only on a local file system of one machine.
- The operating system's number for a process. Nothing in gyldan identifies
  a process by number; FILES-53 is how a process learns that it is a child.

## Settled choices

Choices that need no further decision.

- **A lock is taken on a lock file,** not on the file it guards. The catalogue
  says which lock file: one for each unit of a database, for its writer, and
  one for each database, for its opens (CAT-61 and CAT-67 there).
- **Mapping has no implementation in memory.** The heap segments of
  gyldan-generations serve that purpose.
- **Existing file bytes are changed by bounded writes at an offset.**
  FILES-17 supplies the operation for the two journal end-record slots of
  JRN-54. The file's sync covers both appends and overwrites; the memory
  implementation models their durability and partial failures. Replacing a
  small file is not required for this purpose.
- **Filesystem read-only is an additional guard.** FILES-18 changes permission
  metadata after the owning component has completed its durability protocol.
  It is not a checksum receipt, a durable-seal marker or mapping protection.

## Deferred

Sealed-segment tail truncation is outside the first build, including for
automatically oversized segments if that separate deferred provider feature
is added. This defers no generic file primitive:
`File::truncate` and `File::sync` remain required for ordinary unmapped files
and journal cutback, and the FILES-18 read-only guard remains required.

## Open decisions

None in this repository. The ordering and trust rules for journal end-record
writes belong to gyldan-journal (JRN-31, JRN-54, JRN-55).
