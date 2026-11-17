#include <fstream>
#include <gtest/gtest.h>
#include <gyldan/files/files.h>
namespace f = gyldan::files;
namespace b = gyldan::base;

namespace {
struct ShortAppend {
    using file_handle = std::shared_ptr<int>;
    using environment = f::detail::NativeOperations::environment;
    inline static unsigned calls = 0;

    static std::filesystem::path absolute(environment, const std::filesystem::path &path) {
        return path;
    }

    static file_handle open_append(const std::filesystem::path &) {
        return std::make_shared<int>(1);
    }

    static f::ProcessIdentity process() {
        return f::detail::NativeOperations::process();
    }

    static b::ByteCount append_once(const file_handle &, b::ByteView) {
        ++calls;
        return b::ByteCount::bytes(2);
    }
};
} // namespace

TEST(AppendFile, ShortWriteIsReportedWithoutRetryingOrRepeatingTheRecord) {
    ShortAppend::calls = 0;
    f::BasicAppendFile<ShortAppend> file("test.log");
    try {
        file.write("record\n");
        FAIL() << "expected a short-write error";
    } catch (const f::PartialAppend &error) {
        EXPECT_EQ(error.requested(), b::ByteCount::bytes(7));
        EXPECT_EQ(error.written(), b::ByteCount::bytes(2));
        EXPECT_EQ(error.fault(), f::IoFault::append);
    }
    EXPECT_EQ(ShortAppend::calls, 1u);
}

TEST(AppendFile, CreatesDirectoriesAndPreservesExistingContent) {
    const auto root = std::filesystem::temp_directory_path() / f::SystemUuidSource{}.next().text();
    const auto directory = root / "nested" / "logs";
    const auto name = f::FileName::from_native("root.journal.log");
    {
        auto file = f::AppendFile::open(f::FolderPath::from_native(directory), name);
        file.write("first\n");
    }
    {
        auto file = f::AppendFile::open(f::FolderPath::from_native(directory), name);
        file.write("second\n");
    }
    std::ifstream input(directory / name.native(), std::ios::binary);
    const std::string contents((std::istreambuf_iterator<char>(input)), {});
    EXPECT_EQ(contents, "first\nsecond\n");
    input.close();
    if (root.parent_path() == std::filesystem::temp_directory_path() &&
        root.filename().string().size() == 36) {
        std::filesystem::remove_all(root);
    }
}
