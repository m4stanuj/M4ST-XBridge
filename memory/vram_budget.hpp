#pragma once

#include <cstdint>

namespace xbridge::memory {

enum class MemoryPressure {
    Nominal = 0,
    Elevated = 1,
    Critical = 2,
    OverBudget = 3,
};

struct BudgetPolicy {
    double safe_budget_ratio = 0.85;
    double elevated_threshold = 0.75;
    double critical_threshold = 0.90;
    double min_fallback_budget_mb = 3400.0;
};

struct BudgetStatus {
    double effective_budget_mb = 0.0;
    double current_usage_mb = 0.0;
    double utilization_ratio = 0.0;
    MemoryPressure pressure = MemoryPressure::Nominal;
};

class VramBudgetController {
public:
    explicit VramBudgetController(BudgetPolicy policy = {});

    [[nodiscard]] BudgetStatus evaluate(double os_local_budget_mb, double current_local_usage_mb) const;
    [[nodiscard]] double recommended_streaming_headroom_mb(double os_local_budget_mb, double current_local_usage_mb) const;

private:
    BudgetPolicy policy_;
};

} // namespace xbridge::memory
