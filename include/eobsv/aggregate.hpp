#pragma once

#include <chrono>
#include <map>
#include <ratio>
#include <set>
#include <variant>
#include <vector>

#include "eobsv/energy.hpp"
#include "eobsv/errors.hpp"
#include "eobsv/provenance.hpp"
#include "eobsv/units.hpp"

namespace eobsv {

struct ComponentTotals {
  Millijoules execution{0};
  Millijoules transfer{0};
  Millijoules memory{0};
  Millijoules retry{0};
  Millijoules recovery{0};
  Millijoules residency{0};
  Millijoules idle_background{0};
  Millijoules overhead{0};
  Millijoules waste{0};
  Millijoules useful_work{0};
  Millijoules total{0};

  void reconcile() const {
    Millijoules acc{0};
    for (const Millijoules& m : {execution, transfer, memory, retry, recovery, residency, idle_background, overhead, waste, useful_work}) {
      acc = acc + m;
    }
    // The buckets and the total sum the same non-negative values in different orders, so they
    // may differ by floating-point rounding only; anything beyond that does not reconcile.
    const double diff = acc.value() > total.value() ? acc.value() - total.value() : total.value() - acc.value();
    const double scale = acc.value() > total.value() ? acc.value() : total.value();
    if (diff > 1e-9 * (scale > 1.0 ? scale : 1.0)) {
      throw InvalidQuantity("energy partition does not reconcile with total");
    }
  }
};

// Whether adding up these records says something true. Throws when one of them is invalid as it stands
// (its optional facets are set after construction), appears twice, or describes another state of the
// same thing than the others, and when generated input is mixed with physical telemetry.
inline void require_combinable(const std::vector<EnergyRecord>& records) {
  std::set<EnergyRecordId> seen;
  std::map<DeviceId, DeviceGeneration> devices;
  std::map<SourceId, SourceGeneration> sources;
  for (const auto& r : records) {
    r.validate();
    if (!seen.insert(r.id()).second) throw InvalidIdentity("energy record appears more than once");
    const auto& first = records.front();
    if (r.generation() != first.generation() || r.policy() != first.policy()) {
      throw GenerationMismatch("records under different energy or policy generations cannot be combined");
    }
    const Provenance& p = r.provenance();
    if (p.epoch().has_value() && first.provenance().epoch().has_value() && p.epoch() != first.provenance().epoch()) {
      throw GenerationMismatch("records of different coordinator epochs cannot be combined");
    }
    if (p.device().has_value() && r.device_generation() &&
        devices.emplace(p.device(), *r.device_generation()).first->second != *r.device_generation()) {
      throw GenerationMismatch("records of different generations of one device cannot be combined");
    }
    if (p.source().source_id.has_value() &&
        sources.emplace(p.source().source_id, p.source().source_generation).first->second != p.source().source_generation) {
      throw GenerationMismatch("records of different generations of one source cannot be combined");
    }
    if ((p.kind() == ObservationKind::Synthetic) != (first.provenance().kind() == ObservationKind::Synthetic)) {
      throw InvalidProvenance("SYNTHETIC records cannot be combined with physical ones");
    }
  }
}

inline ComponentTotals partition_by_component(const std::vector<EnergyRecord>& records) {
  require_combinable(records);
  ComponentTotals totals;
  for (const auto& r : records) {
    if (!r.component().has_value()) {
      throw InvalidAttribution("record lacks an energy component; cannot partition");
    }
    const auto& e = r.energy();
    switch (*r.component()) {
      case EnergyComponent::Execution:      totals.execution = totals.execution + e; break;
      case EnergyComponent::Transfer:       totals.transfer = totals.transfer + e; break;
      case EnergyComponent::Memory:         totals.memory = totals.memory + e; break;
      case EnergyComponent::Retry:          totals.retry = totals.retry + e; break;
      case EnergyComponent::Recovery:       totals.recovery = totals.recovery + e; break;
      case EnergyComponent::Residency:      totals.residency = totals.residency + e; break;
      case EnergyComponent::IdleBackground: totals.idle_background = totals.idle_background + e; break;
      case EnergyComponent::Overhead:       totals.overhead = totals.overhead + e; break;
      case EnergyComponent::Waste:          totals.waste = totals.waste + e; break;
      case EnergyComponent::UsefulWork:     totals.useful_work = totals.useful_work + e; break;
    }
    totals.total = totals.total + e;
  }
  totals.reconcile();
  return totals;
}

inline Millijoules sum_energy(const std::vector<EnergyRecord>& records) {
  require_combinable(records);
  Millijoules acc{0};
  for (const auto& r : records) acc = acc + r.energy();
  return acc;
}

class WorkloadEnergySummary {
 public:
  WorkloadEnergySummary(WorkloadId workload, std::vector<EnergyRecord> records, Provenance provenance)
      : workload_(workload), records_(std::move(records)), provenance_(std::move(provenance)) {
    if (!workload_.has_value()) throw InvalidIdentity("workload id is null");
    if (provenance_.kind() != ObservationKind::Derived) {
      throw InvalidProvenance("aggregate summary must be classified DERIVED");
    }
    provenance_.validate();
    require_combinable(records_);
    recompute();
  }

