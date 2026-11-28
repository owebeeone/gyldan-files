#include <gtest/gtest.h>
#include <gyldan/files/files.h>
#include <sys/wait.h>
#include <unistd.h>
namespace f = gyldan::files;
namespace b = gyldan::base;

TEST(NativeFork, ChildAndGrandchildCannotKeepOrUnlockParentHold) {
    f::DiskFolders folders;
    auto path = std::filesystem::temp_directory_path() / f::SystemUuidSource{}.next().text();
    auto folder = folders.make(f::FolderPath::from_native(path));
    auto name = f::FileName::from_native("lock");
    f::DiskLock::name_type key(folder, name);
    f::DiskLock owner(key);
    const auto data = f::FileName::from_native("pinned-data");
    folder.create(data, [](auto &file) { file.append(gyldan::base::view_of("parent")); });
    auto file = folder.open(data);
    auto pinned = file.pin();
    const auto parent = f::SystemProcess::current();
    const auto pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        if (owner.status() != f::LockStatus::inherited || f::SystemProcess::current() == parent) {
            ::_exit(10);
        }
        try {
            static_cast<void>(file.pin());
            ::_exit(16);
        } catch (const f::InvalidFileUse &error) {
            if (error.fault() != f::FileUseFault::inherited) {
                ::_exit(17);
            }
        }
        try {
            static_cast<void>(pinned.length());
            ::_exit(18);
        } catch (const f::InvalidFileUse &error) {
            if (error.fault() != f::FileUseFault::inherited) {
                ::_exit(19);
            }
        }
        owner.release();
        try {
            f::DiskLock rival(key);
            ::_exit(11);
        } catch (const f::LockBusy &) {
        }
        const auto child = f::SystemProcess::current();
        const auto grandchild = ::fork();
        if (grandchild < 0) {
            ::_exit(12);
        }
        if (grandchild == 0) {
            ::_exit(f::SystemProcess::current() != child && f::SystemProcess::current() != parent
                        ? 0
                        : 13);
        }
        int status = 0;
        if (::waitpid(grandchild, &status, 0) != grandchild) {
            ::_exit(14);
        }
        ::_exit(WIFEXITED(status) ? WEXITSTATUS(status) : 15);
    }
    int status = 0;
    ASSERT_EQ(::waitpid(pid, &status, 0), pid);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_THROW(f::DiskLock{key}, f::LockBusy);
    owner.release();
    EXPECT_NO_THROW(f::DiskLock{key});
    folder.remove(name);
    folder.remove(data);
    std::error_code error;
    std::filesystem::remove_all(path, error);
}

TEST(NativeFork, ReaderRegionSurvivesClosingOtherDescriptorsAndExcludesAnotherProcess) {
    f::DiskFolders folders;
    auto path = std::filesystem::temp_directory_path() / f::SystemUuidSource{}.next().text();
    auto folder = folders.make(f::FolderPath::from_native(path));
    const auto name = f::FileName::from_native("lock");
    const f::DiskLock::name_type key(folder, name);
    f::DiskLock normal(key);
    auto earlier_descriptor = folder.open(name, {f::FileAccess::read_only});
    {
        f::DiskLock reader(key, f::LockOptions{.hold = f::LockHold::shared,
                                               .offset = b::ByteOffset::at(1),
                                               .access = f::FileAccess::read_only});
        {
            auto descriptor = std::move(earlier_descriptor);
            EXPECT_EQ(descriptor.length(), b::ByteCount::zero());
            EXPECT_EQ(folder.open(name).length(), b::ByteCount::zero());
        }
        normal.release();
        const auto pid = ::fork();
        ASSERT_GE(pid, 0);
        if (pid == 0) {
            try {
                f::DiskLock independent(key);
                try {
                    f::DiskLock blocked(key, f::LockOptions{.offset = b::ByteOffset::at(1)});
                    ::_exit(10);
                } catch (const f::LockBusy &) {
                    ::_exit(0);
                }
            } catch (...) {
                ::_exit(11);
            }
        }
        int status = 0;
        ASSERT_EQ(::waitpid(pid, &status, 0), pid);
        ASSERT_TRUE(WIFEXITED(status));
        EXPECT_EQ(WEXITSTATUS(status), 0);
    }
    EXPECT_NO_THROW((f::DiskLock{key, f::LockOptions{.offset = b::ByteOffset::at(1)}}));
    folder.remove(name);
    std::error_code error;
    std::filesystem::remove_all(path, error);
}
