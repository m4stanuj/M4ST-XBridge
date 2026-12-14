#include "memory/vram_budget.hpp"

#include <algorithm>

namespace xbridge::memory {

VramBudgetController::VramBudgetController(BudgetPolicy policy)
    : policy_(policy) {}

BudgetStatus VramBudgetController::evaluate(double os_local_budget_mb, double current_local_usage_mb) const {
    BudgetStatus status{};
    const double base_budget = os_local_budget_mb > 1.0 ? os_local_budget_mb : policy_.min_fallback_budget_mb;
    status.effective_budget_mb = base_budget * policy_.safe_budget_ratio;
    status.current_usage_mb = std::max(0.0, current_local_usage_mb);
    status.utilization_ratio = status.effective_budget_mb > 0.0
        ? (status.current_usage_mb / status.effective_budget_mb)
        : 1.0;

    if (status.utilization_ratio >= 1.0) {
        status.pressure = MemoryPressure::OverBudget;
    } else if (status.utilization_ratio >= policy_.critical_threshold) {
        status.pressure = MemoryPressure::Critical;
    } else if (status.utilization_ratio >= policy_.elevated_threshold) {
        status.pressure = MemoryPressure::Elevated;
    } else {
        status.pressure = MemoryPressure::Nominal;
    }
    return status;
}

double VramBudgetController::recommended_streaming_headroom_mb(double os_local_budget_mb, double current_local_usage_mb) const {
    const auto st = evaluate(os_local_budget_mb, current_local_usage_mb);
    return std::max(0.0, st.effective_budget_mb - st.current_usage_mb);
}

} // namespace xbridge::memory