  const WorkloadId& workload() const noexcept { return workload_; }
  const std::vector<EnergyRecord>& records() const noexcept { return records_; }
  const Provenance& provenance() const noexcept { return provenance_; }
  Millijoules total() const noexcept { return total_; }
  ComponentTotals partition() const { return partition_by_component(records_); }
  // Throws InvalidAttribution when a record lacks a component (the partition is undefined).
  double useful_fraction() const {
    const auto p = partition_by_component(records_);
    if (total_.value() == 0.0) return 0.0;
    return p.useful_work.value() / total_.value();
  }
  const std::map<RequestId, Millijoules>& by_request() const noexcept { return by_request_; }
  const std::map<PhaseId, Millijoules>& by_phase() const noexcept { return by_phase_; }
  std::size_t attempt_count() const noexcept { return attempts_; }
  std::size_t retry_count() const noexcept { return retries_; }
  Millijoules pre_failure_energy() const noexcept { return pre_failure_; }
  Millijoules retry_energy() const noexcept { return retry_; }
  Millijoules recovery_energy() const noexcept { return recovery_; }

 private:
  void recompute() {
    total_ = Millijoules{0};
    attempts_ = 0;
    retries_ = 0;
    for (const auto& r : records_) {
      total_ = total_ + r.energy();
      const auto& a = r.attribution();
      if (a.scope != EnergyScope::WorkloadAttributed) {
        throw InvalidAttribution("workload summary contains a non-workload record");
      }
      if (a.workload != workload_) {
        throw InvalidAttribution("workload summary contains another workload's record");
      }
      if (a.request.has_value()) by_request_[*a.request] = by_request_[*a.request] + r.energy();
      if (a.phase.has_value()) by_phase_[*a.phase] = by_phase_[*a.phase] + r.energy();
      if (a.attempt.has_value()) {
        ++attempts_;
        if (a.is_retry) { ++retries_; retry_ = retry_ + r.energy(); }
        if (a.is_recovery) recovery_ = recovery_ + r.energy();
        if (a.pre_failure) pre_failure_ = pre_failure_ + r.energy();
      }
    }
  }

  WorkloadId workload_;
  std::vector<EnergyRecord> records_;
  Provenance provenance_;
  Millijoules total_{0};
  std::map<RequestId, Millijoules> by_request_;
  std::map<PhaseId, Millijoules> by_phase_;
  std::size_t attempts_ = 0;
  std::size_t retries_ = 0;
  Millijoules pre_failure_{0};
  Millijoules retry_{0};
  Millijoules recovery_{0};
};

struct Evidence {
  TimePoint observed_at;
  // Throws InvalidTime for evidence from after `now`: that is no proof of anything current.
  bool stale_as_of(TimePoint now, Milliseconds max_age) const {
    const auto age = now.time_point() - observed_at.time_point();
    if (age < SysClock::duration::zero()) throw InvalidTime("evidence was observed after the time it is judged at");
    return std::chrono::duration<double, std::milli>(age).count() > max_age.value();
  }
};

}  // namespace eobsv
