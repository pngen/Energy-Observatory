// Regression tests: attribution, partition reconciliation, time validation and unit coercion.
#include "framework.hpp"
#include "test_common.hpp"

#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "eobsv/eobsv.hpp"

namespace {

eobsv::Provenance measured() {
  eobsv::SourceRef ref{eotest::src(9), eobsv::SourceGeneration(2), "nvml"};
  eobsv::Provenance p{eobsv::DeviceId(1), ref, eobsv::CoordinatorEpoch(3),
                      eobsv::ObservationKind::Measured, eobsv::Confidence::High};
  p.at(eobsv::TimePoint::from_epoch_seconds(1700000000));
  return p;
}

eobsv::Provenance derived() {
  eobsv::SourceRef ref{eotest::src(9), eobsv::SourceGeneration(2), "aggregator"};
  eobsv::Provenance p{eobsv::DeviceId(1), ref, eobsv::CoordinatorEpoch(3),
                      eobsv::ObservationKind::Derived, eobsv::Confidence::High};
  p.at(eobsv::TimePoint::from_epoch_seconds(1700000000));
  p.add_input(eobsv::ObservationId(1));
  return p;
}

eobsv::EnergyRecord record(std::uint64_t id, eobsv::WorkloadId workload, double millijoules) {
  eobsv::EnergyAttribution a;
  a.workload = workload;
  a.request = eobsv::RequestId(10);
  a.attempt = eobsv::AttemptId(20);
  return eobsv::EnergyRecord(eobsv::EnergyRecordId(id), eobsv::EnergyGeneration(1),
                             eobsv::PolicyGeneration(1), a, eobsv::Millijoules(millijoules),
                             measured());
}

eobsv::EnergyRecord record(std::uint64_t id, eobsv::WorkloadId workload, double millijoules,
                           eobsv::EnergyComponent component) {
  auto r = record(id, workload, millijoules);
  r.component(component);
  return r;
}

// Whether WorkloadEnergySummary::useful_fraction() promises not to throw.
bool useful_fraction_is_noexcept() {
  return noexcept(std::declval<const eobsv::WorkloadEnergySummary&>().useful_fraction());
}

}  // namespace

// A workload summary aggregates that workload's records only.
EOBSV_TEST(regression_summary_rejects_other_workloads_records) {
  const eobsv::WorkloadId w1(1);
  const eobsv::WorkloadId w2(2);
  std::vector<eobsv::EnergyRecord> rs{
      record(1, w1, 1000.0, eobsv::EnergyComponent::UsefulWork),
      record(2, w2, 5000.0, eobsv::EnergyComponent::UsefulWork),
  };
  EOBSV_ASSERT_THROWS(eobsv::WorkloadEnergySummary(w1, rs, derived()), eobsv::InvalidAttribution);
}

// useful_fraction() reports a record without a component instead of terminating the process.
EOBSV_TEST(regression_useful_fraction_reports_missing_component) {
  const eobsv::WorkloadId w(1);
  std::vector<eobsv::EnergyRecord> rs{record(1, w, 1000.0)};
  eobsv::WorkloadEnergySummary s(w, rs, derived());
  EOBSV_ASSERT_FALSE(useful_fraction_is_noexcept());
  if constexpr (!noexcept(std::declval<const eobsv::WorkloadEnergySummary&>().useful_fraction())) {
    EOBSV_ASSERT_THROWS(s.useful_fraction(), eobsv::InvalidAttribution);
  }
}

// A partition whose buckets sum to the total reconciles even when floating-point summation in
// a different order rounds differently.
EOBSV_TEST(regression_partition_reconciles_fractional_energy) {
  const eobsv::WorkloadId w(1);
  std::vector<eobsv::EnergyRecord> rs{
      record(1, w, 0.1, eobsv::EnergyComponent::Execution),
      record(2, w, 0.1, eobsv::EnergyComponent::Transfer),
      record(3, w, 0.4, eobsv::EnergyComponent::Execution),
  };
  const auto totals = eobsv::partition_by_component(rs);
  EOBSV_ASSERT_TRUE(totals.total.value() > 0.6 - 1e-12 && totals.total.value() < 0.6 + 1e-12);
  EOBSV_ASSERT_TRUE(totals.transfer.value() > 0.1 - 1e-12 && totals.transfer.value() < 0.1 + 1e-12);
  auto bad = totals;
  bad.total = eobsv::Millijoules(0.7);
  EOBSV_ASSERT_THROWS(bad.reconcile(), eobsv::InvalidQuantity);
}

