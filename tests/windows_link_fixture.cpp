#include <windows.h>
#include "native_link_fixture.h"
#include <system_error>

LinkFixture make_file_link(const std::filesystem::path &target, const std::filesystem::path &link) {
    if (::CreateSymbolicLinkW(link.c_str(), target.c_str(),
                              SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        return LinkFixture::created;
    }
    const auto code = ::GetLastError();
    if (code == ERROR_PRIVILEGE_NOT_HELD) {
        return LinkFixture::permission_unavailable;
    }
    throw std::system_error(static_cast<int>(code), std::system_category(), "create test link");
}
