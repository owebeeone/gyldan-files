#include <gtest/gtest.h>
#include <gyldan/files/files.h>

TEST(NativeDirectory, MissingDurabilityRouteIsNeverReportedAsSuccess) {
    namespace f = gyldan::files;
    const auto path = std::filesystem::temp_directory_path() / f::SystemUuidSource{}.next().text();
    f::DiskFolders folders;
    try {
        folders.make(f::FolderPath::from_native(path));
        FAIL();
    } catch (const f::IoError &error) {
        EXPECT_EQ(error.fault(), f::IoFault::sync_folder);
        EXPECT_EQ(error.code(), std::errc::operation_not_supported);
    }
    std::error_code error;
    std::filesystem::remove_all(path, error);
}
