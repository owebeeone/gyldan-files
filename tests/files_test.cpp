#include <atomic>
#include <barrier>
#include <fstream>
#include <gtest/gtest.h>
#include <gyldan/files/files.h>
#include <thread>
namespace f = gyldan::files;
namespace b = gyldan::base;
using Count = b::ByteCount;
using Offset = b::ByteOffset;
static auto name(const char *text) {
    return f::FileName::from_native(text);
}
static b::Bytes bytes(std::string_view text) {
    return b::Bytes(text.begin(), text.end());
}
struct MemoryWorld {
    using Folders = f::MemoryFolders;
    static auto setup(Folders &folders, const std::filesystem::path &path) {
        return folders.make(f::FolderPath::from_native(path));
    }
};
struct DiskWorld {
    using Folders = f::DiskFolders;
    static auto setup(Folders &folders, const std::filesystem::path &path) {
        std::filesystem::create_directories(path);
        return folders.open(f::FolderPath::from_native(path));
    }
};
template <class World> class FileContract : public ::testing::Test {
  protected:
    typename World::Folders folders;
    std::filesystem::path root =
        std::filesystem::temp_directory_path() / f::SystemUuidSource{}.next().text();
    decltype(World::setup(folders, root)) folder = World::setup(folders, root);
    ~FileContract() override {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    auto create(std::string_view value = "abcdef") {
        folder.create(name("data"), [&](auto &file) { file.append(b::view_of(value)); });
        return folder.open(name("data"));
    }
};
using Worlds = ::testing::Types<MemoryWorld, DiskWorld>;
TYPED_TEST_SUITE(FileContract, Worlds);
TYPED_TEST(FileContract, ReadWriteCutbackAndIdentity) {
    auto file = this->create();
    const auto id = file.physical();
    EXPECT_EQ(file.read(Offset::at(2), Count::bytes(40)), bytes("cdef"));
    EXPECT_TRUE(file.read(Offset::at(99), Count::bytes(2)).empty());
    file.write_at(Offset::at(2), b::view_of("XY"));
    EXPECT_EQ(file.read(Offset::zero(), Count::bytes(6)), bytes("abXYef"));
    EXPECT_THROW(file.write_at(Offset::at(5), b::view_of("oops")), f::InvalidFileUse);
    EXPECT_EQ(file.length(), Count::bytes(6));
    file.truncate(Count::bytes(99));
    EXPECT_EQ(file.length(), Count::bytes(6));
    file.truncate(Count::bytes(3));
    file.append(b::view_of("!"));
    file.sync();
    auto reopened = this->folder.open(name("data"));
    EXPECT_EQ(reopened.physical(), id);
    EXPECT_EQ(reopened.read(Offset::zero(), Count::bytes(99)), bytes("abX!"));
    EXPECT_TRUE(reopened.names().is_one());
}
TYPED_TEST(FileContract, AllocationIsZeroReadableAndNeverShrinks) {
    auto file = this->create("hi");
    file.allocate(Count::kibibytes(128));
    EXPECT_EQ(file.length(), Count::kibibytes(128));
    EXPECT_EQ(file.read(Offset::at(65530), Count::bytes(9)), b::Bytes(9, 0));
    EXPECT_THROW(file.allocate(Count::bytes(1)), f::InvalidFileUse);
}
TYPED_TEST(FileContract, ReadOnlyOpenRefusesMutationsAndProtectedFileCanBeRemoved) {
    auto file = this->create();
    const auto id = file.physical();
    file.make_read_only();
    auto reader =
        this->folder.open(name("data"), {f::FileAccess::read_only, f::LinkPolicy::no_follow});
    EXPECT_EQ(reader.physical(), id);
    EXPECT_THROW(reader.append({}), f::InvalidFileUse);
    EXPECT_THROW(reader.write_at(Offset::zero(), {}), f::InvalidFileUse);
    EXPECT_EQ(this->folder.remove(name("data")), f::Removal::removed);
    EXPECT_EQ(this->folder.remove(name("data")), f::Removal::absent);
}
TYPED_TEST(FileContract, ExistingNameIsNeverReplacedAndFailedPreparationCleansUp) {
    auto file = this->create("winner");
    EXPECT_EQ(
        this->folder.create(name("data"), [](auto &other) { other.append(b::view_of("loser")); }),
        f::Creation::name_taken);
    EXPECT_EQ(this->folder.open(name("data")).physical(), file.physical());
    EXPECT_TRUE(this->folder.leftovers().empty());
    try {
        this->folder.create(name("bad"), [](auto &other) {
            other.append(b::view_of("unfinished"));
            throw std::runtime_error("prepare");
        });
        FAIL();
    } catch (const f::CreationFailed &error) {
        EXPECT_TRUE(error.cleanup_failures().empty());
        EXPECT_EQ(error.observation().final_name.presence, f::EntryPresence::absent);
        EXPECT_THROW(std::rethrow_exception(error.primary()), std::runtime_error);
    }
    EXPECT_THROW(this->folder.open(name("bad")), f::NotFound);
    EXPECT_TRUE(this->folder.leftovers().empty());
}
TYPED_TEST(FileContract, CompetingCreatorsPublishExactlyOneCompleteFile) {
    std::barrier start(3);
    std::atomic<int> successes = 0;
    auto create = [&](const char *value) {
        start.arrive_and_wait();
        if (this->folder.create(name("race"), [&](auto &file) {
                file.append(b::view_of(value));
            }) == f::Creation::created) {
            ++successes;
        }
    };
    std::thread first(create, "first"), second(create, "second");
    start.arrive_and_wait();
    first.join();
    second.join();
    EXPECT_EQ(successes, 1);
    const auto result = this->folder.open(name("race")).read(Offset::zero(), Count::bytes(10));
    EXPECT_TRUE(result == bytes("first") || result == bytes("second"));
    EXPECT_TRUE(this->folder.leftovers().empty());
}
TYPED_TEST(FileContract, SharedExclusiveAndMovedLockOwnership) {
    using Lock = typename decltype(this->folder)::lock;
    typename Lock::name_type key(this->folder, name("lock"));
    Lock owner(key);
    EXPECT_THROW(Lock{key}, f::LockBusy);
    EXPECT_THROW((Lock{key, f::LockHold::shared}), f::LockBusy);
    Lock moved(std::move(owner));
    EXPECT_EQ(owner.status(), f::LockStatus::released);
    EXPECT_EQ(moved.hold(), f::LockHold::alone);
    moved.make_shared();
    Lock peer(key, f::LockHold::shared);
    EXPECT_THROW(Lock{key}, f::LockBusy);
    moved.release();
    peer.release();
    Lock alone(key);
    EXPECT_EQ(alone.hold(), f::LockHold::alone);
    EXPECT_EQ(this->folder.open(name("lock")).length(), Count::zero());
}
TYPED_TEST(FileContract, RacingExclusiveLockHasOneWinner) {
    using Lock = typename decltype(this->folder)::lock;
    typename Lock::name_type key(this->folder, name("lock"));
    std::barrier start(3), held(3);
    std::atomic<int> successes = 0, busy = 0;
    auto take = [&] {
        start.arrive_and_wait();
        std::optional<Lock> owner;
        try {
            owner.emplace(key);
            ++successes;
        } catch (const f::LockBusy &) {
            ++busy;
        }
        held.arrive_and_wait();
    };
    std::thread first(take), second(take);
    start.arrive_and_wait();
    held.arrive_and_wait();
    first.join();
    second.join();
    EXPECT_EQ(successes, 1);
    EXPECT_EQ(busy, 1);
}
TEST(Memory, SyncPoisonIsPerOpenAndOnlyStrictCutbackClearsIt) {
    auto file = f::MemoryFile::holding(bytes("abc"));
    auto copy = file;
    file.fail_syncs();
    EXPECT_THROW(file.sync(), f::IoError);
    file.heal();
    EXPECT_THROW(copy.append({}), f::InvalidFileUse);
    EXPECT_THROW(file.write_at(Offset::zero(), {}), f::InvalidFileUse);
    EXPECT_THROW(file.allocate(Count::bytes(3)), f::InvalidFileUse);
    file.truncate(Count::bytes(3));
    EXPECT_THROW(file.sync(), f::InvalidFileUse);
    file.truncate(Count::bytes(99));
    EXPECT_THROW(file.sync(), f::InvalidFileUse);
    EXPECT_EQ(file.read(Offset::zero(), Count::bytes(3)), bytes("abc"));
    file.truncate(Count::bytes(2));
    copy.append(b::view_of("Z"));
    copy.sync();
    EXPECT_EQ(file.durable_bytes(), bytes("abZ"));
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("isolation"));
    folder.create(name("x"), [](auto &) {});
    auto first = folder.open(name("x")), second = folder.open(name("x"));
    first.fail_syncs();
    EXPECT_THROW(first.sync(), f::IoError);
    first.heal();
    EXPECT_NO_THROW(second.sync());
    EXPECT_THROW(first.sync(), f::InvalidFileUse);
}
TEST(Memory, PartialWritesAndCrashAlternativesAreOwnedAndNotAtomic) {
    auto file = f::MemoryFile::holding(bytes("abcd"));
    file.fail_writes_after(Count::bytes(2));
    EXPECT_THROW(file.write_at(Offset::zero(), b::view_of("WXYZ")), f::IoError);
    EXPECT_EQ(file.bytes(), bytes("WXcd"));
    EXPECT_THROW(file.durable_bytes(), f::InvalidInspection);
    auto state = file.crash_state();
    const auto event = file.trace().back().id;
    f::CrashSelection selection;
    selection.choose_bytes(event, {Offset::at(1), Count::bytes(1)}, f::Persistence::after);
    auto image = state.materialize(selection);
    EXPECT_EQ(b::Bytes(image.bytes(file.physical()).begin(), image.bytes(file.physical()).end()),
              bytes("aXcd"));
    file.heal();
    file.sync();
    f::CrashSelection impossible;
    impossible.choose_bytes(event, {Offset::zero(), Count::bytes(1)}, f::Persistence::before);
    EXPECT_THROW(file.crash_state().materialize(impossible), f::InvalidCrashChoice);
    EXPECT_EQ(b::Bytes(image.bytes(file.physical()).begin(), image.bytes(file.physical()).end()),
              bytes("aXcd"));
}
TEST(Memory, AppendFaultAllocationAndMetadataFailures) {
    auto file = f::MemoryFile::holding(bytes("ab"));
    file.fail_appends_beyond(Count::bytes(4));
    EXPECT_THROW(file.append(b::view_of("cdef")), f::IoError);
    EXPECT_EQ(file.bytes(), bytes("abcd"));
    file.heal();
    file.fail_allocations();
    EXPECT_THROW(file.allocate(Count::bytes(10)), f::IoError);
    EXPECT_EQ(file.length(), Count::bytes(4));
    file.heal();
    file.fail_make_read_only();
    EXPECT_THROW(file.make_read_only(), f::IoError);
    file.heal();
    file.append(b::view_of("e"));
}
TEST(Memory, PrimaryAndCleanupErrorsRetainRecognizableLeftover) {
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("failure"));
    folder.fail_naming();
    folder.faults().fail_always(f::IoFault::remove,
                                std::make_error_code(std::errc::permission_denied));
    try {
        folder.create(name("target"), [](auto &file) { file.append(b::view_of("prepared")); });
        FAIL();
    } catch (const f::CreationFailed &error) {
        EXPECT_EQ(error.cleanup_failures().size(), 1);
        EXPECT_EQ(error.observation().temporary.presence, f::EntryPresence::present);
        EXPECT_EQ(error.observation().final_name.presence, f::EntryPresence::absent);
        EXPECT_TRUE(error.observation().attempted_identity.has_value());
    }
    EXPECT_TRUE(folder.entries().empty());
    auto leftovers = folder.leftovers();
    ASSERT_EQ(leftovers.size(), 1);
    EXPECT_EQ(leftovers[0].made_for, name("target"));
    folder.heal();
    EXPECT_EQ(folder.remove(leftovers[0].temporary), f::Removal::removed);
}
TEST(Memory, PostPublicationFailureRemovesOnlyOwnFinalName) {
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("post"));
    folder.faults().fail_on(f::IoFault::sync_folder, f::FailureOrdinal::at(1),
                            std::make_error_code(std::errc::io_error));
    try {
        folder.create(name("target"), [](auto &) {});
        FAIL();
    } catch (const f::CreationFailed &error) {
        EXPECT_EQ(error.observation().final_name.presence, f::EntryPresence::absent);
        EXPECT_EQ(error.observation().final_name.durability, f::EntryDurability::confirmed);
    }
    EXPECT_TRUE(folder.durable_entries().empty());
}
TEST(Memory, NamespaceAndDirectoryDurabilityAndRepair) {
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("a/b/c"));
    EXPECT_EQ(folders.durable_folders().size(), 3);
    folder.create(name("file"), [](auto &file) { file.append(b::view_of("abc")); });
    EXPECT_EQ(folder.durable_entries().size(), 1);
    auto image = folders.crash_state().materialize({});
    EXPECT_EQ(image.entries(f::FolderPath::from_native("/a/b/c")).size(), 1);
    folder.remove(name("file"));
    EXPECT_EQ(folder.durable_entries().size(), 1);
    folder.sync();
    EXPECT_TRUE(folder.durable_entries().empty());
    folders.fail_syncs();
    EXPECT_THROW(folders.make(f::FolderPath::from_native("a/b/c")), f::IoError);
    folders.heal();
    EXPECT_NO_THROW(folders.make(f::FolderPath::from_native("a/b/c")));
}
TEST(Memory, AliasLocksAndFailedDowngradeInvalidatesOwner) {
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("locks"));
    f::MemoryLock::name_type first(folder, name("first"));
    f::MemoryLock owner(first);
    folder.add_name(name("first"), name("alias"));
    f::MemoryLock::name_type alias(folder, name("alias"));
    EXPECT_THROW(f::MemoryLock{alias}, f::LockBusy);
    EXPECT_TRUE(folder.names_of(name("alias")).has_other_names());
    folder.faults().fail_always(f::IoFault::downgrade_lock,
                                std::make_error_code(std::errc::io_error));
    EXPECT_THROW(owner.make_shared(), f::IoError);
    EXPECT_EQ(owner.status(), f::LockStatus::invalidated);
    EXPECT_THROW(owner.hold(), f::InvalidLockUse);
    folder.heal();
    EXPECT_NO_THROW(f::MemoryLock{alias});
}
TEST(Names, ExactTemporaryRecognitionAndValidation) {
    EXPECT_THROW(name(""), f::InvalidName);
    EXPECT_THROW(name(".."), f::InvalidName);
    EXPECT_THROW(name("a/b"), f::InvalidName);
    EXPECT_THROW(f::FileName::from_native(std::string("a\0b", 3)), f::InvalidName);
    auto temporary = f::detail::NameAccess::create(name("target"), b::Uuid{});
    EXPECT_THROW(f::FileName::from_native(temporary.native()), f::InvalidName);
    EXPECT_EQ(f::detail::staging_target(temporary.native()), std::filesystem::path("target"));
    EXPECT_NO_THROW(name(".gyldan-tmp-v1-not-actually-temporary"));
}
TEST(Sources, RealAndFixedIdentityAndEntropy) {
    EXPECT_EQ(f::SystemBoot::current(), f::SystemBoot::current());
    EXPECT_FALSE(f::SystemBoot::current().is_none());
    EXPECT_EQ(f::SystemProcess::current(), f::SystemProcess::current());
    f::SystemUuidSource source;
    std::set<b::Uuid> values;
    for (int i = 0; i < 100; ++i) {
        auto uuid = source.next();
        EXPECT_EQ(uuid.bytes()[6] & 0xf0, 0x40);
        EXPECT_EQ(uuid.bytes()[8] & 0xc0, 0x80);
        values.insert(uuid);
    }
    EXPECT_EQ(values.size(), 100);
    f::FixedBoot boot(f::BootIdentity::none());
    boot.fail();
    EXPECT_THROW(boot.current(), f::IoError);
    boot.heal();
    EXPECT_TRUE(boot.current().is_none());
    auto process = f::FixedProcess::identified_by(b::Uuid{});
    auto before = process.current();
    process.simulate_fork();
    EXPECT_NE(process.current(), before);
    EXPECT_THROW(f::BootIdentity::from_bytes(b::Bytes(65, 0)), f::InvalidBootIdentity);
}
static_assert(f::File<f::MemoryFile> && f::File<f::DiskFile>);
static_assert(f::Folders<f::MemoryFolders> && f::Folders<f::DiskFolders>);
static_assert(!std::copy_constructible<f::DiskFile> && std::copy_constructible<f::MemoryFile>);

