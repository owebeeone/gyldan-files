#pragma once
#include <filesystem>
#include <gyldan_log.h>

namespace gyldan::files {
inline std::string diagnostic_path(const std::filesystem::path &path) {
    const auto bytes = path.u8string();
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

template <class Owner>
log::Channel diagnostic_channel(const Owner &owner, std::string_view category) {
    if constexpr (requires { owner.logger(); }) {
        return owner.logger().category(category);
    } else {
        return {};
    }
}

template <class Folder, class Describe> Folder described_folder(Folder folder, Describe describe) {
    if constexpr (requires {
                      { folder.with_logger(folder.logger()) } -> std::same_as<Folder>;
                  }) {
        return folder.with_logger(folder.logger().described(std::move(describe)));
    } else {
        return folder;
    }
}

template <class Folder> Folder logged_folder(Folder folder, log::Channel logger) {
    if constexpr (requires {
                      { folder.with_logger(logger) } -> std::same_as<Folder>;
                  }) {
        return folder.with_logger(std::move(logger));
    } else {
        return folder;
    }
}
} // namespace gyldan::files
