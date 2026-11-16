#pragma once
#include <filesystem>
enum class LinkFixture { created, permission_unavailable };
LinkFixture make_file_link(const std::filesystem::path &target, const std::filesystem::path &link);