class Native : public FileContract<DiskWorld> {};
struct Observer {
    std::vector<f::ByteRange> ranges;
    void made_durable(Offset from, Count count) noexcept {
        ranges.push_back({from, count});
    }
};
TEST_F(Native, FixedAlignedMappingsRetainBackingAndRejectResizingAliases) {
    auto file = create();
    file.allocate(Count::kibibytes(128));
    auto alias = folder.open(name("data"));
    auto map = f::Mapping::map(file, b::Alignment::bytes(1048576), f::MappingAccess::read_write);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(map.base()) % 1048576, 0);
    EXPECT_EQ(map.length(), Count::kibibytes(128));
    EXPECT_THROW(alias.append(b::view_of("growth")), f::InvalidFileUse);
    EXPECT_THROW(alias.truncate(Count::bytes(1)), f::InvalidFileUse);
    EXPECT_THROW(alias.allocate(Count::kibibytes(256)), f::InvalidFileUse);
    auto readonly = f::Mapping::map(alias, b::Alignment::bytes(65536), f::MappingAccess::read_only);
    map.base()[10] = std::byte{0x42};
    EXPECT_EQ(readonly.base()[10], std::byte{0x42});
    Observer observer;
    observer.ranges.reserve(8);
    auto registration = map.report_durable_to(observer);
    EXPECT_THROW((void)map.report_durable_to(observer), f::InvalidMappingUse);
    auto moved = std::move(map);
    moved.make_durable(Offset::at(10), Count::bytes(1));
    ASSERT_EQ(observer.ranges.size(), 1);
    EXPECT_EQ(observer.ranges[0].from, Offset::at(10));
    EXPECT_EQ(observer.ranges[0].count, Count::bytes(1));
    EXPECT_EQ(alias.read(Offset::at(10), Count::bytes(1)), b::Bytes{0x42});
    EXPECT_THROW(moved.make_durable(Offset::at(131072), Count::bytes(1)), f::InvalidMappingUse);
    registration.reset();
    moved.make_durable(Offset::at(131072), Count::zero());
    EXPECT_EQ(observer.ranges.size(), 1);
    moved.make_read_only();
    EXPECT_EQ(moved.access(), f::MappingAccess::read_only);
}
TEST_F(Native, MappingOutlivesFileObjectAndObserverTokenOutlivesMapping) {
    Observer observer;
    observer.ranges.reserve(4);
    std::optional<f::ObserverRegistration> token;
    std::optional<f::Mapping> mapping;
    {
        auto file = create();
        file.allocate(Count::kibibytes(64));
        mapping.emplace(
            f::Mapping::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_write));
    }
    token.emplace(mapping->report_durable_to(observer));
    mapping->base()[20] = std::byte{0x73};
    mapping->make_durable();
    mapping.reset();
    EXPECT_FALSE(token->active());
    token.reset();
    EXPECT_EQ(folder.open(name("data")).read(Offset::at(20), Count::bytes(1)), b::Bytes{0x73});
}
TEST_F(Native, MappingValidationAndLazyReservation) {
    auto file = create();
    EXPECT_THROW(f::Mapping::map(file, b::Alignment::bytes(1), f::MappingAccess::read_write),
                 f::BadMappingLength);
    file.allocate(Count::kibibytes(64));
    EXPECT_THROW(f::Mapping::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_only,
                                 f::AddressLimit::below(reinterpret_cast<void *>(1))),
                 f::MappingOutOfRange);
    auto memory = f::Reservation::reserve(Count::kibibytes(256));
    EXPECT_EQ(memory.base()[0], std::byte{});
    EXPECT_EQ(memory.base()[262143], std::byte{});
    memory.base()[12345] = std::byte{0x55};
    EXPECT_EQ(memory.base()[12345], std::byte{0x55});
}
TEST_F(Native, ConcurrentMappingSyncSerializesObserverCallbacks) {
    auto file = create();
    file.allocate(Count::kibibytes(64));
    auto map = f::Mapping::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_write);
    Observer observer;
    observer.ranges.reserve(8);
    auto token = map.report_durable_to(observer);
    std::thread first([&] { map.make_durable(Offset::zero(), Count::bytes(32)); });
    std::thread second([&] { map.make_durable(Offset::at(32), Count::bytes(32)); });
    first.join();
    second.join();
    EXPECT_EQ(observer.ranges.size(), 2);
}
TEST_F(Native, HardLinksSharePhysicalIdentityAndLockOwnership) {
    auto file = create();
    std::filesystem::create_hard_link(root / "data", root / "alias");
    EXPECT_EQ(folder.physical(name("alias")), file.physical());
    EXPECT_TRUE(file.names().has_other_names());
    f::DiskLock::name_type first(folder, name("data")), alias(folder, name("alias"));
    f::DiskLock owner(first);
    EXPECT_THROW(f::DiskLock{alias}, f::LockBusy);
    {
        auto unrelated = folder.open(name("data"));
    }
    EXPECT_THROW(f::DiskLock{alias}, f::LockBusy);
}

