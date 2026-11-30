#include <gtest/gtest.h>
#include <gyldan/files/files.h>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace {
namespace f = gyldan::files;
namespace b = gyldan::base;
using Path = std::filesystem::path;

struct DirectoryCall {
    f::IoFault operation;
    Path path;
};

struct DirectoryFailure {
    f::IoFault operation;
    Path path;
    f::FailureOrdinal ordinal;
    std::error_code code;
    std::uint64_t seen = 0;
};

struct DirectoryScript {
    std::vector<DirectoryCall> calls;
    std::vector<DirectoryFailure> failures;
    std::vector<Path> existing;
    std::vector<Path> strict_acquisitions;
    std::optional<Path> strict_access_failure;
    std::error_code strict_access_code = std::make_error_code(std::errc::permission_denied);
    std::size_t ordinary_syncs = 0;
};

struct RecordingDirectories : f::detail::MemoryOperations {
    static inline DirectoryScript script;

    struct environment : f::detail::MemoryOperations::environment {
        static environment make() {
            auto value = f::detail::MemoryOperations::environment::make();
            for (const auto &path : script.existing) {
                f::detail::MemoryOperations::mkdir(value, path);
            }
            return {std::move(value)};
        }
    };

    static void check(f::IoFault operation, const Path &path) {
        script.calls.push_back({operation, path});
        for (auto &failure : script.failures) {
            if (failure.operation == operation && failure.path == path) {
                ++failure.seen;
                if (failure.seen == b::NumberAccess::raw(failure.ordinal)) {
                    throw f::IoError(operation, failure.code, f::IoSubject::folder(path));
                }
            }
        }
    }

    static f::Creation mkdir(const environment &value, const Path &path) {
        check(f::IoFault::make_folder, path);
        return f::detail::MemoryOperations::mkdir(value, path);
    }

    static folder_handle open_folder(const environment &value, const Path &path) {
        check(f::IoFault::open_folder, path);
        return f::detail::MemoryOperations::open_folder(value, path);
    }

    static std::vector<Path> entries(const folder_handle &folder) {
        check(f::IoFault::list, folder->node->path);
        return f::detail::MemoryOperations::entries(folder);
    }

    static f::NamespaceSyncReport sync_folder(const folder_handle &folder) {
        check(f::IoFault::sync_folder, folder->node->path);
        return f::detail::MemoryOperations::sync_folder(folder);
    }
};

// Models Windows' separate, stricter acquisition for a directory barrier.
// Ordinary file creation retains its post-name-file protocol.
struct StrictDirectories : RecordingDirectories {
    static f::NamespaceSyncReport sync_directory(const folder_handle &folder) {
        script.strict_acquisitions.push_back(folder->node->path);
        if (script.strict_access_failure == folder->node->path) {
            throw f::IoError(f::IoFault::open_folder, script.strict_access_code,
                             f::IoSubject::folder(folder->node->path));
        }
        return RecordingDirectories::sync_folder(folder);
    }

    static f::NamespaceSyncReport sync_folder(const folder_handle &) {
        ++script.ordinary_syncs;
        return {f::NamespaceSyncRoute::post_name_file_required};
    }
};

struct UnsupportedDirectories : RecordingDirectories {
    static f::NamespaceSyncReport sync_folder(const folder_handle &folder) {
        check(f::IoFault::sync_folder, folder->node->path);
        return {f::NamespaceSyncRoute::post_name_file_required};
    }
};

struct RefsDirectories : RecordingDirectories {
    static f::NamespaceSyncReport sync_directory(const folder_handle &folder,
                                                 f::DirectoryCreationPolicy policy) {
        if (policy == f::DirectoryCreationPolicy::required) {
            return {f::NamespaceSyncRoute::post_name_file_required};
        }
        check(f::IoFault::sync_folder, folder->node->path);
        return {f::NamespaceSyncRoute::best_effort_refs};
    }
};

using Folders = f::BasicFolders<RecordingDirectories>;

class DirectoryMake : public ::testing::Test {
  protected:
    void SetUp() override {
        RecordingDirectories::script = {};
    }

    static f::FolderPath path(const Path &value = "/a/b/c") {
        return f::FolderPath::from_native(value);
    }

    static std::vector<Path> calls(f::IoFault operation) {
        std::vector<Path> result;
        for (const auto &call : RecordingDirectories::script.calls) {
            if (call.operation == operation) {
                result.push_back(call.path);
            }
        }
        return result;
    }

