// An ordinary DMW consumer links dmw::dmw only: it must be able to use the
// runtime API without including any Fast DDS header.

#include <cassert>

#include "dmw/clock.hpp"
#include "dmw/context.hpp"
#include "dmw/dynamic_value.hpp"
#include "dmw/extension_diagnostics.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/generic_conversion.hpp"
#include "dmw/generic_instance_key.hpp"
#include "dmw/generic_publisher.hpp"
#include "dmw/generic_subscriber.hpp"
#include "dmw/graph.hpp"
#include "dmw/graph_event.hpp"
#include "dmw/guard_condition.hpp"
#include "dmw/node.hpp"
#include "dmw/observability.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/parameter.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/timer.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_archive.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/type_schema.hpp"
#include "dmw/wait_set.hpp"

int main() {
    dmw::ContextOptions options;
    options.runtime_mode = dmw::RuntimeMode::DDS;
    auto context = dmw::Context::create(options);
    assert(context);
    assert(context.value()->runtime_mode() == dmw::RuntimeMode::DDS);
    assert(context.value()->domain_id() == 0);

    dmw::NodeOptions node_options;
    node_options.node_name = "installed_consumer";
    auto node = context.value()->create_node(node_options);
    assert(node);
    assert(node.value()->fully_qualified_name() == "/installed_consumer");
    dmw::ParameterChangeSet changes;
    assert(node.value()->declare_parameter(
        dmw::Parameter{"gain", dmw::ParameterValue::make_integer(2)}, {}, false, changes));
    const auto gain = node.value()->get_parameter("gain");
    assert(gain && gain.value().value.as_integer() == 2);

    auto clock = context.value()->create_clock(dmw::ClockType::Steady);
    assert(clock && clock.value()->now());
    // Note: `std::chrono::nanoseconds` has no implicit conversion from an
    // integer, so a zero period is spelled with the default-constructed
    // options (or an explicit `std::chrono::nanoseconds{...}`).
    auto timer = context.value()->create_timer(*clock.value(), dmw::TimerOptions{});
    assert(timer);
    const auto ready = timer.value()->is_ready();
    assert(ready && ready.value());

    auto wait_set = context.value()->create_wait_set();
    auto guard = context.value()->create_guard_condition();
    auto event = context.value()->create_graph_event();
    assert(wait_set && guard && event);
    const auto token = wait_set.value()->add(*guard.value());
    assert(token);
    assert(guard.value()->trigger());
    const auto signalled = wait_set.value()->wait(dmw::WaitTimeout::poll());
    assert(signalled);
    assert(signalled.value().status() == dmw::WaitStatus::Ready);
    assert(signalled.value().ready().front().detail_mask == dmw::kWaitableReadyBit);
    assert(wait_set.value()->remove(token.value()));

    const auto snapshot = context.value()->graph_snapshot();
    assert(snapshot);
    assert(snapshot.value().revision == context.value()->graph_revision().value());
    bool saw_local_node = false;
    for (const auto& graph_node : snapshot.value().nodes) {
        if (graph_node.node_name == "installed_consumer") saw_local_node = true;
    }
    assert(saw_local_node);

    // S2-11 / S2-12 / S2-13 public runtime-only surface (zero Fast DDS headers)
    const std::uint8_t sample_bytes[4] = {0x00, 0x01, 0x00, 0x00};
    auto owned = context.value()->make_owned_payload(dmw::ByteView{sample_bytes, 4});
    assert(owned && owned.value().size() == 4);

    auto res_tok = context.value()->prepare_type_resolution();
    assert(res_tok);
    assert(context.value()->interrupt_type_resolution(res_tok.value()));
    assert(context.value()->interrupt_type_resolutions());

    auto targets = context.value()->metric_targets(dmw::MetricKind::HistoryLatency);
    assert(targets && targets.value().empty());
    dmw::Gid dummy_gid{};
    dummy_gid.data[0] = 1;
    dmw::MetricQuery mq;
    mq.kind = dmw::MetricKind::DataCount;
    mq.target = dmw::MetricTarget::writer(dummy_gid).value();
    mq.aggregation = dmw::MetricAggregation::Raw;
    mq.bins = 0;
    auto snap = context.value()->query_statistics(mq);
    assert(snap && snap.value().availability == dmw::MetricAvailability::NotEnabled);
    const auto ext_diag = context.value()->extension_diagnostics();
    assert(ext_diag.metric_series_count == 0);

    assert(context.value()->shutdown());
    auto busy = context.value()->finalize();
    assert(!busy && busy.error().code() == dmw::ErrorCode::Busy);
    event.value().reset();
    guard.value().reset();
    wait_set.value().reset();
    timer.value().reset();
    clock.value().reset();
    node.value().reset();
    owned = dmw::Result<dmw::OwnedPayload>::failure(
        dmw::Error(dmw::ErrorCode::InvalidState, "released"));
    assert(context.value()->finalize());
    return 0;
}