struct ScriptedNative : f::detail::NativeOperations {
    static inline f::FaultSchedule faults;
    static inline std::atomic<int> page_flushes = 0, file_flushes = 0;
    static f::SyncReport sync_file(const file_handle &handle) {
        ++file_flushes;
        auto decision = faults.next(f::IoFault::sync_file);
        if (decision.code) {
            throw f::IoError(f::IoFault::sync_file, decision.code, f::IoSubject::file("scripted"));
        }
        return f::detail::NativeOperations::sync_file(handle);
    }
    static void flush(const region_handle &region, Offset from, Count count) {
        ++page_flushes;
        auto decision = faults.next(f::IoFault::sync_mapping);
        if (decision.code) {
            throw f::IoError(f::IoFault::sync_mapping, decision.code,
                             f::IoSubject::file("scripted"));
        }
        f::detail::NativeOperations::flush(region, from, count);
    }
};
TEST_F(Native, PageFlushFailurePoisonsMappingWithoutNotifyingObserver) {
    using Map = f::BasicMapping<ScriptedNative>;
    f::BasicFolders<ScriptedNative> scripted;
    auto directory = scripted.open(f::FolderPath::from_native(root));
    directory.create(name("mapped"), [](auto &file) { file.allocate(Count::kibibytes(64)); });
    auto file = directory.open(name("mapped"));
    auto map = Map::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_write);
    Observer observer;
    observer.ranges.reserve(8);
    auto token = map.report_durable_to(observer);
    ScriptedNative::faults.fail_on(f::IoFault::sync_mapping, f::FailureOrdinal::at(1),
                                   std::make_error_code(std::errc::io_error));
    try {
        map.make_durable();
        FAIL();
    } catch (const f::IoError &error) {
        EXPECT_EQ(error.fault(), f::IoFault::sync_mapping);
        EXPECT_EQ(error.code(), std::errc::io_error);
        ASSERT_TRUE(error.subject().path());
        EXPECT_EQ(error.subject().path()->get().filename(), std::filesystem::path("mapped"));
    }
    ScriptedNative::faults.heal();
    const auto calls = ScriptedNative::page_flushes.load();
    EXPECT_THROW(map.make_durable(), f::InvalidMappingUse);
    EXPECT_EQ(ScriptedNative::page_flushes.load(), calls);
    EXPECT_TRUE(observer.ranges.empty());
    EXPECT_NO_THROW(file.sync());
}
TEST_F(Native, FileBarrierFailurePoisonsQueuedMappingAndRetainedFile) {
    using Map = f::BasicMapping<ScriptedNative>;
    f::BasicFolders<ScriptedNative> scripted;
    auto directory = scripted.open(f::FolderPath::from_native(root));
    directory.create(name("mapped"), [](auto &file) { file.allocate(Count::kibibytes(64)); });
    auto file = directory.open(name("mapped"));
    auto map = Map::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_write);
    auto peer = Map::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_write);
    ScriptedNative::faults.fail_on(f::IoFault::sync_file, f::FailureOrdinal::at(1),
                                   std::make_error_code(std::errc::io_error));
    EXPECT_THROW(map.make_durable(), f::IoError);
    ScriptedNative::faults.heal();
    const auto calls = ScriptedNative::file_flushes.load();
    EXPECT_THROW(peer.make_durable(), f::InvalidMappingUse);
    EXPECT_THROW(file.sync(), f::InvalidFileUse);
    EXPECT_EQ(ScriptedNative::file_flushes.load(), calls);
}
TEST(Sources, ScriptedEntropyFailsWithoutConsumingValue) {
    const auto expected = b::Uuid::parse("12345678-1234-4234-8234-123456789abc");
    f::ScriptedUuidSource source({expected});
    source.faults().fail_on(f::IoFault::entropy, f::FailureOrdinal::at(1),
                            std::make_error_code(std::errc::io_error));
    EXPECT_THROW(source.next(), f::IoError);
    EXPECT_EQ(source.next(), expected);
    EXPECT_THROW(source.next(), f::IoError);
}

TEST(Memory, CrashChoicesRejectUnknownOutOfRangeAndContradictoryEffects) {
    auto file = f::MemoryFile::holding(bytes("abcd"));
    file.write_at(Offset::at(1), b::view_of("XY"));
    auto state = file.crash_state();
    const auto id = file.trace().back().id;
    f::CrashSelection outside;
    outside.choose_bytes(id, {Offset::zero(), Count::bytes(1)}, f::Persistence::after);
    EXPECT_THROW(state.materialize(outside), f::InvalidCrashChoice);
    f::CrashSelection conflicting;
    conflicting.choose_bytes(id, {Offset::at(1), Count::bytes(1)}, f::Persistence::before);
    conflicting.choose_bytes(id, {Offset::at(1), Count::bytes(1)}, f::Persistence::after);
    EXPECT_THROW(state.materialize(conflicting), f::InvalidCrashChoice);
    f::CrashSelection unknown;
    unknown.choose_length(f::IoEventId::at(9999), f::Persistence::after);
    EXPECT_THROW(state.materialize(unknown), f::InvalidCrashChoice);
}