// A reversed interval is rejected at any resolution (its duration would not be representable).
EOBSV_TEST(regression_subsecond_reversed_interval_rejected) {
  EOBSV_ASSERT_THROWS(eobsv::Interval(eobsv::TimePoint::from_epoch_millis(1500),
                                      eobsv::TimePoint::from_epoch_millis(1000)),
                      eobsv::InvalidTime);
  const eobsv::Interval iv(eobsv::TimePoint::from_epoch_millis(1000),
                           eobsv::TimePoint::from_epoch_millis(1500));
  EOBSV_ASSERT_EQ(iv.duration_ms().value(), 500.0);
}

// An out-of-range timestamp is rejected before it is converted to clock ticks (the conversion
// would overflow).
EOBSV_TEST(regression_out_of_range_timestamp_rejected_without_overflow) {
  const std::int64_t huge = std::numeric_limits<std::int64_t>::max();
  EOBSV_ASSERT_THROWS(eobsv::TimePoint::from_epoch_seconds(huge), eobsv::InvalidTime);
  EOBSV_ASSERT_THROWS(eobsv::TimePoint::from_epoch_millis(huge), eobsv::InvalidTime);
  EOBSV_ASSERT_THROWS(eobsv::TimePoint::from_epoch_micros(huge), eobsv::InvalidTime);
  EOBSV_ASSERT_THROWS(eobsv::TimePoint::from_epoch_seconds(eobsv::kMaxTimestampSeconds + 1), eobsv::InvalidTime);
  EOBSV_ASSERT_EQ(eobsv::TimePoint::from_epoch_seconds(1700000000).seconds_since_epoch(), 1700000000LL);
}

// A timestamp before the epoch is rejected at any resolution.
EOBSV_TEST(regression_subsecond_pre_epoch_timestamp_rejected) {
  EOBSV_ASSERT_THROWS(eobsv::TimePoint::from_epoch_millis(-1), eobsv::InvalidTime);
  EOBSV_ASSERT_THROWS(eobsv::TimePoint::from_epoch_micros(-1), eobsv::InvalidTime);
  EOBSV_ASSERT_EQ(eobsv::TimePoint::from_epoch_millis(0).milliseconds_since_epoch(), 0LL);
}

// A timestamp half a millisecond past the stated interval lies outside it.
EOBSV_TEST(regression_timestamp_just_outside_interval_rejected) {
  auto p = measured();
  p.interval(eobsv::Interval(eobsv::TimePoint::from_epoch_seconds(1000),
                             eobsv::TimePoint::from_epoch_seconds(1001)));
  p.at(eobsv::TimePoint::from_epoch_micros(1001000500LL));
  EOBSV_ASSERT_THROWS(p.validate(), eobsv::InvalidProvenance);
}

// A temperature below absolute zero is physically impossible.
EOBSV_TEST(regression_celsius_below_absolute_zero_rejected) {
  EOBSV_ASSERT_THROWS(eobsv::Celsius(-300.0), eobsv::InvalidQuantity);
  const eobsv::Celsius zero = eobsv::to_celsius(eobsv::Kelvin(0.0));
  EOBSV_ASSERT_TRUE(eobsv::to_kelvin(zero).value() >= 0.0);
  const eobsv::Celsius cold(-40.0);
  EOBSV_ASSERT_TRUE(cold.value() < 0.0);
}

// Scaling an integer quantity never silently truncates the scale factor.
EOBSV_TEST(regression_integer_quantity_scale_not_truncated) {
  EOBSV_ASSERT_THROWS(eobsv::Tokens(1000) * 0.9, eobsv::InvalidQuantity);
  EOBSV_ASSERT_THROWS(eobsv::Bytes(7) / 2.5, eobsv::InvalidQuantity);
  EOBSV_ASSERT_EQ((eobsv::Bytes(10) * 2.0).value(), 20);
  EOBSV_ASSERT_EQ((eobsv::Tokens(3) * 2).value(), 6);
  EOBSV_ASSERT_EQ((eobsv::Watts(10.0) * 0.5).value(), 5.0);
}
