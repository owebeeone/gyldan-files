#include "native_link_fixture.h"
#include "native_link_fixture.h"
#include <atomic>
#include <barrier>
#include <fstream>
#include <functional>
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

    static void make_temporary(Folders::folder &folder, const std::filesystem::path &,
                               const f::FileName &target, std::string_view value) {
        folder.fail_naming();
        folder.faults().fail_always(f::IoFault::remove, std::make_error_code(std::errc::io_error));
        try {
            folder.create(target, [&](auto &file) { file.append(b::view_of(value)); });
        } catch (const f::CreationFailed &) {
            folder.heal();
            return;
        }
        folder.heal();
        throw std::runtime_error("expected interrupted creation");
    }

    static void add_alias(Folders::folder &folder, const std::filesystem::path &,
                          const f::TemporaryName &temporary, const f::FileName &target) {
        folder.add_name(temporary, target);
    }

    static auto setup(Folders &folders, const std::filesystem::path &path) {
        return folders.make(f::FolderPath::from_native(path));
    }
};

struct DiskWorld {
    using Folders = f::DiskFolders;

    static void make_temporary(Folders::folder &, const std::filesystem::path &root,
                               const f::FileName &target, std::string_view value) {
        const auto temporary = f::detail::NameAccess::create(target, f::SystemUuidSource{}.next());
        std::ofstream stream(root / temporary.native(), std::ios::binary);
        stream.exceptions(std::ios::failbit | std::ios::badbit);
        stream.write(value.data(), static_cast<std::streamsize>(value.size()));
    }

