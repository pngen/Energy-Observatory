// Which records may be added up, what a provenance may claim, and exact arithmetic.
#include "framework.hpp"
#include "test_common.hpp"

#include <cstdint>
#include <limits>
#include <vector>

#include "eobsv/eobsv.hpp"

using namespace eobsv;

namespace {

const TimePoint kAt = TimePoint::from_epoch_seconds(1700000000);

struct Shape {
  std::uint64_t id = 1;
  std::uint64_t energy_generation = 1;
  std::uint64_t policy = 1;
  std::uint64_t epoch = 3;
  std::uint64_t source = 9;
  std::uint64_t source_generation = 2;
  std::uint64_t device = 1;
  std::uint64_t device_generation = 0;  // 0: not stated
  ObservationKind kind = ObservationKind::Measured;
};

EnergyRecord record(const Shape& s) {
  Provenance p{DeviceId(s.device), SourceRef{SourceId(s.source), SourceGeneration(s.source_generation), "nvml"},
               CoordinatorEpoch(s.epoch), s.kind, Confidence::High};
  p.at(kAt);
  EnergyAttribution a;
  a.workload = WorkloadId(5);
  a.request = RequestId(10);
  a.attempt = AttemptId(20);
  EnergyRecord r(EnergyRecordId(s.id), EnergyGeneration(s.energy_generation), PolicyGeneration(s.policy), a,
                 Millijoules(1000.0), p);
  r.component(EnergyComponent::UsefulWork);
  if (s.device_generation != 0) r.device_generation(DeviceGeneration(s.device_generation));
  return r;
}

Provenance derived() {
  Provenance p{DeviceId(1), SourceRef{SourceId(8), SourceGeneration(1), "aggregator"}, CoordinatorEpoch(3),
               ObservationKind::Derived, Confidence::High};
  p.at(kAt);
  p.add_input(ObservationId(1));
  return p;
}

WorkloadEnergySummary summary(const Shape& a, const Shape& b) {
  return WorkloadEnergySummary(WorkloadId(5), {record(a), record(b)}, derived());
}

Shape second(void (*change)(Shape&)) {
  Shape s;
  s.id = 2;
  change(s);
  return s;
}

EnergyRecord attributed(const EnergyAttribution& a) {
  return EnergyRecord(EnergyRecordId(1), EnergyGeneration(1), PolicyGeneration(1), a, Millijoules(1.0),
                      record(Shape{}).provenance());
}

}  // namespace

EOBSV_TEST(combination_counts_no_record_twice) {
  EOBSV_ASSERT_EQ(summary(Shape{}, second([](Shape&) {})).total().value(), 2000.0);
  EOBSV_ASSERT_THROWS(summary(Shape{}, Shape{}), InvalidIdentity);
  EOBSV_ASSERT_THROWS(sum_energy({record(Shape{}), record(Shape{})}), InvalidIdentity);
}

EOBSV_TEST(combination_keeps_generations_apart) {
  EOBSV_ASSERT_THROWS(summary(Shape{}, second([](Shape& s) { s.energy_generation = 2; })), GenerationMismatch);
  EOBSV_ASSERT_THROWS(summary(Shape{}, second([](Shape& s) { s.policy = 2; })), GenerationMismatch);
  EOBSV_ASSERT_THROWS(summary(Shape{}, second([](Shape& s) { s.epoch = 4; })), GenerationMismatch);
  EOBSV_ASSERT_THROWS(summary(Shape{}, second([](Shape& s) { s.source_generation = 3; })), GenerationMismatch);
  Shape one;
  one.device_generation = 1;
  EOBSV_ASSERT_THROWS(summary(one, second([](Shape& s) { s.device_generation = 2; })), GenerationMismatch);
}

EOBSV_TEST(combination_of_other_devices_and_sources_is_allowed) {
  Shape one;
  one.device_generation = 1;
  const auto s = summary(one, second([](Shape& o) { o.device = 2; o.device_generation = 7; o.source = 10; o.source_generation = 5; }));
  EOBSV_ASSERT_EQ(s.total().value(), 2000.0);
}

EOBSV_TEST(combination_keeps_synthetic_input_apart) {
  EOBSV_ASSERT_THROWS(summary(Shape{}, second([](Shape& s) { s.kind = ObservationKind::Synthetic; })), InvalidProvenance);
  Shape one;
  one.kind = ObservationKind::Synthetic;
  EOBSV_ASSERT_EQ(summary(one, second([](Shape& s) { s.kind = ObservationKind::Synthetic; })).total().value(), 2000.0);
}

