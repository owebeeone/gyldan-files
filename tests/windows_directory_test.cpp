#include <gtest/gtest.h>
#include <gyldan/files/files.h>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace {
namespace f = gyldan::files;
namespace fs = std::filesystem;

class Handle {
    HANDLE value_;

  public:
    explicit Handle(HANDLE value) : value_(value) {}

    ~Handle() {
        if (value_ != nullptr && value_ != INVALID_HANDLE_VALUE) {
            CloseHandle(value_);
        }
    }

    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;

    HANDLE get() const noexcept {
        return value_;
    }
};

class LocalMemory {
    HLOCAL value_ = nullptr;

  public:
    LocalMemory() = default;
    LocalMemory(const LocalMemory &) = delete;
    LocalMemory &operator=(const LocalMemory &) = delete;

    ~LocalMemory() {
        if (value_) {
            LocalFree(value_);
        }
    }

    void **out() noexcept {
        return reinterpret_cast<void **>(&value_);
    }

    void *get() const noexcept {
        return value_;
    }
};

void require(BOOL success, const char *operation) {
    if (!success) {
        const auto error = GetLastError();
        throw std::system_error(static_cast<int>(error), std::system_category(), operation);
    }
}

void require_code(DWORD error, const char *operation) {
    if (error != ERROR_SUCCESS) {
        throw std::system_error(static_cast<int>(error), std::system_category(), operation);
    }
}

class Area {
    fs::path parent_ = fs::weakly_canonical(fs::temp_directory_path());
    fs::path path_ = parent_ / ("gyldan-files-directory-" + f::SystemUuidSource{}.next().text());

  public:
    Area() {
        if (!fs::create_directory(path_)) {
            throw std::runtime_error("directory test area already exists");
        }
    }

    ~Area() {
        std::error_code error;
        const auto resolved = fs::weakly_canonical(path_, error);
        if (error || resolved.parent_path() != parent_ || resolved.filename() != path_.filename()) {
            ADD_FAILURE() << "Refusing cleanup outside the exact directory test area";
            return;
        }
        fs::remove_all(path_, error);
        EXPECT_FALSE(error) << error.message();
    }

    const fs::path &path() const noexcept {
        return path_;
    }

    std::wstring filesystem() const {
        Handle handle(CreateFileW(path_.c_str(), 0,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        require(handle.get() != INVALID_HANDLE_VALUE, "open test directory");
        wchar_t name[MAX_PATH]{};
        require(GetVolumeInformationByHandleW(handle.get(), nullptr, 0, nullptr, nullptr, nullptr,
                                              name, MAX_PATH),
                "query test filesystem");
        return name;
    }
};

std::wstring user_sid() {
    HANDLE token = nullptr;
    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token), "open test process token");
    Handle owner(token);
    DWORD count = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &count);
    std::vector<std::byte> bytes(count);
    require(GetTokenInformation(token, TokenUser, bytes.data(), count, &count), "read test user");
    LocalMemory text;
    require(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(bytes.data())->User.Sid,
                                   reinterpret_cast<wchar_t **>(text.out())),
            "format test user SID");
    return static_cast<const wchar_t *>(text.get());
}

class Security {
    LocalMemory descriptor_;

  public:
    explicit Security(const std::wstring &sddl) {
        require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                     descriptor_.out(), nullptr),
                "create test security descriptor");
    }

    void *descriptor() const noexcept {
        return descriptor_.get();
    }

    PACL dacl() const {
        PACL result = nullptr;
        BOOL present = FALSE;
        BOOL defaulted = FALSE;
        require(GetSecurityDescriptorDacl(descriptor(), &present, &result, &defaulted),
                "read test DACL");
        if (!present) {
            throw std::runtime_error("test DACL is missing");
        }
        return result;
    }
};

class ParentDenial {
    std::wstring path_;
    LocalMemory original_;
    PACL original_dacl_ = nullptr;
    SECURITY_INFORMATION inheritance_ = 0;
    bool applied_ = false;

  public:
    ParentDenial(const fs::path &path, const std::wstring &sid) : path_(path.native()) {
        require_code(GetNamedSecurityInfoW(path_.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                           nullptr, nullptr, &original_dacl_, nullptr,
                                           original_.out()),
                     "save test parent DACL");
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        DWORD revision = 0;
        require(GetSecurityDescriptorControl(original_.get(), &control, &revision),
                "read test parent DACL control");
        inheritance_ = (control & SE_DACL_PROTECTED) ? PROTECTED_DACL_SECURITY_INFORMATION
                                                     : UNPROTECTED_DACL_SECURITY_INFORMATION;
        const Security denied(L"D:P(D;;0x7;;;" + sid + L")(A;;FA;;;" + sid + L")");
        require_code(
            SetNamedSecurityInfoW(path_.data(), SE_FILE_OBJECT,
                                  DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                  nullptr, nullptr, denied.dacl(), nullptr),
            "deny test parent list and add access");
        applied_ = true;
    }

    ~ParentDenial() {
        if (applied_) {
            const auto error = SetNamedSecurityInfoW(path_.data(), SE_FILE_OBJECT,
                                                     DACL_SECURITY_INFORMATION | inheritance_,
                                                     nullptr, nullptr, original_dacl_, nullptr);
            EXPECT_EQ(error, ERROR_SUCCESS) << "restoring private test parent DACL";
        }
    }
};
} // namespace