    static void add_alias(Folders::folder &, const std::filesystem::path &root,
                          const f::TemporaryName &temporary, const f::FileName &target) {
        std::filesystem::create_hard_link(root / temporary.native(), root / target.native());
    }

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

TYPED_TEST(FileContract, ExplicitFilePinRetainsCheckedModeAndPhysicalBacking) {
    using File = typename std::remove_reference_t<decltype(this->folder)>::file;
    std::optional<File> pinned;
    std::optional<f::PhysicalFile> expected;
    {
        auto file = this->create("pinned");
        expected = file.physical();
        pinned.emplace(file.pin());
        auto moved = std::move(file);
        EXPECT_EQ(moved.physical(), expected);
        EXPECT_THROW(file.pin(), f::InvalidFileUse);
    }
    ASSERT_TRUE(pinned);
    EXPECT_EQ(pinned->physical(), expected);
    EXPECT_EQ(pinned->read(Offset::zero(), Count::bytes(6)), bytes("pinned"));
    pinned->write_at(Offset::zero(), b::view_of("P"));
    auto readonly = this->folder.open(name("data"), {f::FileAccess::read_only});
    auto retained_readonly = readonly.pin();
    EXPECT_THROW(retained_readonly.append(b::view_of("no")), f::InvalidFileUse);
    EXPECT_EQ(retained_readonly.read(Offset::zero(), Count::bytes(6)), bytes("Pinned"));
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
    auto reader = this->folder.open(name("data"), {f::FileAccess::read_only});
    EXPECT_EQ(reader.physical(), id);
    EXPECT_THROW(reader.append({}), f::InvalidFileUse);
    EXPECT_THROW(reader.write_at(Offset::zero(), {}), f::InvalidFileUse);
    EXPECT_EQ(this->folder.remove(name("data")), f::Removal::removed);
    EXPECT_EQ(this->folder.remove(name("data")), f::Removal::absent);
}

TYPED_TEST(FileContract, AtomicReplacementPreservesOldBackingAndRefusesWrongTarget) {
    this->folder.create(name("data"), [](auto &file) {
        file.append(b::view_of("old"));
        file.make_read_only();
    });
    auto old = this->folder.open(name("data"), {f::FileAccess::read_only});
    const auto old_id = old.physical();
    const auto result = this->folder.replace(name("data"), old_id, [](auto &candidate) {
        candidate.append(b::view_of("new"));
        candidate.make_read_only();
    });
    ASSERT_EQ(result.outcome, f::Replacement::replaced);
    ASSERT_TRUE(result.installed);
    EXPECT_NE(*result.installed, old_id);
    EXPECT_EQ(this->folder.physical(name("data")), result.installed);
    EXPECT_EQ(old.read(Offset::zero(), Count::bytes(3)), bytes("old"));
    EXPECT_EQ(this->folder.open(name("data"), {f::FileAccess::read_only})
                  .read(Offset::zero(), Count::bytes(3)),
              bytes("new"));
    bool invoked = false;
    EXPECT_EQ(this->folder.replace(name("data"), old_id, [&](auto &) { invoked = true; }).outcome,
              f::Replacement::changed);
    EXPECT_EQ(this->folder.replace(name("absent"), old_id, [&](auto &) { invoked = true; }).outcome,
              f::Replacement::missing);
    EXPECT_FALSE(invoked);
    EXPECT_TRUE(this->folder.leftovers().empty());
}

TYPED_TEST(FileContract, TemporaryFileUnlinksOnlyItsOwnNameAndReturnsAMovedFile) {
    auto original = this->create("unchanged target");
    const auto expected = original.physical();
    auto retained = this->folder.with_temporary_file(name("data"), [](auto &candidate) {
        candidate.append(b::view_of("private bytes"));
        return std::move(candidate);
    });
    EXPECT_NE(retained.physical(), expected);
    EXPECT_EQ(retained.names(), f::NameCount::none());
    EXPECT_EQ(retained.read(Offset::zero(), Count::bytes(13)), bytes("private bytes"));
    retained.write_at(Offset::zero(), b::view_of("P"));
    EXPECT_EQ(this->folder.physical(name("data")), expected);
    EXPECT_EQ(original.read(Offset::zero(), Count::bytes(16)), bytes("unchanged target"));
    EXPECT_TRUE(this->folder.leftovers().empty());
    EXPECT_EQ(this->folder.entries(), std::vector{name("data")});
    bool invoked = false;
    this->folder.with_temporary_file(name("absent-target"), [&](auto &candidate) {
        invoked = true;
        candidate.append(b::view_of("discarded"));
    });
    EXPECT_TRUE(invoked);
    EXPECT_TRUE(this->folder.leftovers().empty());
    EXPECT_EQ(this->folder.entries(), std::vector{name("data")});
}

TYPED_TEST(FileContract, TemporaryCallbackFailurePreservesCauseAndUnlinksRetainedBacking) {
    using File = typename std::remove_reference_t<decltype(this->folder)>::file;
    std::optional<File> retained;
    const std::function<void()> interrupt = [] {
        throw std::runtime_error("exact temporary callback refusal");
    };
    try {
        this->folder.with_temporary_file(name("unused"), [&](auto &candidate) {
            candidate.append(b::view_of("retained after failure"));
            retained.emplace(std::move(candidate));
            interrupt();
        });
        FAIL();
    } catch (const f::TemporaryFileFailed &error) {
        try {
            std::rethrow_exception(error.primary());
        } catch (const std::runtime_error &cause) {
            EXPECT_STREQ(cause.what(), "exact temporary callback refusal");
        }
        EXPECT_TRUE(error.cleanup_failures().empty());
        EXPECT_EQ(error.observation().temporary.presence, f::EntryPresence::absent);
        EXPECT_EQ(error.observation().temporary.durability, f::EntryDurability::unknown);
        ASSERT_TRUE(retained);
        EXPECT_EQ(error.observation().attempted_identity, retained->physical());
    }
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->names(), f::NameCount::none());
    EXPECT_EQ(retained->read(Offset::zero(), Count::bytes(22)), bytes("retained after failure"));
    EXPECT_TRUE(this->folder.entries().empty());
    EXPECT_TRUE(this->folder.leftovers().empty());
}

