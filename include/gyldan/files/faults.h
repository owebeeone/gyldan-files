#pragma once
#include <gyldan/files/types.h>
#include <map>
#include <mutex>

namespace gyldan::files {
class FaultSchedule {
    struct Rule {
        std::uint64_t ordinal = 0;
        std::uint64_t seen = 0;
        std::error_code code;
        std::optional<base::ByteCount> cutoff;
    };

    std::map<IoFault, Rule> rules_;
    mutable std::mutex mutex_;

  public:
    struct Decision {
        std::error_code code;
        std::optional<base::ByteCount> cutoff;
    };

    void fail_on(IoFault operation, FailureOrdinal ordinal, std::error_code code) {
        std::lock_guard guard(mutex_);
        rules_[operation] = {base::NumberAccess::raw(ordinal), 0, code, {}};
    }

    void fail_after_bytes(IoFault operation, FailureOrdinal ordinal, base::ByteCount cutoff,
                          std::error_code code) {
        if (operation != IoFault::read && operation != IoFault::append &&
            operation != IoFault::write_at) {
            throw InvalidFaultPlan(FaultPlanFault::byte_cutoff_not_applicable);
        }
        std::lock_guard guard(mutex_);
        rules_[operation] = {base::NumberAccess::raw(ordinal), 0, code, cutoff};
    }

    void fail_always(IoFault operation, std::error_code code) {
        std::lock_guard guard(mutex_);
        rules_[operation] = {0, 0, code, {}};
    }

    void heal() noexcept {
        std::lock_guard guard(mutex_);
        rules_.clear();
    }

    Decision next(IoFault operation) {
        std::lock_guard guard(mutex_);
        const auto found = rules_.find(operation);
        if (found == rules_.end()) {
            return {};
        }
        auto &rule = found->second;
        ++rule.seen;
        if (rule.ordinal == 0 || rule.ordinal == rule.seen) {
            return {rule.code, rule.cutoff};
        }
        return {};
    }
};
} // namespace gyldan::files
