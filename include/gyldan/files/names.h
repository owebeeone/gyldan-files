#pragma once
#include <gyldan/files/types.h>

namespace gyldan::files {
namespace detail {
using NativeText = std::filesystem::path::string_type;
using NativeChar = std::filesystem::path::value_type;

inline NativeText native_ascii(std::string_view text) {
    NativeText result;
    for (const char c : text) {
        result.push_back(static_cast<NativeChar>(c));
    }
    return result;
}

inline void component(const std::filesystem::path &path) {
    if (path.empty()) {
        throw InvalidName(NameFault::empty);
    }
    if (path.native().find(NativeChar{}) != NativeText::npos) {
        throw InvalidName(NameFault::zero_in_name);
    }
    if (path == ".") {
        throw InvalidName(NameFault::dot_name);
    }
    if (path == "..") {
        throw InvalidName(NameFault::parent_name);
    }
    if (path.has_root_path() || path.has_parent_path() || path.filename() != path ||
        path.native().find(static_cast<NativeChar>('/')) != NativeText::npos ||
        path.native().find(static_cast<NativeChar>('\\')) != NativeText::npos) {
        throw InvalidName(NameFault::not_component);
    }
}

inline int unhex(NativeChar c) noexcept {
    if (c >= static_cast<NativeChar>('0') && c <= static_cast<NativeChar>('9')) {
        return static_cast<int>(c - static_cast<NativeChar>('0'));
    }
    if (c >= static_cast<NativeChar>('a') && c <= static_cast<NativeChar>('f')) {
        return static_cast<int>(c - static_cast<NativeChar>('a')) + 10;
    }
    return -1;
}

inline std::optional<std::filesystem::path> staging_target(const std::filesystem::path &path) {
    const auto &text = path.native();
    const auto literal_prefix = native_ascii(".gyldan-tmp-v2-");
    const bool literal = text.starts_with(literal_prefix);
    const auto prefix = literal ? literal_prefix : native_ascii(".gyldan-tmp-v1-");
    const auto separator = prefix.size() + 32;
    constexpr auto digits = sizeof(NativeChar) * 2;
    if (!text.starts_with(prefix) || text.size() <= separator + 1 ||
        text[separator] != static_cast<NativeChar>('-') ||
        (!literal && (text.size() - separator - 1) % digits != 0)) {
        return {};
    }
    for (std::size_t i = prefix.size(); i < separator; ++i) {
        if (unhex(text[i]) < 0) {
            return {};
        }
    }
    NativeText target;
    if (literal) {
        // The attempt token has a fixed width. Everything after its separator
        // is already a single native component, so escaping is unnecessary.
        target = text.substr(separator + 1);
    } else {
        // Keep recognizing interrupted creations made by the earlier encoding.
        for (std::size_t i = separator + 1; i < text.size(); i += digits) {
            std::uint32_t value = 0;
            for (std::size_t j = 0; j < digits; ++j) {
                const int digit = unhex(text[i + j]);
                if (digit < 0) {
                    return {};
                }
                value = (value << 4) | static_cast<std::uint32_t>(digit);
            }
            target.push_back(static_cast<NativeChar>(value));
        }
    }
    std::filesystem::path decoded(target);
    try {
        component(decoded);
    } catch (const InvalidName &) {
        return {};
    }
    if (staging_target(decoded)) {
        return {};
    }
    return decoded;
}
} // namespace detail

class FileName {
    std::filesystem::path path_;

    explicit FileName(std::filesystem::path path) : path_(std::move(path)) {}

  public:
    static FileName from_native(const std::filesystem::path &path) {
        detail::component(path);
        if (detail::staging_target(path)) {
            throw InvalidName(NameFault::reserved_temporary_name);
        }
        return FileName(path);
    }

    const std::filesystem::path &native() const noexcept {
        return path_;
    }

    friend bool operator==(const FileName &, const FileName &) noexcept = default;
};

class FolderPath {
    std::filesystem::path path_;

  public:
    static FolderPath from_native(std::filesystem::path path) {
        FolderPath value;
        value.path_ = std::move(path);
        return value;
    }

    const std::filesystem::path &native() const noexcept {
        return path_;
    }

    friend bool operator==(const FolderPath &, const FolderPath &) noexcept = default;
};

class TemporaryName {
    friend struct detail::NameAccess;
    std::filesystem::path path_;

    explicit TemporaryName(std::filesystem::path path) : path_(std::move(path)) {}

  public:
    const std::filesystem::path &native() const noexcept {
        return path_;
    }
};

struct Leftover {
    TemporaryName temporary;
    FileName made_for;
};

namespace detail {
struct NameAccess {
    static TemporaryName temporary(std::filesystem::path path) {
        return TemporaryName(std::move(path));
    }

    static TemporaryName create(const FileName &target, const base::Uuid &attempt) {
        NativeText text = native_ascii(".gyldan-tmp-v2-");
        constexpr char hex[] = "0123456789abcdef";
        for (const auto byte : attempt.bytes()) {
            text.push_back(static_cast<NativeChar>(hex[byte >> 4]));
            text.push_back(static_cast<NativeChar>(hex[byte & 15]));
        }
        text.push_back(static_cast<NativeChar>('-'));
        text += target.native().native();
        return TemporaryName(std::filesystem::path(text));
    }
};
} // namespace detail
} // namespace gyldan::files
