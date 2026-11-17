#include "native_link_fixture.h"

LinkFixture make_file_link(const std::filesystem::path &target, const std::filesystem::path &link) {
    std::filesystem::create_symlink(target, link);
    return LinkFixture::created;
}
