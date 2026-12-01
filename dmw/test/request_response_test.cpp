#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include "impl/response.hpp"

namespace {

eprosima::fastdds::dds::InstanceHandle_t make_handle(
    std::uint8_t participant_id, std::uint8_t entity_id = 15) {
    eprosima::fastdds::dds::InstanceHandle_t handle;
    for (std::size_t index = 0; index < 12; ++index) handle.value[index] = participant_id;
    handle.value[12] = 0;
    handle.value[13] = 0;
    handle.value[14] = 0;
    handle.value[15] = entity_id;
    return handle;
}

std::array<std::uint8_t, 16> guid_bytes(const eprosima::fastrtps::rtps::GUID_t& guid) {
    std::array<std::uint8_t, 16> out{};
    for (std::size_t i = 0; i < 12; ++i) out[i] = guid.guidPrefix.value[i];
    for (std::size_t i = 0; i < 4; ++i) out[12 + i] = guid.entityId.value[i];
    return out;
}

class CountingWakeObserver final : public dmw::impl::LogicalWaitObserver {
public:
    void wake() noexcept override { count.fetch_add(1, std::memory_order_relaxed); }
    std::atomic<int> count{0};
};

void test_ros2_availability_fallback_and_ambiguity() {
    auto graph = std::make_shared<dmw::impl::DiscoveryGraph>();
    dmw::impl::RequestState state(
        graph, "rq/svcRequest", "ReqType", "rr/svcReply", "RespType",
        /*require_node_association=*/true);
    auto observer = std::make_shared<CountingWakeObserver>();
    state.set_wake_observer(observer);

    const auto req1_h = make_handle(10, 0x04);
    const auto resp1_h = make_handle(10, 0x03);
    const auto req2_h = make_handle(10, 0x14);
    const auto resp2_h = make_handle(10, 0x13);
    const auto req1 = eprosima::fastrtps::rtps::iHandle2GUID(req1_h);
    const auto resp1 = eprosima::fastrtps::rtps::iHandle2GUID(resp1_h);
    const auto req2 = eprosima::fastrtps::rtps::iHandle2GUID(req2_h);
    const auto resp2 = eprosima::fastrtps::rtps::iHandle2GUID(resp2_h);
    const auto prefix = req1.guidPrefix;

    graph->apply_participant(prefix, dmw::impl::DiscoveryChange::Added);
    graph->apply_endpoint(
        req1, dmw::impl::EndpointKind::Reader, "rq/svcRequest", "ReqType",
        dmw::impl::DiscoveryChange::Added);
    graph->apply_endpoint(
        resp1, dmw::impl::EndpointKind::Writer, "rr/svcReply", "RespType",
        dmw::impl::DiscoveryChange::Added);

    // Not matched yet -> unavailable.
    assert(!state.is_available());

    // Match both unique endpoints while metadata is Absent -> structural fallback succeeds (§3.5.6).
    state.observe_request_reader(req1_h, 1);
    assert(observer->count.load() == 1);
    assert(!state.is_available());
    state.observe_response_writer(resp1_h, 1);
    assert(observer->count.load() == 2);
    assert(state.is_available());

    // Explicit PresentEmpty metadata is a metadata-present fact -> MUST NOT fall back!
    graph->apply_remote_nodes(prefix, {});
    assert(graph->remote_metadata_status(prefix) == dmw::impl::RemoteMetadataStatus::PresentEmpty);
    assert(!state.is_available());

    // Conflict metadata (duplicate node identity) -> MUST NOT fall back!
    dmw::impl::RemoteNodeRecord dup1{"/", "dup", {guid_bytes(req1)}, {guid_bytes(resp1)}};
    dmw::impl::RemoteNodeRecord dup2{"/", "dup", {}, {}};
    graph->apply_remote_nodes(prefix, {dup1, dup2});
    assert(graph->remote_metadata_status(prefix) == dmw::impl::RemoteMetadataStatus::Conflict);
    assert(!state.is_available());

    // PresentValid with endpoints split across two different Nodes -> MUST NOT be available!
    dmw::impl::RemoteNodeRecord node_a{"/", "node_a", {guid_bytes(req1)}, {}};
    dmw::impl::RemoteNodeRecord node_b{"/", "node_b", {}, {guid_bytes(resp1)}};
    graph->apply_remote_nodes(prefix, {node_a, node_b});
    assert(graph->remote_metadata_status(prefix) == dmw::impl::RemoteMetadataStatus::PresentValid);
    assert(!state.is_available());

    // PresentValid with same Node owning both matched endpoints -> available!
    node_a.writer_gids = {guid_bytes(resp1)};
    graph->apply_remote_nodes(prefix, {node_a});
    assert(state.is_available());

    // QoS compatibility isolation: Node A owns req1 (matched) + resp1 (UNMATCHED);
    // Node B owns req2 (UNMATCHED) + resp2 (matched). Neither Node has both matched!
    graph->apply_endpoint(
        req2, dmw::impl::EndpointKind::Reader, "rq/svcRequest", "ReqType",
        dmw::impl::DiscoveryChange::Added);
    graph->apply_endpoint(
        resp2, dmw::impl::EndpointKind::Writer, "rr/svcReply", "RespType",
        dmw::impl::DiscoveryChange::Added);
    dmw::impl::RemoteNodeRecord full_a{"/", "node_a", {guid_bytes(req1)}, {guid_bytes(resp1)}};
    dmw::impl::RemoteNodeRecord full_b{"/", "node_b", {guid_bytes(req2)}, {guid_bytes(resp2)}};
    graph->apply_remote_nodes(prefix, {full_a, full_b});
    state.observe_response_writer(resp1_h, -1);
    state.observe_response_writer(resp2_h, 1);
    assert(!state.is_available());
    // Matching req2 completes Node B -> available!
    state.observe_request_reader(req2_h, 1);
    assert(state.is_available());

    // Role ambiguity under Absent metadata on a fresh participant:
    // 2 request readers + 1 response writer -> MUST NOT trigger structural fallback!
    auto ambig_graph = std::make_shared<dmw::impl::DiscoveryGraph>();
    dmw::impl::RequestState ambig_state(
        ambig_graph, "rq/svcRequest", "ReqType", "rr/svcReply", "RespType",
        /*require_node_association=*/true);
    const auto a_req1_h = make_handle(20, 0x04);
    const auto a_req2_h = make_handle(20, 0x14);
    const auto a_resp1_h = make_handle(20, 0x03);
    const auto a_req1 = eprosima::fastrtps::rtps::iHandle2GUID(a_req1_h);
    const auto a_req2 = eprosima::fastrtps::rtps::iHandle2GUID(a_req2_h);
    const auto a_resp1 = eprosima::fastrtps::rtps::iHandle2GUID(a_resp1_h);
    ambig_graph->apply_participant(a_req1.guidPrefix, dmw::impl::DiscoveryChange::Added);
    ambig_graph->apply_endpoint(
        a_req1, dmw::impl::EndpointKind::Reader, "rq/svcRequest", "ReqType",
        dmw::impl::DiscoveryChange::Added);
    ambig_graph->apply_endpoint(
        a_req2, dmw::impl::EndpointKind::Reader, "rq/svcRequest", "ReqType",
        dmw::impl::DiscoveryChange::Added);
    ambig_graph->apply_endpoint(
        a_resp1, dmw::impl::EndpointKind::Writer, "rr/svcReply", "RespType",
        dmw::impl::DiscoveryChange::Added);
    ambig_state.observe_request_reader(a_req1_h, 1);
    ambig_state.observe_response_writer(a_resp1_h, 1);
    assert(!ambig_state.is_available());
    // Removing the duplicate reader restores strict 1-per-role uniqueness -> available!
    ambig_graph->apply_endpoint(
        a_req2, dmw::impl::EndpointKind::Reader, "rq/svcRequest", "ReqType",
        dmw::impl::DiscoveryChange::Removed);
    assert(ambig_state.is_available());
    // Removing participant immediately makes it unavailable.
    ambig_graph->apply_participant(a_req1.guidPrefix, dmw::impl::DiscoveryChange::Removed);
    assert(!ambig_state.is_available());
}

void test_response_state_shutdown_wake() {
    auto graph = std::make_shared<dmw::impl::DiscoveryGraph>();
    auto state = std::make_shared<dmw::impl::ResponseState>(graph);
    const auto reader = eprosima::fastrtps::rtps::iHandle2GUID(make_handle(30, 0x04));
    graph->apply_participant(reader.guidPrefix, dmw::impl::DiscoveryChange::Added);
    graph->apply_endpoint(
        reader, dmw::impl::EndpointKind::Reader, "rr/svc", "RespType",
        dmw::impl::DiscoveryChange::Added);

    dmw::impl::ResponseState::TargetStatus status{
        dmw::impl::ResponseState::TargetStatus::TimedOut};
    const auto start = std::chrono::steady_clock::now();
    std::thread waiter([&] {
        status = state->wait_for_target(
            reader, std::chrono::steady_clock::now() + std::chrono::seconds(5));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    state->notify_shutdown();
    waiter.join();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    assert(status == dmw::impl::ResponseState::TargetStatus::Shutdown);
    assert(elapsed.count() < 500);
}

}  // namespace

int main() {
    const auto participant_a_req = make_handle(1, 0x04);
    const auto participant_a_resp = make_handle(1, 0x03);
    const auto participant_b_resp = make_handle(2, 0x03);
    dmw::impl::RequestState local_state;
    local_state.observe_request_reader(participant_a_req, 1);
    local_state.observe_response_writer(participant_b_resp, 1);
    assert(!local_state.is_available());
    local_state.observe_response_writer(participant_a_resp, 1);
    assert(local_state.is_available());

    const auto request_reader = eprosima::fastrtps::rtps::iHandle2GUID(participant_a_req);
    const auto response_writer = eprosima::fastrtps::rtps::iHandle2GUID(participant_a_resp);
    const auto prefix = request_reader.guidPrefix;
    auto graph = std::make_shared<dmw::impl::DiscoveryGraph>();
    dmw::impl::RequestState request_state(graph, "rq", "RequestType", "rs", "ResponseType");
    request_state.observe_request_reader(participant_a_req, 1);
    request_state.observe_response_writer(participant_a_resp, 1);
    assert(!request_state.is_available());
    graph->apply_participant(prefix, dmw::impl::DiscoveryChange::Added);
    graph->apply_endpoint(
        request_reader, dmw::impl::EndpointKind::Reader, "rq", "RequestType",
        dmw::impl::DiscoveryChange::Added);
    assert(!request_state.is_available());
    graph->apply_endpoint(
        response_writer, dmw::impl::EndpointKind::Writer, "rs", "ResponseType",
        dmw::impl::DiscoveryChange::Added);
    assert(request_state.is_available());
    graph->apply_endpoint(
        response_writer, dmw::impl::EndpointKind::Writer, "rs", "ResponseType",
        dmw::impl::DiscoveryChange::Removed);
    assert(!request_state.is_available());
    graph->apply_endpoint(
        response_writer, dmw::impl::EndpointKind::Writer, "rs", "ResponseType",
        dmw::impl::DiscoveryChange::Added);
    assert(graph->health() == dmw::impl::DiscoveryHealth::Unavailable);

    auto response_graph = std::make_shared<dmw::impl::DiscoveryGraph>();
    auto response_state = std::make_shared<dmw::impl::ResponseState>(response_graph);
    response_state->subscribe_to_graph();
    const auto reader = make_handle(3, 0x04);
    const auto reader_guid = eprosima::fastrtps::rtps::iHandle2GUID(reader);
    response_graph->apply_participant(reader_guid.guidPrefix, dmw::impl::DiscoveryChange::Added);
    response_graph->apply_endpoint(
        reader_guid, dmw::impl::EndpointKind::Reader, "rr", "ResponseType",
        dmw::impl::DiscoveryChange::Added);
    response_state->observe_reader(reader, 1);
    assert(
        response_state->wait_for_target(reader_guid, std::chrono::steady_clock::now()) ==
        dmw::impl::ResponseState::TargetStatus::Ready);
    response_graph->apply_endpoint(
        reader_guid, dmw::impl::EndpointKind::Reader, "rr", "ResponseType",
        dmw::impl::DiscoveryChange::Removed);
    assert(
        response_state->check_target(reader_guid) ==
        dmw::impl::ResponseState::TargetStatus::Removed);

    auto wake_graph = std::make_shared<dmw::impl::DiscoveryGraph>();
    auto wake_state = std::make_shared<dmw::impl::ResponseState>(wake_graph);
    wake_state->subscribe_to_graph();
    const auto wake_reader = eprosima::fastrtps::rtps::iHandle2GUID(make_handle(4, 0x04));
    wake_graph->apply_participant(wake_reader.guidPrefix, dmw::impl::DiscoveryChange::Added);
    wake_graph->apply_endpoint(
        wake_reader, dmw::impl::EndpointKind::Reader, "rr", "ResponseType",
        dmw::impl::DiscoveryChange::Added);
    dmw::impl::ResponseState::TargetStatus status{dmw::impl::ResponseState::TargetStatus::TimedOut};
    std::thread waiter([&] {
        status = wake_state->wait_for_target(
            wake_reader, std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    wake_graph->apply_endpoint(
        wake_reader, dmw::impl::EndpointKind::Reader, "rr", "ResponseType",
        dmw::impl::DiscoveryChange::Removed);
    waiter.join();
    assert(status == dmw::impl::ResponseState::TargetStatus::Removed);

    auto subscription_graph = std::make_shared<dmw::impl::DiscoveryGraph>();
    std::uint64_t observed_revision = 0;
    auto subscription = subscription_graph->subscribe([&](std::uint64_t revision) {
        assert(revision > observed_revision);
        observed_revision = revision;
    });
    subscription_graph->apply_participant(prefix, dmw::impl::DiscoveryChange::Added);
    subscription.close_and_drain();
    subscription_graph->apply_participant(prefix, dmw::impl::DiscoveryChange::Removed);
    assert(observed_revision == 1);
    auto failing_subscription = subscription_graph->subscribe([](std::uint64_t) { throw 1; });
    const auto failure_reader = eprosima::fastrtps::rtps::iHandle2GUID(make_handle(9, 0x04));
    subscription_graph->apply_endpoint(
        failure_reader, dmw::impl::EndpointKind::Reader, "rq", "RequestType",
        dmw::impl::DiscoveryChange::Added);
    assert(subscription_graph->health() == dmw::impl::DiscoveryHealth::Unavailable);

    test_ros2_availability_fallback_and_ambiguity();
    test_response_state_shutdown_wake();
    return 0;
}