    static void existing_chain() {
        RecordingDirectories::script.existing = {"/a", "/a/b", "/a/b/c"};
    }

    static void fail(f::IoFault operation, const Path &at, std::errc code,
                     f::FailureOrdinal ordinal = f::FailureOrdinal::at(1)) {
        RecordingDirectories::script.failures.push_back(
            {operation, at, ordinal, std::make_error_code(code)});
    }

    template <class Action>
    static void expect_failure(Action &&action, f::IoFault operation, const Path &at,
                               std::errc code) {
        try {
            action();
            FAIL() << "directory operation returned success";
        } catch (const f::IoError &error) {
            EXPECT_EQ(error.fault(), operation);
            EXPECT_EQ(error.code(), code);
            ASSERT_TRUE(error.subject().path());
            EXPECT_EQ(error.subject().path()->get(), at);
        }
    }

    template <class DirectoryOwner> static void expect_repaired(DirectoryOwner &folders) {
        const auto image = folders.crash_state().materialize({});
        EXPECT_EQ(image.entries(path("/")), std::vector{f::FileName::from_native("a")});
        EXPECT_EQ(image.entries(path("/a")), std::vector{f::FileName::from_native("b")});
        EXPECT_EQ(image.entries(path("/a/b")), std::vector{f::FileName::from_native("c")});
        std::vector<Path> durable;
        for (const auto &folder : folders.durable_folders()) {
            durable.push_back(folder.native());
        }
        EXPECT_EQ(durable, (std::vector<Path>{"/a", "/a/b", "/a/b/c"}));
    }
};

TEST_F(DirectoryMake, FreshAncestorsBecomeDurableDeepestFirst) {
    Folders folders;
    folders.make(path());
    EXPECT_EQ(calls(f::IoFault::make_folder), (std::vector<Path>{"/a", "/a/b", "/a/b/c"}));
    EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a/b", "/a", "/"}));
    EXPECT_EQ(calls(f::IoFault::list), (std::vector<Path>{"/a/b", "/a", "/"}));
    EXPECT_EQ(calls(f::IoFault::open_folder), (std::vector<Path>{"/a/b", "/a", "/", "/a/b/c"}));
    expect_repaired(folders);
}

TEST_F(DirectoryMake, RefsOptInFlushesTheSameParentsInBothPasses) {
    f::BasicFolders<RefsDirectories> folders;
    expect_failure([&] { folders.make(path()); }, f::IoFault::sync_folder, "/a/b",
                   std::errc::operation_not_supported);
    auto prepared = folders.prepare(path(), f::DirectoryCreationPolicy::allow_best_effort);
    ASSERT_TRUE(prepared.finish_best_effort);
    EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a/b", "/a", "/", "/a/b/c"}));
    RecordingDirectories::script.calls.clear();
    prepared.finish_best_effort();
    EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a/b/c", "/a/b", "/a", "/"}));
    fail(f::IoFault::sync_folder, "/a/b", std::errc::io_error);
    expect_failure([&] { prepared.finish_best_effort(); }, f::IoFault::sync_folder, "/a/b",
                   std::errc::io_error);
}

TEST_F(DirectoryMake, BatchPreparationToleratesUnavailableDirectorySync) {
    Folders folders;
    fail(f::IoFault::sync_folder, "/a/b", std::errc::operation_not_supported);
    auto prepared = folders.prepare(path(), f::DirectoryCreationPolicy::best_effort_all_filesystems);
    EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a/b", "/a", "/"}));

    fail(f::IoFault::sync_folder, "/a/b/c", std::errc::invalid_argument);
    const auto name = f::FileName::from_native("journal");
    EXPECT_EQ(prepared.folder.create(name, [](auto &) {}), f::Creation::created);
    EXPECT_EQ(prepared.folder.entries(), std::vector{name});

    fail(f::IoFault::sync_folder, "/a/b/c", std::errc::io_error);
    expect_failure([&] { prepared.folder.sync(); }, f::IoFault::sync_folder, "/a/b/c",
                   std::errc::io_error);
}

TEST_F(DirectoryMake, BatchPreparationKeepsDirectoryIOErrors) {
    Folders folders;
    fail(f::IoFault::sync_folder, "/a/b", std::errc::io_error);
    expect_failure(
        [&] { folders.prepare(path(), f::DirectoryCreationPolicy::best_effort_all_filesystems); },
        f::IoFault::sync_folder, "/a/b", std::errc::io_error);
}