EOBSV_TEST(combination_checks_what_was_set_later) {
  auto r = record(Shape{});
  r.active_duration(Milliseconds(2000.0));
  r.wall_duration(Milliseconds(1000.0));
  EOBSV_ASSERT_THROWS(WorkloadEnergySummary(WorkloadId(5), {r}, derived()), InvalidTime);
  auto w = record(Shape{});
  w.worker(WorkerId(0));
  EOBSV_ASSERT_THROWS(w.validate(), InvalidIdentity);
}

EOBSV_TEST(provenance_measured_has_no_inputs) {
  auto p = record(Shape{}).provenance();
  p.add_input(ObservationId(4));
  EOBSV_ASSERT_THROWS(p.validate(), InvalidProvenance);
}

EOBSV_TEST(provenance_inputs_are_concrete_and_other_observations) {
  Provenance p{DeviceId(1), SourceRef{SourceId(8), SourceGeneration(1), "aggregator"}, CoordinatorEpoch(3),
               ObservationKind::Derived, Confidence::High};
  p.at(kAt);
  p.add_input(ObservationId(0));
  EOBSV_ASSERT_THROWS(p.validate(), InvalidProvenance);
  EOBSV_ASSERT_THROWS(PowerObservation(ObservationId(1), ObservationGeneration(1), Watts(1.0), derived()), InvalidProvenance);
  EOBSV_ASSERT_EQ(PowerObservation(ObservationId(2), ObservationGeneration(1), Watts(1.0), derived()).value().value(), 1.0);
}

EOBSV_TEST(attribution_contradictions_are_rejected) {
  EnergyAttribution device;
  device.scope = EnergyScope::DeviceLevel;
  device.eligibility = EnergyEligibility::Unattributable;
  device.request = RequestId(1);
  EOBSV_ASSERT_THROWS(attributed(device), InvalidAttribution);
  EnergyAttribution work;
  work.workload = WorkloadId(5);
  work.eligibility = EnergyEligibility::Unattributable;
  EOBSV_ASSERT_THROWS(attributed(work), InvalidAttribution);
  work.eligibility = EnergyEligibility::Shared;
  work.request = RequestId(0);
  EOBSV_ASSERT_THROWS(attributed(work), InvalidAttribution);
  work.request = RequestId(1);
  EOBSV_ASSERT_EQ(attributed(work).energy().value(), 1.0);
  work.eligibility = static_cast<EnergyEligibility>(9);
  EOBSV_ASSERT_THROWS(attributed(work), InvalidEnum);
  work.eligibility = EnergyEligibility::Shared;
  work.scope = static_cast<EnergyScope>(9);
  EOBSV_ASSERT_THROWS(attributed(work), InvalidEnum);
}

EOBSV_TEST(interval_durations_are_not_cut) {
  const Interval iv(TimePoint::from_epoch_micros(1000000), TimePoint::from_epoch_micros(1001900));
  EOBSV_ASSERT_TRUE(iv.duration_ms().value() > 1.8999 && iv.duration_ms().value() < 1.9001);
  EOBSV_ASSERT_TRUE(iv.duration_us().value() > 1899.9 && iv.duration_us().value() < 1900.1);
}

EOBSV_TEST(evidence_age_is_exact_and_never_negative) {
  const Evidence ev{TimePoint::from_epoch_micros(1700000000000000)};
  EOBSV_ASSERT_TRUE(ev.stale_as_of(TimePoint::from_epoch_micros(1700000005000900), Milliseconds(5000.0)));
  EOBSV_ASSERT_FALSE(ev.stale_as_of(TimePoint::from_epoch_micros(1700000005000000), Milliseconds(5000.0)));
  EOBSV_ASSERT_THROWS(ev.stale_as_of(TimePoint::from_epoch_seconds(1600000000), Milliseconds(5000.0)), InvalidTime);
}

EOBSV_TEST(integer_quantities_never_wrap) {
  using SmallBytes = Quantity<unit::bytes, std::int32_t>;
  using UnsignedBytes = Quantity<unit::bytes, std::uint64_t>;
  EOBSV_ASSERT_THROWS(SmallBytes(std::int64_t{4294967298}), Overflow);
  EOBSV_ASSERT_THROWS(SmallBytes(3) * std::int64_t{4294967298}, Overflow);
  EOBSV_ASSERT_THROWS(UnsignedBytes(1) - UnsignedBytes(2), InvalidQuantity);
  EOBSV_ASSERT_THROWS(-UnsignedBytes(5), InvalidQuantity);
  EOBSV_ASSERT_THROWS(Tokens(std::numeric_limits<std::int64_t>::max()) * 2, Overflow);
  EOBSV_ASSERT_EQ((SmallBytes(std::int64_t{7}) * 3).value(), 21);
}