TEST(NativeDirectory, FreshNtfsAncestorsAndExistingRetrySucceed) {
    Area area;
    if (area.filesystem() != L"NTFS") {
        GTEST_SKIP() << "Requires the qualified NTFS directory-barrier route";
    }
    const auto target = area.path() / "missing-parent" / "missing-child" / "leaf";
    ASSERT_FALSE(fs::exists(target));
    f::DiskFolders folders;
    EXPECT_NO_THROW(folders.make(f::FolderPath::from_native(target)));
    EXPECT_TRUE(fs::is_directory(target));
    EXPECT_NO_THROW(folders.make(f::FolderPath::from_native(target)));
}

TEST(NativeDirectory, InterruptedNtfsExistingChainCanBeRepaired) {
    Area area;
    if (area.filesystem() != L"NTFS") {
        GTEST_SKIP() << "Requires the qualified NTFS directory-barrier route";
    }
    const auto target = area.path() / "only-way" / "down" / "leaf";
    // Harness-created entries represent an interrupted attempt, not fresh-create qualification.
    ASSERT_TRUE(fs::create_directories(target));
    f::DiskFolders folders;
    EXPECT_NO_THROW(folders.make(f::FolderPath::from_native(target)));
}

TEST(NativeDirectory, RefsFreshAndExistingRetryRefuseUnqualifiedBarrier) {
    Area area;
    if (area.filesystem() != L"ReFS") {
        GTEST_SKIP() << "Requires the ReFS profile whose directory barrier is unqualified";
    }
    const auto target = area.path() / "missing-parent" / "missing-child" / "leaf";
    f::DiskFolders folders;
    for (const auto *attempt : {"fresh", "existing retry"}) {
        SCOPED_TRACE(attempt);
        try {
            static_cast<void>(folders.make(f::FolderPath::from_native(target)));
            FAIL() << "An unqualified filesystem must not report a directory barrier";
        } catch (const f::IoError &error) {
            EXPECT_EQ(error.fault(), f::IoFault::sync_folder);
            EXPECT_EQ(error.code(), std::errc::operation_not_supported);
        }
    }
}

TEST(NativeDirectory, RegularFileCannotBeOpenedOrMadeAsFolder) {
    Area area;
    f::DiskFolders folders;
    auto parent = folders.open(f::FolderPath::from_native(area.path()));
    const auto name = f::FileName::from_native("regular-file");
    ASSERT_EQ(parent.create(name, [](auto &) {}), f::Creation::created);
    const auto path = f::FolderPath::from_native(area.path() / name.native());
    EXPECT_THROW(folders.open(path), f::IoError);
    EXPECT_THROW(folders.make(path), f::IoError);
}

TEST(NativeDirectory, ExistingNtfsParentWithoutListOrSyncPermissionIsPassedOver) {
    Area area;
    if (area.filesystem() != L"NTFS") {
        GTEST_SKIP() << "Requires the qualified NTFS directory-barrier route";
    }
    const auto parent = area.path() / "preexisting-parent";
    const auto target = parent / "accessible-child";
    ASSERT_TRUE(fs::create_directory(parent));
    const auto sid = user_sid();
    const Security child_security(L"D:P(A;;FA;;;" + sid + L")");
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), child_security.descriptor(), FALSE};
    require(CreateDirectoryW(target.c_str(), &attributes), "create protected test child");
    ParentDenial denial(parent, sid);
    f::DiskFolders folders;
    ASSERT_NO_THROW(folders.open(f::FolderPath::from_native(target)));
    EXPECT_NO_THROW(folders.make(f::FolderPath::from_native(target)));
}

TEST(NativeDirectory, ReplacedPinnedDirectoryRefusesBeforeAReplacementCanBeFlushed) {
    Area area;
    if (area.filesystem() != L"NTFS") {
        GTEST_SKIP() << "Requires the qualified NTFS directory-barrier route";
    }
    const auto path = area.path() / "original-name";
    const auto moved = area.path() / "original-moved";
    ASSERT_TRUE(fs::create_directory(path));
    using Ops = f::detail::NativeOperations;
    const auto pinned = Ops::open_folder({}, path);
    require(MoveFileExW(path.c_str(), moved.c_str(), 0), "move pinned test directory");
    ASSERT_TRUE(fs::create_directory(path));
    try {
        static_cast<void>(Ops::sync_directory(pinned));
        FAIL() << "A replacement path must not receive the pinned directory's barrier";
    } catch (const f::IoError &error) {
        EXPECT_EQ(error.fault(), f::IoFault::open_folder);
        EXPECT_EQ(error.code(), std::errc::state_not_recoverable);
    }
}

TEST(NativeDirectory, MissingPinnedDirectoryNameRemainsNotFound) {
    Area area;
    if (area.filesystem() != L"NTFS") {
        GTEST_SKIP() << "Requires the qualified NTFS directory-barrier route";
    }
    const auto path = area.path() / "original-name";
    const auto moved = area.path() / "original-moved";
    ASSERT_TRUE(fs::create_directory(path));
    using Ops = f::detail::NativeOperations;
    const auto pinned = Ops::open_folder({}, path);
    require(MoveFileExW(path.c_str(), moved.c_str(), 0), "move pinned test directory");
    EXPECT_THROW(Ops::sync_directory(pinned), f::NotFound);
}