TEST_F(DirectoryMake, EveryInterruptedCreationCanBeRetriedWithoutInventingDurability) {
    for (const auto &interrupted : std::vector<Path>{"/a", "/a/b", "/a/b/c"}) {
        SCOPED_TRACE(interrupted.string());
        RecordingDirectories::script = {};
        Folders folders;
        fail(f::IoFault::make_folder, interrupted, std::errc::no_space_on_device);
        expect_failure([&] { folders.make(path()); }, f::IoFault::make_folder, interrupted,
                       std::errc::no_space_on_device);
        EXPECT_TRUE(folders.durable_folders().empty());
        EXPECT_TRUE(folders.crash_state().materialize({}).entries(path("/")).empty());
        for (const auto &event : folders.trace()) {
            EXPECT_FALSE(event.durable);
        }
        RecordingDirectories::script.failures.clear();
        RecordingDirectories::script.calls.clear();
        folders.make(path());
        EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a/b", "/a", "/"}));
        expect_repaired(folders);
    }
}

TEST_F(DirectoryMake, EveryInterruptedParentBarrierIsRepairedOnTheExistingPath) {
    for (const auto &interrupted : std::vector<Path>{"/a/b", "/a", "/"}) {
        SCOPED_TRACE(interrupted.string());
        RecordingDirectories::script = {};
        Folders folders;
        fail(f::IoFault::sync_folder, interrupted, std::errc::io_error);
        expect_failure([&] { folders.make(path()); }, f::IoFault::sync_folder, interrupted,
                       std::errc::io_error);
        EXPECT_TRUE(folders.crash_state().materialize({}).entries(path("/")).empty());
        RecordingDirectories::script.failures.clear();
        RecordingDirectories::script.calls.clear();
        folders.make(path());
        EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a/b", "/a", "/"}));
        expect_repaired(folders);
    }
}

TEST_F(DirectoryMake, ExistingRepairStopsAtTheFirstParentWithAnotherEntry) {
    existing_chain();
    RecordingDirectories::script.existing.push_back("/a/sibling");
    Folders folders;
    folders.make(path());
    EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a/b", "/a"}));
    EXPECT_EQ(calls(f::IoFault::open_folder), (std::vector<Path>{"/a/b", "/a", "/a/b/c"}));
}

TEST_F(DirectoryMake, APreviouslySuccessfulMakeDoesNotBypassTheNextRequiredBarrier) {
    Folders folders;
    fail(f::IoFault::sync_folder, "/a/b", std::errc::io_error, f::FailureOrdinal::at(2));
    folders.make(path());
    expect_failure([&] { folders.make(path()); }, f::IoFault::sync_folder, "/a/b",
                   std::errc::io_error);
    RecordingDirectories::script.failures.clear();
    folders.make(path());
    expect_repaired(folders);
}

TEST_F(DirectoryMake, InaccessibleExistingParentIsSkippedButTheTargetIsOpened) {
    existing_chain();
    Folders folders;
    fail(f::IoFault::open_folder, "/a/b", std::errc::permission_denied);
    folders.make(path());
    EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a", "/"}));
    EXPECT_EQ(calls(f::IoFault::open_folder).back(), Path("/a/b/c"));
    EXPECT_TRUE(folders.crash_state().materialize({}).entries(path("/a/b")).empty());
}

TEST_F(DirectoryMake, InaccessibleParentOfANewEntryCannotBeSkipped) {
    RecordingDirectories::script.existing = {"/a", "/a/b"};
    Folders folders;
    fail(f::IoFault::open_folder, "/a/b", std::errc::permission_denied);
    expect_failure([&] { folders.make(path()); }, f::IoFault::open_folder, "/a/b",
                   std::errc::permission_denied);
    EXPECT_TRUE(calls(f::IoFault::sync_folder).empty());
}

TEST_F(DirectoryMake, NonPermissionOpenAndTargetOpenFailuresPropagate) {
    existing_chain();
    Folders folders;
    fail(f::IoFault::open_folder, "/a/b", std::errc::io_error);
    expect_failure([&] { folders.make(path()); }, f::IoFault::open_folder, "/a/b",
                   std::errc::io_error);
    RecordingDirectories::script.failures.clear();
    fail(f::IoFault::open_folder, "/a/b/c", std::errc::permission_denied);
    expect_failure([&] { folders.make(path()); }, f::IoFault::open_folder, "/a/b/c",
                   std::errc::permission_denied);
}

