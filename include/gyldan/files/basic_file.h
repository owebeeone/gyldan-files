#pragma once
#include <atomic>
#include <gyldan/files/diagnostics.h>
#include <gyldan/files/names.h>
#include <memory>
#include <mutex>
#include <optional>

namespace gyldan::files {
template <class Ops> class BasicFolder;
template <class Ops> class BasicFolders;
template <class Ops> class BasicMapping;

template <class Ops> class BasicFile {
    friend class BasicFolder<Ops>;
    template <class> friend class BasicMapping;

  public:
    struct State {
        typename Ops::file_handle native;
        IoSubject subject;
        FileAccess access;
        ProcessIdentity process;
        std::mutex sync_mutex;
        bool poisoned = false;
        log::Channel logger;

        explicit State(typename Ops::file_handle resource, IoSubject name, FileAccess mode,
                       log::Channel diagnostics)
            : native(std::move(resource)), subject(std::move(name)), access(mode),
              process(Ops::process()), logger(std::move(diagnostics)) {}
    };

  private:
    std::shared_ptr<State> state_;

    struct StatePin {};

    BasicFile(std::shared_ptr<State> state, StatePin) noexcept : state_(std::move(state)) {}

    explicit BasicFile(typename Ops::file_handle native, IoSubject subject, FileAccess access,
                       log::Channel logger = {})
        : state_(std::make_shared<State>(std::move(native), std::move(subject), access,
                                         std::move(logger))) {}

    State &checked() const {
        if (!state_) {
            throw InvalidFileUse(FileUseFault::closed);
        }
        if (state_->process != Ops::process()) {
            throw InvalidFileUse(FileUseFault::inherited);
        }
        return *state_;
    }

    void writable(State &state) const {
        if (state.poisoned) {
            throw InvalidFileUse(FileUseFault::sync_failed);
        }
        if (state.access != FileAccess::read_write) {
            throw InvalidFileUse(FileUseFault::read_only);
        }
    }

  public:
    BasicFile pin() const {
        static_cast<void>(checked());
        return BasicFile(state_, StatePin{});
    }

    log::Channel logger() const {
        return checked().logger;
    }

    BasicFile(BasicFile &&) noexcept = default;
    BasicFile &operator=(BasicFile &&) noexcept = default;
    BasicFile(const BasicFile &)
        requires Ops::copyable
    = default;
    BasicFile &operator=(const BasicFile &)
        requires Ops::copyable
    = default;
    BasicFile(const BasicFile &)
        requires(!Ops::copyable)
    = delete;
    BasicFile &operator=(const BasicFile &)
        requires(!Ops::copyable)
    = delete;

    static BasicFile holding(base::Bytes bytes)
        requires Ops::copyable
    {
        auto native = Ops::holding(std::move(bytes));
        return BasicFile(std::move(native), IoSubject::file("memory"), FileAccess::read_write);
    }

    // Return no length if the original name cannot be verified against this pin.
    std::optional<base::ByteCount> named_length() const
        requires requires(typename Ops::file_handle handle) { Ops::named_length(handle); }
    {
        return Ops::named_length(checked().native);
    }

    base::ByteCount length() const {
        auto &s = checked();
        return Ops::length(s.native);
    }

    base::Bytes read(base::ByteOffset at, base::ByteCount count) const {
        auto &s = checked();
        const auto end = at + count;
        (void)end;
        const auto total = detail::raw(Ops::length(s.native));
        const auto requested =
            detail::raw(at) >= total ? 0 : std::min(detail::raw(count), total - detail::raw(at));
        base::Bytes result(detail::size(base::ByteCount::bytes(requested)));
        std::uint64_t done = 0;
        while (done < requested) {
            const auto got =
                Ops::read(s.native, at + base::ByteCount::bytes(done),
                          std::span<std::uint8_t>(result).subspan(static_cast<std::size_t>(done)));
            if (got.is_zero()) {
                break;
            }
            done += detail::raw(got);
        }
        result.resize(static_cast<std::size_t>(done));
        return result;
    }

    void append(base::ByteView bytes) {
        auto &s = checked();
        std::lock_guard guard(s.sync_mutex);
        writable(s);
        if (!bytes.empty() && Ops::mapped(s.native)) {
            throw InvalidFileUse(FileUseFault::mapped);
        }
        const auto at = base::ByteOffset::at(detail::raw(Ops::length(s.native)));
        const auto end = at + base::ByteCount::bytes(bytes.size());
        (void)end;
        write_all(s, at, bytes, IoFault::append);
    }

    void write_at(base::ByteOffset at, base::ByteView bytes) {
        auto &s = checked();
        std::lock_guard guard(s.sync_mutex);
        writable(s);
        if (detail::raw(at + base::ByteCount::bytes(bytes.size())) >
            detail::raw(Ops::length(s.native))) {
            throw InvalidFileUse(FileUseFault::outside_length);
        }
        write_all(s, at, bytes, IoFault::write_at);
    }

    SyncReport sync() {
        auto &s = checked();
        std::lock_guard guard(s.sync_mutex);
        writable(s);
        GYLDAN_LOG_DEBUG(s.logger, "file.sync_requested", "file",
                         diagnostic_path(s.subject.path()->get()), "access", s.access);
        try {
            const auto result = Ops::sync_file(s.native);
            GYLDAN_LOG_DEBUG(s.logger, "file.sync_completed", "file",
                             diagnostic_path(s.subject.path()->get()), "route", result.route);
            return result;
        } catch (const IoError &error) {
            s.poisoned = true;
            GYLDAN_LOG_ERROR(s.logger, "file.sync_failed", "file",
                             diagnostic_path(s.subject.path()->get()), "access", s.access,
                             "os_error", error.code().value(), "error_category",
                             error.code().category().name());
            throw;
        }
    }

    void truncate(base::ByteCount count) {
        auto &s = checked();
        std::lock_guard guard(s.sync_mutex);
        if (s.access != FileAccess::read_write) {
            throw InvalidFileUse(FileUseFault::read_only);
        }
        if (count >= Ops::length(s.native)) {
            return;
        }
        if (Ops::mapped(s.native)) {
            throw InvalidFileUse(FileUseFault::mapped);
        }
        Ops::truncate(s.native, count);
        s.poisoned = false;
    }

    AllocationReport allocate(base::ByteCount count) {
        auto &s = checked();
        std::lock_guard guard(s.sync_mutex);
        writable(s);
        if (count < Ops::length(s.native)) {
            throw InvalidFileUse(FileUseFault::allocation_would_shrink);
        }
        if (Ops::mapped(s.native)) {
            throw InvalidFileUse(FileUseFault::mapped);
        }
        return Ops::allocate(s.native, count);
    }

    void make_read_only() {
        auto &s = checked();
        if (s.access != FileAccess::read_write) {
            throw InvalidFileUse(FileUseFault::read_only);
        }
        Ops::make_read_only(s.native);
    }

    PhysicalFile physical() const {
        return Ops::physical(checked().native);
    }

    NameCount names() const {
        return Ops::names(checked().native);
    }

    auto &faults() noexcept
        requires Ops::copyable
    {
        return Ops::faults(state_->native);
    }

    void fail_appends_beyond(base::ByteCount n)
        requires Ops::copyable
    {
        Ops::append_limit(checked().native, n);
    }

    void fail_writes_after(base::ByteCount n)
        requires Ops::copyable
    {
        faults().fail_after_bytes(IoFault::write_at, FailureOrdinal::at(1), n,
                                  std::make_error_code(std::errc::io_error));
    }

    void fail_syncs()
        requires Ops::copyable
    {
        faults().fail_always(IoFault::sync_file, std::make_error_code(std::errc::io_error));
    }

    void fail_allocations()
        requires Ops::copyable
    {
        faults().fail_always(IoFault::allocate,
                             std::make_error_code(std::errc::no_space_on_device));
    }

    void fail_make_read_only()
        requires Ops::copyable
    {
        faults().fail_always(IoFault::make_file_read_only,
                             std::make_error_code(std::errc::permission_denied));
    }

    void heal()
        requires Ops::copyable
    {
        faults().heal();
        Ops::clear_append_limit(checked().native);
    }

    base::Bytes bytes() const
        requires Ops::copyable
    {
        return Ops::bytes(checked().native);
    }

    base::Bytes durable_bytes() const
        requires Ops::copyable
    {
        return Ops::durable_bytes(checked().native);
    }

    auto crash_state() const
        requires Ops::copyable
    {
        return Ops::crash_state(checked().native);
    }

    auto trace() const
        requires Ops::copyable
    {
        return Ops::trace(checked().native);
    }

  private:
    static void write_all(State &s, base::ByteOffset at, base::ByteView bytes, IoFault operation) {
        std::size_t done = 0;
        GYLDAN_LOG_TRACE(s.logger, "file.write_requested", "file",
                         diagnostic_path(s.subject.path()->get()), "operation", operation, "access",
                         s.access, "offset", detail::raw(at), "length", bytes.size());
        try {
            while (done < bytes.size()) {
                const auto written = Ops::write(s.native, at + base::ByteCount::bytes(done),
                                                bytes.subspan(done), operation);
                if (written.is_zero()) {
                    throw IoError(operation, std::make_error_code(std::errc::io_error), s.subject);
                }
                done += static_cast<std::size_t>(detail::raw(written));
            }
        } catch (const IoError &error) {
            GYLDAN_LOG_ERROR(s.logger, "file.write_failed", "file",
                             diagnostic_path(s.subject.path()->get()), "operation", operation,
                             "access", s.access, "offset", detail::raw(at), "length", bytes.size(),
                             "bytes_written", done, "os_error", error.code().value(),
                             "error_category", error.code().category().name());
            throw;
        }
    }
};
} // namespace gyldan::files