TYPED_TEST(FileContract, ReplacementRechecksIdentityAfterPreparationAndKeepsForeignTarget) {
    this->folder.create(name("data"), [](auto &file) { file.append(b::view_of("old")); });
    const auto expected = this->folder.physical(name("data"));
    std::optional<f::PhysicalFile> foreign;
    const auto result = this->folder.replace(name("data"), expected, [&](auto &candidate) {
        candidate.append(b::view_of("candidate"));
        this->folder.remove(name("data"));
        this->folder.create(name("data"), [](auto &file) { file.append(b::view_of("foreign")); });
        foreign = this->folder.physical(name("data"));
    });
    EXPECT_EQ(result.outcome, f::Replacement::changed);
    EXPECT_FALSE(result.installed);
    EXPECT_EQ(this->folder.physical(name("data")), foreign);
    EXPECT_EQ(this->folder.open(name("data")).read(Offset::zero(), Count::bytes(7)),
              bytes("foreign"));
    EXPECT_TRUE(this->folder.leftovers().empty());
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

TYPED_TEST(FileContract, IndependentRegionsAndReadOnlyOpenUseTheSameLockFile) {
    using Lock = typename decltype(this->folder)::lock;
    const auto filename = name("existing-lock");
    typename Lock::name_type key(this->folder, filename);
    const f::LockOptions reader_options{.hold = f::LockHold::shared, .offset = Offset::at(1),
                                         .access = f::FileAccess::read_only};
    const f::LockOptions format_options{.offset = Offset::at(1)};
    EXPECT_THROW((Lock{key, reader_options}), f::NotFound);
    EXPECT_TRUE(this->folder.entries().empty());
    {
        Lock writer(key);
        Lock reader(key, reader_options);
        Lock peer(key, reader_options);
        EXPECT_EQ(reader.hold(), f::LockHold::shared);
        EXPECT_EQ(peer.hold(), f::LockHold::shared);
        EXPECT_THROW((Lock{key, format_options}), f::LockBusy);
        writer.make_shared();
        EXPECT_THROW(Lock{key}, f::LockBusy);
        writer.release();
        EXPECT_NO_THROW(Lock{key});
        reader.release();
        EXPECT_THROW((Lock{key, format_options}), f::LockBusy);
    }
    {
        Lock format(key, format_options);
        EXPECT_THROW((Lock{key, reader_options}), f::LockBusy);
    }
    this->folder.open(filename).make_read_only();
    EXPECT_EQ((Lock{key, reader_options}).hold(), f::LockHold::shared);
    EXPECT_EQ(this->folder.entries().size(), 1U);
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

TYPED_TEST(FileContract, RecognizedTemporaryEntriesHaveReadOnlyInspection) {
    TypeParam::make_temporary(this->folder, this->root, name("pending"), "header-and-body");
    auto leftovers = this->folder.leftovers();
    ASSERT_EQ(leftovers.size(), 1);
    const auto &temporary = leftovers.front().temporary;
    auto file = this->folder.open(temporary);
    EXPECT_EQ(file.read(Offset::zero(), Count::bytes(6)), bytes("header"));
    EXPECT_EQ(this->folder.physical(temporary), file.physical());
    EXPECT_TRUE(file.names().is_one());
    EXPECT_THROW(file.append({}), f::InvalidFileUse);
    EXPECT_THROW(file.write_at(Offset::zero(), {}), f::InvalidFileUse);
    EXPECT_THROW(file.sync(), f::InvalidFileUse);
    EXPECT_THROW(file.truncate(Count::zero()), f::InvalidFileUse);
    EXPECT_THROW(file.allocate(Count::bytes(32)), f::InvalidFileUse);
    EXPECT_THROW(file.make_read_only(), f::InvalidFileUse);
    EXPECT_EQ(file.read(Offset::zero(), Count::bytes(64)), bytes("header-and-body"));
    EXPECT_THROW(f::FileName::from_native(temporary.native()), f::InvalidName);
    EXPECT_THROW(this->folder.open(name("pending")), f::NotFound);
    EXPECT_TRUE(this->folder.entries().empty());
    EXPECT_EQ(this->folder.remove(temporary), f::Removal::removed);
    EXPECT_THROW(this->folder.open(temporary), f::NotFound);
    EXPECT_THROW(this->folder.physical(temporary), f::NotFound);
    EXPECT_EQ(file.read(Offset::zero(), Count::bytes(6)), bytes("header"));
}

TYPED_TEST(FileContract, TemporaryIdentityDistinguishesAliasesFromUnrelatedAttempts) {
    TypeParam::make_temporary(this->folder, this->root, name("published"), "owned");
    auto initial = this->folder.leftovers();
    ASSERT_EQ(initial.size(), 1);
    const auto temporary = initial.front().temporary;
    TypeParam::add_alias(this->folder, this->root, temporary, name("published"));
    const auto real = this->folder.physical(name("published"));
    EXPECT_EQ(this->folder.physical(temporary), real);
    EXPECT_TRUE(this->folder.open(temporary).names().has_other_names());
    TypeParam::make_temporary(this->folder, this->root, name("published"), "other");
    auto all = this->folder.leftovers();
    ASSERT_EQ(all.size(), 2);
    const auto found = std::find_if(all.begin(), all.end(), [&](const auto &entry) {
        return entry.temporary.native() != temporary.native();
    });
    ASSERT_NE(found, all.end());
    EXPECT_EQ(found->made_for, name("published"));
    EXPECT_NE(this->folder.physical(found->temporary), real);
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

TEST(Memory, ExplicitPinsShareSyncPoisonWithoutPoisoningFreshOpens) {
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("pin-poison"));
    folder.create(name("data"), [](auto &file) { file.append(b::view_of("value")); });
    auto file = folder.open(name("data"));
    auto pinned = file.pin();
    file.fail_syncs();
    EXPECT_THROW(file.sync(), f::IoError);
    file.heal();
    EXPECT_THROW(pinned.append(b::view_of("x")), f::InvalidFileUse);
    EXPECT_THROW(pinned.sync(), f::InvalidFileUse);
    EXPECT_EQ(pinned.read(Offset::zero(), Count::bytes(5)), bytes("value"));
    auto fresh = folder.open(name("data"));
    EXPECT_NO_THROW(fresh.sync());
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

TEST(Memory, ReplacementFailureRetainsPrimaryGuardAndOwnedCleanupFacts) {
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("/replacement/failure"));
    folder.create(name("target"), [](auto &file) {
        file.append(b::view_of("old"));
        file.make_read_only();
    });
    const auto prior = folder.physical(name("target"));
    folder.faults().fail_on(f::IoFault::replace_name, f::FailureOrdinal::at(1),
                            std::make_error_code(std::errc::io_error));
    folder.faults().fail_always(f::IoFault::remove,
                                std::make_error_code(std::errc::permission_denied));
    try {
        folder.replace(name("target"), prior, [](auto &file) { file.append(b::view_of("new")); });
        FAIL();
    } catch (const f::ReplacementFailed &error) {
        try {
            std::rethrow_exception(error.primary());
        } catch (const f::IoError &primary) {
            EXPECT_EQ(primary.fault(), f::IoFault::replace_name);
        }
        ASSERT_EQ(error.cleanup_failures().size(), 1U);
        EXPECT_EQ(error.cleanup_failures().front().fault(), f::IoFault::remove);
        EXPECT_EQ(error.observation().final_name.observed_identity, prior);
        EXPECT_EQ(error.observation().temporary.presence, f::EntryPresence::present);
        EXPECT_EQ(error.observation().temporary.observed_identity,
                  error.observation().attempted_identity);
    }
    EXPECT_EQ(folder.physical(name("target")), prior);
    EXPECT_THROW(folder.open(name("target")),
                 f::IoError); // old node's read-only guard was untouched
    folder.heal();
    ASSERT_EQ(folder.leftovers().size(), 1U);
    folder.remove(folder.leftovers().front().temporary);
}

TEST(Memory, ReplacementPreparationAndCandidateSyncNeverChangeTarget) {
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("/replacement/preparation"));
    folder.create(name("target"), [](auto &file) { file.append(b::view_of("old")); });
    const auto prior = folder.physical(name("target"));
    const auto exact = std::make_exception_ptr(std::runtime_error("preparation refused"));
    try {
        folder.replace(name("target"), prior, [&](auto &) { std::rethrow_exception(exact); });
        FAIL();
    } catch (const f::ReplacementFailed &error) {
        try {
            std::rethrow_exception(error.primary());
        } catch (const std::runtime_error &primary) {
            EXPECT_STREQ(primary.what(), "preparation refused");
        }
        EXPECT_TRUE(error.cleanup_failures().empty());
        EXPECT_EQ(error.observation().temporary.presence, f::EntryPresence::absent);
        EXPECT_EQ(error.observation().temporary.durability, f::EntryDurability::confirmed);
    }
    try {
        folder.replace(name("target"), prior, [](auto &candidate) {
            candidate.append(b::view_of("new"));
            candidate.faults().fail_on(f::IoFault::sync_file, f::FailureOrdinal::at(1),
                                       std::make_error_code(std::errc::io_error));
        });
        FAIL();
    } catch (const f::ReplacementFailed &error) {
        try {
            std::rethrow_exception(error.primary());
        } catch (const f::IoError &primary) {
            EXPECT_EQ(primary.fault(), f::IoFault::sync_file);
        }
        EXPECT_EQ(error.observation().final_name.observed_identity, prior);
    }
    EXPECT_EQ(folder.physical(name("target")), prior);
    EXPECT_TRUE(folder.leftovers().empty());
}

TEST(Memory, TemporaryUnlinkFailureRetainsPrimaryCleanupAndPhysicalLeftover) {
    f::MemoryFolders folders;
    auto folder = folders.make(f::FolderPath::from_native("/temporary/cleanup"));
    folder.create(name("target"), [](auto &file) { file.append(b::view_of("unchanged")); });
    const auto expected = folder.physical(name("target"));
    folder.faults().fail_on(f::IoFault::remove, f::FailureOrdinal::at(1),
                            std::make_error_code(std::errc::permission_denied));
    const std::function<void()> interrupt = [] {
        throw std::runtime_error("exact callback failure");
    };
    try {
        folder.with_temporary_file(name("target"), [&](auto &file) {
            file.append(b::view_of("private"));
            interrupt();
        });
        FAIL();
    } catch (const f::TemporaryFileFailed &error) {
        try {
            std::rethrow_exception(error.primary());
        } catch (const std::runtime_error &primary) {
            EXPECT_STREQ(primary.what(), "exact callback failure");
        }
        ASSERT_EQ(error.cleanup_failures().size(), 1U);
        EXPECT_EQ(error.cleanup_failures().front().fault(), f::IoFault::remove);
        EXPECT_EQ(error.observation().temporary.presence, f::EntryPresence::present);
        EXPECT_EQ(error.observation().temporary.observed_identity,
                  error.observation().attempted_identity);
        const auto leftovers = folder.leftovers();
        ASSERT_EQ(leftovers.size(), 1U);
        EXPECT_EQ(folder.physical(leftovers.front().temporary),
                  error.observation().attempted_identity);
    }
    EXPECT_EQ(folder.physical(name("target")), expected);
    folder.heal();
    for (const auto &leftover : folder.leftovers()) {
        folder.remove(leftover.temporary);
    }
    folder.faults().fail_on(f::IoFault::remove, f::FailureOrdinal::at(1),
                            std::make_error_code(std::errc::io_error));
    try {
        folder.with_temporary_file(name("target"), [](auto &) { return std::make_unique<int>(7); });
        FAIL();
    } catch (const f::TemporaryFileFailed &error) {
        try {
            std::rethrow_exception(error.primary());
        } catch (const f::IoError &primary) {
            EXPECT_EQ(primary.fault(), f::IoFault::remove);
        }
        EXPECT_TRUE(error.cleanup_failures().empty());
        EXPECT_EQ(error.observation().temporary.presence, f::EntryPresence::present);
    }
    EXPECT_EQ(folder.physical(name("target")), expected);
}

TEST(Memory, AtomicReplacementCrashChoicesKeepOldOrNewPhysicalBinding) {
    f::MemoryFolders folders;
    const auto path = f::FolderPath::from_native("/replacement/unknown");
    auto folder = folders.make(path);
    folder.create(name("target"), [](auto &file) { file.append(b::view_of("old")); });
    const auto prior = folder.physical(name("target"));
    std::optional<f::PhysicalFile> installed;
    folder.faults().fail_on(f::IoFault::sync_folder, f::FailureOrdinal::at(1),
                            std::make_error_code(std::errc::io_error));
    try {
        folder.replace(name("target"), prior, [](auto &file) { file.append(b::view_of("new")); });
        FAIL();
    } catch (const f::ReplacementFailed &error) {
        installed = error.observation().attempted_identity;
        EXPECT_EQ(error.observation().final_name.observed_identity, installed);
        EXPECT_EQ(error.observation().final_name.durability, f::EntryDurability::unknown);
    }
    ASSERT_TRUE(installed);
    EXPECT_NE(*installed, prior);
    EXPECT_EQ(folder.physical(name("target")),
              installed); // no rollback/delete of the installed name
    const auto trace = folder.trace();
    const auto effect = std::find_if(trace.begin(), trace.end(), [](const auto &event) {
        return event.kind == f::EffectKind::namespace_replacement;
    });
    ASSERT_NE(effect, trace.end());
    const auto crash = folder.crash_state();
    f::CrashSelection before, after;
    before.choose_entry(effect->id, f::Persistence::before);
    after.choose_entry(effect->id, f::Persistence::after);
    EXPECT_EQ(crash.materialize(before).physical(path, name("target")), prior);
    const auto new_image = crash.materialize(after);
    EXPECT_EQ(new_image.physical(path, name("target")), installed);
    EXPECT_TRUE(std::ranges::equal(new_image.bytes(*installed), b::view_of("new")));
    EXPECT_EQ(crash.materialize({}).physical(path, name("target")), prior);
    folder.heal();
    folder.sync();
    EXPECT_EQ(folder.crash_state().materialize({}).physical(path, name("target")), installed);
    EXPECT_THROW(folder.crash_state().materialize(before), f::InvalidCrashChoice);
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

TEST(Names, LiteralStagingPreservesNativeNamesAndRecognizesLegacyLeftovers) {
    const auto attempt = b::Uuid::parse("00112233-4455-6677-8899-aabbccddeeff");
    for (const auto &target :
         {std::filesystem::path("a-b_% value"),
          std::filesystem::path(std::u8string(u8"na\u00efve-\u65e5\u672c\u8a9e")),
          std::filesystem::path(std::string(157, 'a'))}) {
        const auto value = f::FileName::from_native(target);
        const auto temporary = f::detail::NameAccess::create(value, attempt);
        EXPECT_EQ(temporary.native().native().size(), target.native().size() + 48);
        EXPECT_EQ(f::detail::staging_target(temporary.native()), target);
        EXPECT_THROW(f::FileName::from_native(temporary.native()), f::InvalidName);

        auto legacy = f::detail::native_ascii(".gyldan-tmp-v1-00112233445566778899aabbccddeeff-");
        constexpr std::string_view hex = "0123456789abcdef";
        for (auto ch : target.native()) {
            const auto bits = static_cast<std::make_unsigned_t<f::detail::NativeChar>>(ch);
            for (std::size_t shift = sizeof(ch) * 8; shift != 0; shift -= 4) {
                legacy.push_back(
                    static_cast<f::detail::NativeChar>(hex[(bits >> (shift - 4)) & 15]));
            }
        }
        EXPECT_EQ(f::detail::staging_target(std::filesystem::path(legacy)), target);
    }
    for (const auto *invalid :
         {".gyldan-tmp-v2-not-temporary", ".gyldan-tmp-v2-00112233445566778899aabbccddeefZ-target",
          ".gyldan-tmp-v2-00112233445566778899aabbccddeeff-",
          ".gyldan-tmp-v2-00112233445566778899aabbccddeeff-.",
          ".gyldan-tmp-v2-00112233445566778899aabbccddeeff-..",
          ".gyldan-tmp-v2-00112233445566778899aabbccddeeff-a/b"}) {
        EXPECT_FALSE(f::detail::staging_target(std::filesystem::path(invalid)));
    }
}

TYPED_TEST(FileContract, LongNativeTargetStagesWithoutEncodingExpansion) {
    const auto target = f::FileName::from_native(std::string(157, 'a'));
    const auto outcome = this->folder.create(target, [&](auto &file) {
        file.append(b::view_of("long name"));
        const auto temporary = this->folder.leftovers();
        ASSERT_EQ(temporary.size(), 1U);
        EXPECT_EQ(temporary.front().made_for, target);
        EXPECT_EQ(temporary.front().temporary.native().native().size(), 205U);
        EXPECT_EQ(this->folder.entries().size(), 0U);
    });
    EXPECT_EQ(outcome, f::Creation::created);
    EXPECT_TRUE(this->folder.leftovers().empty());
    EXPECT_EQ(this->folder.open(target).read(Offset::zero(), Count::bytes(9)), bytes("long name"));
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

TEST_F(Native, TemporaryFileUnlinksWhileWritableMappingAndMovedFileStayPinned) {
    auto original = create("original");
    const auto expected = original.physical();

    struct Image {
        f::DiskFile file;
        f::Mapping mapping;
    };

    auto image = folder.with_temporary_file(name("data"), [](auto &file) {
        file.allocate(Count::kibibytes(64));
        file.write_at(Offset::zero(), b::view_of("private"));
        auto mapping =
            f::Mapping::map(file, b::Alignment::bytes(65536), f::MappingAccess::read_write);
        return Image{std::move(file), std::move(mapping)};
    });
    EXPECT_EQ(image.file.names(), f::NameCount::none());
    EXPECT_EQ(image.mapping.base()[0], std::byte{'p'});
    image.mapping.base()[0] = std::byte{'P'};
    EXPECT_EQ(image.file.read(Offset::zero(), Count::bytes(7)), bytes("Private"));
    image.mapping.make_read_only();
    EXPECT_EQ(image.mapping.access(), f::MappingAccess::read_only);
    EXPECT_EQ(folder.physical(name("data")), expected);
    EXPECT_EQ(original.read(Offset::zero(), Count::bytes(8)), bytes("original"));
    EXPECT_TRUE(folder.leftovers().empty());
}

TEST_F(Native, TemporaryCleanupNeverUnlinksAReplacedForeignPhysicalFile) {
    auto original = create("original");
    folder.create(name("foreign"), [](auto &file) { file.append(b::view_of("foreign")); });
    const auto foreign = folder.physical(name("foreign"));
    try {
        folder.with_temporary_file(name("data"), [&](auto &file) {
            file.append(b::view_of("private"));
            const auto temporary = folder.leftovers().front().temporary;
            {
                auto consumed = std::move(file);
                EXPECT_NE(consumed.physical(), foreign);
                folder.remove(temporary);
            }
            std::filesystem::create_hard_link(root / name("foreign").native(),
                                              root / temporary.native());
        });
        FAIL();
    } catch (const f::TemporaryFileFailed &error) {
        try {
            std::rethrow_exception(error.primary());
        } catch (const f::IoError &cause) {
            EXPECT_EQ(cause.fault(), f::IoFault::remove);
            EXPECT_EQ(cause.code(), std::errc::state_not_recoverable);
        }
        EXPECT_NE(error.observation().attempted_identity, foreign);
        EXPECT_EQ(error.observation().temporary.observed_identity, foreign);
        EXPECT_EQ(error.observation().temporary.presence, f::EntryPresence::present);
    }
    const auto leftovers = folder.leftovers();
    ASSERT_EQ(leftovers.size(), 1U);
    EXPECT_EQ(folder.physical(leftovers.front().temporary), foreign);
    EXPECT_EQ(original.read(Offset::zero(), Count::bytes(8)), bytes("original"));
}

TEST_F(Native, AtomicReplacementRetainsAReadOnlyMappedOldFile) {
    auto old = create();
    old.allocate(Count::kibibytes(64));
    old.write_at(Offset::zero(), b::view_of("old"));
    old.sync();
    const auto prior = old.physical();
    auto retained = f::Mapping::map(old, b::Alignment::bytes(65536), f::MappingAccess::read_only);
    old.make_read_only();
    const auto result = folder.replace(name("data"), prior, [](auto &candidate) {
        candidate.allocate(Count::kibibytes(64));
        candidate.write_at(Offset::zero(), b::view_of("new"));
        candidate.make_read_only();
    });
    ASSERT_EQ(result.outcome, f::Replacement::replaced);
    EXPECT_EQ(retained.base()[0], std::byte{'o'});
    EXPECT_EQ(retained.base()[1], std::byte{'l'});
    EXPECT_EQ(retained.base()[2], std::byte{'d'});
    auto fresh = folder.open(name("data"), {f::FileAccess::read_only});
    EXPECT_EQ(fresh.physical(), result.installed);
    EXPECT_NE(fresh.physical(), prior);
    EXPECT_EQ(fresh.read(Offset::zero(), Count::bytes(3)), bytes("new"));
}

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

    static f::NamespaceSyncReport sync_folder(const folder_handle &handle) {
        const auto decision = faults.next(f::IoFault::sync_folder);
        if (decision.code) {
            throw f::IoError(f::IoFault::sync_folder, decision.code,
                             f::IoSubject::folder("scripted"));
        }
        return f::detail::NativeOperations::sync_folder(handle);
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

TEST_F(Native, ExplicitNativeFilePinSharesSyncPoisonAndKeepsReads) {
    f::BasicFolders<ScriptedNative> directories;
    auto directory = directories.open(f::FolderPath::from_native(root));
    ScriptedNative::faults.heal();
    directory.create(name("native-pin"), [](auto &file) { file.append(b::view_of("value")); });
    auto file = directory.open(name("native-pin"));
    auto pinned = file.pin();
    ScriptedNative::faults.fail_on(f::IoFault::sync_file, f::FailureOrdinal::at(1),
                                   std::make_error_code(std::errc::io_error));
    EXPECT_THROW(file.sync(), f::IoError);
    ScriptedNative::faults.heal();
    EXPECT_THROW(pinned.append(b::view_of("x")), f::InvalidFileUse);
    EXPECT_THROW(pinned.sync(), f::InvalidFileUse);
    EXPECT_EQ(pinned.read(Offset::zero(), Count::bytes(5)), bytes("value"));
    auto fresh = directory.open(name("native-pin"));
    EXPECT_NO_THROW(fresh.sync());
}

TEST_F(Native, ReplacementBarrierFailureNeverDeletesInstalledName) {
    struct Heal {
        ~Heal() {
            ScriptedNative::faults.heal();
        }
    } heal;

    f::BasicFolders<ScriptedNative> scripted;
    auto directory = scripted.open(f::FolderPath::from_native(root));
    directory.create(name("target"), [](auto &file) {
        file.append(b::view_of("old"));
        file.make_read_only();
    });
    const auto expected = directory.physical(name("target"));
    const auto route = directory.sync().route;
    const auto failed = route == f::NamespaceSyncRoute::post_name_file_required
                            ? f::IoFault::sync_file
                            : f::IoFault::sync_folder;
    ScriptedNative::faults.fail_on(
        failed,
        f::FailureOrdinal::at(route == f::NamespaceSyncRoute::post_name_file_required ? 2 : 1),
        std::make_error_code(std::errc::io_error));
    std::optional<f::PhysicalFile> installed;
    try {
        directory.replace(name("target"), expected, [](auto &file) {
            file.append(b::view_of("new"));
            file.make_read_only();
        });
        FAIL();
    } catch (const f::ReplacementFailed &error) {
        installed = error.observation().attempted_identity;
        EXPECT_EQ(error.observation().final_name.observed_identity, installed);
        EXPECT_EQ(error.observation().final_name.durability, f::EntryDurability::unknown);
        EXPECT_EQ(error.observation().temporary.presence, f::EntryPresence::absent);
        EXPECT_TRUE(error.cleanup_failures().empty());
        try {
            std::rethrow_exception(error.primary());
        } catch (const f::IoError &primary) {
            EXPECT_EQ(primary.fault(), failed);
        }
    }
    ASSERT_TRUE(installed);
    EXPECT_NE(*installed, expected);
    EXPECT_EQ(directory.physical(name("target")), installed);
    EXPECT_EQ(directory.open(name("target"), {f::FileAccess::read_only})
                  .read(Offset::zero(), Count::bytes(3)),
              bytes("new"));
    EXPECT_TRUE(directory.leftovers().empty());
}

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

TEST_F(Native, OpensUseOrdinaryFilesystemLinkResolution) {
    auto file = create("target-bytes");
    const auto identity = file.physical();
    const auto entries_before = folder.entries().size();
    if (make_file_link(root / "data", root / "linked") == LinkFixture::permission_unavailable) {
        GTEST_SKIP() << "Test account cannot create symbolic links";
    }
    auto linked = folder.open(name("linked"), {f::FileAccess::read_only});
    EXPECT_EQ(linked.physical(), identity);
    EXPECT_EQ(folder.physical(name("linked")), identity);
    EXPECT_EQ(linked.read(Offset::zero(), Count::bytes(64)), bytes("target-bytes"));
    const auto staging =
        f::detail::NameAccess::create(name("pending"), f::SystemUuidSource{}.next());
    ASSERT_EQ(make_file_link(root / "data", root / staging.native()), LinkFixture::created);
    auto leftovers = folder.leftovers();
    ASSERT_EQ(leftovers.size(), 1);
    EXPECT_EQ(folder.physical(leftovers.front().temporary), identity);
    EXPECT_EQ(folder.open(leftovers.front().temporary).read(Offset::zero(), Count::bytes(6)),
              bytes("target"));
    EXPECT_EQ(folder.remove(leftovers.front().temporary), f::Removal::removed);
    EXPECT_EQ(folder.remove(name("linked")), f::Removal::removed);
    EXPECT_EQ(folder.open(name("data")).physical(), identity);
    EXPECT_EQ(folder.entries().size(), entries_before);
    ASSERT_EQ(make_file_link(root / "missing", root / "dangling"), LinkFixture::created);
    EXPECT_THROW(folder.open(name("dangling")), f::NotFound);
    EXPECT_EQ(folder.remove(name("dangling")), f::Removal::removed);
}

TEST_F(Native, FilenameResolutionFollowsTargetsAndRemovalDeletesOnlyTheEntry) {
    auto original = create("target");
    if (make_file_link(root / "data", root / "alias") == LinkFixture::permission_unavailable) {
        GTEST_SKIP() << "Link fixture requires Windows symbolic-link creation permission";
    }
    auto alias = folder.open(name("alias"), {f::FileAccess::read_only});
    EXPECT_EQ(alias.physical(), original.physical());
    EXPECT_EQ(folder.physical(name("alias")), original.physical());
    EXPECT_EQ(alias.read(Offset::zero(), Count::bytes(99)), bytes("target"));

    struct Outside {
        std::filesystem::path path;

        ~Outside() {
            std::error_code error;
            std::filesystem::remove(path, error);
        }
    } outside{root.parent_path() / f::SystemUuidSource{}.next().text()};

    {
        std::ofstream stream(outside.path, std::ios::binary);
        stream.exceptions(std::ios::failbit | std::ios::badbit);
        stream << "external";
    }
    const auto staging =
        f::detail::NameAccess::create(name("pending"), f::SystemUuidSource{}.next());
    ASSERT_EQ(make_file_link(outside.path, root / staging.native()), LinkFixture::created);
    auto leftovers = folder.leftovers();
    ASSERT_EQ(leftovers.size(), 1);
    auto inspection = folder.open(leftovers.front().temporary);
    EXPECT_EQ(inspection.read(Offset::zero(), Count::bytes(99)), bytes("external"));
    EXPECT_EQ(folder.physical(leftovers.front().temporary), inspection.physical());
    EXPECT_EQ(folder.remove(leftovers.front().temporary), f::Removal::removed);
    EXPECT_TRUE(std::filesystem::exists(outside.path));
    EXPECT_EQ(folder.remove(name("alias")), f::Removal::removed);
    EXPECT_EQ(folder.open(name("data")).physical(), original.physical());
    ASSERT_EQ(make_file_link(root / "absent", root / "dangling"), LinkFixture::created);
    EXPECT_THROW(folder.open(name("dangling")), f::NotFound);
    EXPECT_EQ(folder.remove(name("dangling")), f::Removal::removed);
}