TEST_F(DirectoryMake, PermissionDuringTheBarrierOrListingIsNotAnOpenException) {
    existing_chain();
    Folders folders;
    fail(f::IoFault::sync_folder, "/a/b", std::errc::permission_denied);
    expect_failure([&] { folders.make(path()); }, f::IoFault::sync_folder, "/a/b",
                   std::errc::permission_denied);
    RecordingDirectories::script.failures.clear();
    fail(f::IoFault::list, "/a/b", std::errc::permission_denied);
    expect_failure([&] { folders.make(path()); }, f::IoFault::list, "/a/b",
                   std::errc::permission_denied);
}

TEST_F(DirectoryMake, PostNameFileRouteCannotStandForADirectoryBarrier) {
    f::BasicFolders<UnsupportedDirectories> folders;
    expect_failure([&] { folders.make(path()); }, f::IoFault::sync_folder, "/a/b",
                   std::errc::operation_not_supported);
    EXPECT_TRUE(folders.durable_folders().empty());
}

TEST_F(DirectoryMake, StrictDirectoryBarrierDoesNotUseTheOrdinaryFileNamingRoute) {
    f::BasicFolders<StrictDirectories> folders;
    EXPECT_NO_THROW(folders.make(path()));
    EXPECT_EQ(RecordingDirectories::script.strict_acquisitions,
              (std::vector<Path>{"/a/b", "/a", "/"}));
    EXPECT_EQ(RecordingDirectories::script.ordinary_syncs, 0);
    expect_repaired(folders);
}

TEST_F(DirectoryMake, StrictAcquisitionPermissionForAnExistingParentCanBeSkipped) {
    existing_chain();
    RecordingDirectories::script.strict_access_failure = "/a/b";
    f::BasicFolders<StrictDirectories> folders;
    EXPECT_NO_THROW(folders.make(path()));
    EXPECT_EQ(RecordingDirectories::script.strict_acquisitions,
              (std::vector<Path>{"/a/b", "/a", "/"}));
    EXPECT_EQ(calls(f::IoFault::sync_folder), (std::vector<Path>{"/a", "/"}));
    EXPECT_EQ(RecordingDirectories::script.ordinary_syncs, 0);
}

TEST_F(DirectoryMake, StrictAcquisitionPermissionForANewEntryRemainsAnError) {
    RecordingDirectories::script.strict_access_failure = "/a/b";
    f::BasicFolders<StrictDirectories> folders;
    expect_failure([&] { folders.make(path()); }, f::IoFault::open_folder, "/a/b",
                   std::errc::permission_denied);
}

TEST_F(DirectoryMake, StrictAcquisitionNonPermissionFailureCannotBeSkipped) {
    existing_chain();
    RecordingDirectories::script.strict_access_failure = "/a/b";
    RecordingDirectories::script.strict_access_code = std::make_error_code(std::errc::io_error);
    f::BasicFolders<StrictDirectories> folders;
    expect_failure([&] { folders.make(path()); }, f::IoFault::open_folder, "/a/b",
                   std::errc::io_error);
}

TEST_F(DirectoryMake, StrictBarrierPermissionFailureStillPropagates) {
    existing_chain();
    fail(f::IoFault::sync_folder, "/a/b", std::errc::permission_denied);
    f::BasicFolders<StrictDirectories> folders;
    expect_failure([&] { folders.make(path()); }, f::IoFault::sync_folder, "/a/b",
                   std::errc::permission_denied);
}

TEST_F(DirectoryMake, DefaultMemoryBindingRetainsTheSameCrashGuarantees) {
    f::MemoryFolders folders;
    folders.faults().fail_on(f::IoFault::sync_folder, f::FailureOrdinal::at(2),
                             std::make_error_code(std::errc::io_error));
    expect_failure([&] { folders.make(path()); }, f::IoFault::sync_folder, "/a",
                   std::errc::io_error);
    EXPECT_TRUE(folders.crash_state().materialize({}).entries(path("/")).empty());
    folders.heal();
    folders.make(path());
    expect_repaired(folders);
}
} // namespace
