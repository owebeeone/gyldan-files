#pragma once
#include <gyldan/files/detail/native.h>

namespace gyldan::files {
// Diagnostic append is deliberately separate from positioned database writes.
class PartialAppend : public IoError {
    base::ByteCount requested_;
    base::ByteCount written_;

  public:
    PartialAppend(IoSubject subject, base::ByteCount requested, base::ByteCount written)
        : IoError(IoFault::append, std::make_error_code(std::errc::io_error), std::move(subject)),
          requested_(requested), written_(written) {}

    base::ByteCount requested() const noexcept {
        return requested_;
    }

    base::ByteCount written() const noexcept {
        return written_;
    }
};

template <class Ops> class BasicAppendFile {
    std::filesystem::path path_;
    typename Ops::file_handle native_;
    ProcessIdentity process_;

  public:
    static BasicAppendFile open(const FolderPath &directory, const FileName &name) {
        return BasicAppendFile(directory.native() / name.native());
    }

    explicit BasicAppendFile(std::filesystem::path path)
        : path_(Ops::absolute(typename Ops::environment{}, path)), native_(Ops::open_append(path_)),
          process_(Ops::process()) {}

    BasicAppendFile(BasicAppendFile &&) noexcept = default;
    BasicAppendFile &operator=(BasicAppendFile &&) noexcept = default;
    BasicAppendFile(const BasicAppendFile &) = delete;
    BasicAppendFile &operator=(const BasicAppendFile &) = delete;

    void write(std::string_view record) {
        if (!native_) {
            throw InvalidFileUse(FileUseFault::closed);
        }
        if (process_ != Ops::process()) {
            throw InvalidFileUse(FileUseFault::inherited);
        }
        if (record.empty()) {
            return;
        }
        const auto requested = base::ByteCount::bytes(record.size());
        const auto written = Ops::append_once(native_, base::view_of(record));
        if (written != requested) {
            // Never retry the remainder: another process can append between calls.
            throw PartialAppend(IoSubject::file(path_), requested, written);
        }
    }

    // Native writes are unbuffered at the C++ stream layer. No durability
    // barrier is implied or requested by diagnostic draining.
    void flush() noexcept {}

    const std::filesystem::path &path() const noexcept {
        return path_;
    }
};

using AppendFile = BasicAppendFile<detail::NativeOperations>;
} // namespace gyldan::files
