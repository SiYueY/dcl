#include <cassert>
#include <atomic>
#include <future>
#include <stdexcept>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "dmw/action_client.hpp"
#include "dmw/action_common.hpp"
#include "dmw/action_server.hpp"
#include "dmw/action_type.hpp"
#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/node.hpp"
#include "dmw/service_type.hpp"
#include "dmw/wait_set.hpp"

namespace {

using namespace std::chrono_literals;

/// Wire payload shared by every endpoint of the test Action.
struct ActionPayload {
    std::uint8_t goal_id[16];
    std::int32_t value;
};

class ActionPayloadType : public eprosima::fastdds::dds::TopicDataType {
public:
    inline static std::atomic<bool> throw_on_serialize{false};
    inline static std::atomic<bool> throw_on_size{false};
    ActionPayloadType() {
        m_typeSize = sizeof(ActionPayload);
        setName("dmw.test.ActionPayload");
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        if (throw_on_serialize.exchange(false)) throw std::runtime_error("serializer failure");
        payload->length = sizeof(ActionPayload);
        std::memcpy(payload->data, data, sizeof(ActionPayload));
        return true;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        if (payload->length != sizeof(ActionPayload)) return false;
        std::memcpy(data, payload->data, sizeof(ActionPayload));
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        if (throw_on_size.exchange(false)) throw std::runtime_error("size provider failure");
        return [] { return static_cast<std::uint32_t>(sizeof(ActionPayload)); };
    }

    void* createData() override { return new ActionPayload{}; }

    void deleteData(void* data) override { delete static_cast<ActionPayload*>(data); }

    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override {
        return false;
    }
};

ActionPayload make_payload(std::uint8_t seed, std::int32_t value) {
    ActionPayload payload{};
    payload.goal_id[0] = seed;
    payload.goal_id[15] = seed;
    payload.value = value;
    return payload;
}

dmw::GoalId goal_id_of(const ActionPayload& payload) {
    dmw::GoalId goal_id;
    std::memcpy(goal_id.data.data(), payload.goal_id, goal_id.data.size());
    return goal_id;
}

}  // namespace

int main() {
    if (std::getenv("DMW_ENABLE_DDS_INTEGRATION") == nullptr) return 0;

    const auto message_type = dmw::fastdds::create_message_type<ActionPayloadType, ActionPayload>();
    assert(message_type);
    const dmw::ServiceType service_type(message_type.value(), message_type.value());
    const dmw::ActionType action_type(
        service_type, service_type, service_type, message_type.value(), message_type.value());

    auto server_context = dmw::Context::create({});
    assert(server_context);
    dmw::NodeOptions server_node_options;
    server_node_options.node_name = "action_server";
    auto server_node = server_context.value()->create_node(server_node_options);
    assert(server_node);

    auto client_context = dmw::Context::create({});
    assert(client_context);
    dmw::NodeOptions client_node_options;
    client_node_options.node_name = "action_client";
    auto client_node = client_context.value()->create_node(client_node_options);
    assert(client_node);

    // ActionServerOptions validation rejects zero capacities or negative timeout.
    {
        dmw::ActionServerOptions bad_timeout;
        bad_timeout.result_timeout = -1ns;
        const auto r1 = server_node.value()->create_action_server(action_type, "/dmw/bad", bad_timeout);
        assert(!r1 && r1.error().code() == dmw::ErrorCode::InvalidArgument);

        dmw::ActionServerOptions bad_goals;
        bad_goals.max_goal_records = 0;
        const auto r2 = server_node.value()->create_action_server(action_type, "/dmw/bad", bad_goals);
        assert(!r2 && r2.error().code() == dmw::ErrorCode::InvalidArgument);

        dmw::ActionServerOptions bad_goal_req;
        bad_goal_req.goal_requests.max_pending_requests = 0;
        const auto r3 = server_node.value()->create_action_server(action_type, "/dmw/bad", bad_goal_req);
        assert(!r3 && r3.error().code() == dmw::ErrorCode::InvalidArgument);

        dmw::ActionServerOptions bad_cancel_req;
        bad_cancel_req.cancel_requests.max_pending_requests = 0;
        const auto r4 = server_node.value()->create_action_server(action_type, "/dmw/bad", bad_cancel_req);
        assert(!r4 && r4.error().code() == dmw::ErrorCode::InvalidArgument);

        dmw::ActionServerOptions bad_result_req;
        bad_result_req.result_requests.max_pending_requests = 0;
        const auto r5 = server_node.value()->create_action_server(action_type, "/dmw/bad", bad_result_req);
        assert(!r5 && r5.error().code() == dmw::ErrorCode::InvalidArgument);
    }

    dmw::ActionServerOptions server_options;
    server_options.result_timeout = 200ms;
    auto server = server_node.value()->create_action_server(action_type, "/dmw/move", server_options);
    assert(server);
    assert(server.value()->action_name() == "/dmw/move");

    auto client = client_node.value()->create_action_client(action_type, "/dmw/move");
    assert(client);
    assert(client.value()->action_name() == "/dmw/move");

    // The eight physical endpoints must appear in the public graph as one
    // Action candidate per side.
    {
        const auto snapshot = client_context.value()->graph_snapshot();
        assert(snapshot);
        bool saw_client_candidate = false;
        bool saw_client_endpoint = false;
        for (const auto& action : snapshot.value().actions) {
            if (action.action_name != "/dmw/move") continue;
            // The client Context always contributes one candidate; once the
            // peer's endpoints are discovered its own Client composition is a
            // second, equally valid candidate.
            std::size_t client_candidates = 0;
            for (const auto& endpoint : action.endpoints) {
                assert(endpoint.action_name == "/dmw/move");
                assert(endpoint.endpoint_gids.size() == 8);
                if (endpoint.kind != dmw::ActionEndpointKind::Client) continue;
                ++client_candidates;
                saw_client_endpoint = true;
                assert(endpoint.node_name == "action_client");
            }
            assert(client_candidates >= 1);
            assert(client_candidates <= 2);
            saw_client_candidate = true;
        }
        assert(saw_client_candidate);
        assert(saw_client_endpoint);
    }

    // Action availability uses one participant-consistent composition of all
    // eight physical endpoints. Discovery is asynchronous, so wait for it rather than
    // assuming the graph is already complete.
    const auto wait_available = dmw::WaitTimeout::finite(5s);
    assert(wait_available);
    const auto available = client.value()->wait_for_server(wait_available.value());
    assert(available && available.value());
    assert(client.value()->server_is_available().value());

    // A token captured before interruption must remain interrupted even if
    // the server was discovered before the native wait starts.
    const auto availability_token = client.value()->prepare_availability_wait();
    assert(availability_token);
    assert(client.value()->interrupt_waits());
    auto interrupted = client.value()->wait_for_server(
        dmw::WaitTimeout::infinite(), availability_token.value());
    assert(!interrupted && interrupted.error().code() == dmw::ErrorCode::Interrupted);
    assert(client.value()->wait_for_server(dmw::WaitTimeout::poll()).value());

    // --- a rejected goal leaves no GoalRecord ---------------------------------
    {
        const auto request = make_payload(1, 11);
        const auto written = client.value()->write_goal_request(&request);
        assert(written);
        ActionPayload raw{};
        dmw::RequestId request_id;
        const auto read = server.value()->read_goal_request(&raw, request_id);
        assert(read && read.value());
        assert(goal_id_of(raw) == goal_id_of(request));
        const auto rejected = make_payload(1, -1);
        assert(server.value()->write_goal_response(request_id, &rejected));
        const auto state = server.value()->goal_state(goal_id_of(raw));
        assert(!state);
        assert(state.error().code() == dmw::ErrorCode::NotFound);
        ActionPayload response{};
        dmw::RequestId response_id;
        const auto response_read = client.value()->read_goal_response(&response, response_id);
        assert(response_read && response_read.value());
        assert(response.value == -1);
    }

    // --- accepted goal, feedback, status, result -----------------------------
    const auto goal_payload = make_payload(2, 22);
    const auto goal_id = goal_id_of(goal_payload);
    {
        const auto written = client.value()->write_goal_request(&goal_payload);
        assert(written);
        ActionPayload raw{};
        dmw::RequestId request_id;
        const auto read = server.value()->read_goal_request(&raw, request_id);
        assert(read && read.value());

        dmw::GoalInfo goal_info;
        goal_info.goal_id = goal_id_of(raw);
        goal_info.accepted_stamp = 100ns;
        const auto accepted_payload = make_payload(2, 1);
        const auto accepted = server.value()->accept_goal(
            request_id, goal_info, dmw::GoalAcceptMode::Execute, &accepted_payload);
        assert(accepted);
        assert(accepted.value().goal.goal_id == goal_id);
        assert(accepted.value().current == dmw::GoalState::Executing);
        assert(server.value()->goal_state(goal_id).value() == dmw::GoalState::Executing);

        ActionPayload response{};
        dmw::RequestId response_id;
        const auto response_read = client.value()->read_goal_response(&response, response_id);
        assert(response_read && response_read.value());
        assert(response.value == 1);
        assert(response_id == written.value());
    }

    // Duplicate accept of the same GoalId is rejected while it is committed.
    {
        const auto duplicate = make_payload(2, 22);
        const auto written = client.value()->write_goal_request(&duplicate);
        assert(written);
        ActionPayload raw{};
        dmw::RequestId request_id;
        assert(server.value()->read_goal_request(&raw, request_id).value());
        dmw::GoalInfo goal_info;
        goal_info.goal_id = goal_id_of(raw);
        const auto accepted_payload = make_payload(2, 1);
        const auto second = server.value()->accept_goal(
            request_id, goal_info, dmw::GoalAcceptMode::Defer, &accepted_payload);
        assert(!second);
        assert(second.error().code() == dmw::ErrorCode::AlreadyExists);
        // The reservation is dropped, so the request itself stays answerable.
        const auto rejected = make_payload(2, -2);
        assert(server.value()->write_goal_response(request_id, &rejected));
        ActionPayload response{};
        dmw::RequestId response_id;
        assert(client.value()->read_goal_response(&response, response_id).value());
        assert(response.value == -2);
    }

    // Feedback and status flow through the two topic endpoints.
    {
        const auto feedback = make_payload(2, 42);
        assert(server.value()->write_feedback(&feedback));
        ActionPayload received{};
        dmw::MessageInfo info;
        bool got_feedback = false;
        for (int attempt = 0; attempt < 100 && !got_feedback; ++attempt) {
            const auto read = client.value()->read_feedback(&received, info);
            assert(read);
            got_feedback = read.value();
            if (!got_feedback) std::this_thread::sleep_for(10ms);
        }
        assert(got_feedback);
        assert(received.value == 42);

        const auto snapshot = server.value()->status_snapshot();
        assert(snapshot);
        assert(snapshot.value().size() == 1);
        assert(snapshot.value().front().goal.goal_id == goal_id);
        assert(snapshot.value().front().state == dmw::GoalState::Executing);
        const auto status = make_payload(2, 7);
        assert(server.value()->write_status(&status));
        ActionPayload received_status{};
        bool got_status = false;
        for (int attempt = 0; attempt < 100 && !got_status; ++attempt) {
            const auto read = client.value()->read_status(&received_status, info);
            assert(read);
            got_status = read.value();
            if (!got_status) std::this_thread::sleep_for(10ms);
        }
        assert(got_status);
        assert(received_status.value == 7);
    }

    // GetResult while the goal is active is parked, then handed over when the
    // goal becomes terminal.
    {
        const auto result_request = make_payload(2, 0);
        const auto written = client.value()->write_result_request(&result_request);
        assert(written);
        ActionPayload raw{};
        dmw::RequestId request_id;
        assert(server.value()->read_result_request(&raw, request_id).value());
        const auto parked = server.value()->associate_result_request(
            request_id, goal_id_of(raw));
        assert(parked && parked.value() == dmw::ResultRequestDisposition::Pending);

        const auto succeed = server.value()->update_goal_state(goal_id, dmw::GoalEvent::Succeed);
        assert(succeed);
        assert(dmw::is_terminal_goal_state(succeed.value().current));
        assert(server.value()->goal_state(goal_id).value() == dmw::GoalState::Succeeded);

        const auto pending = server.value()->take_pending_result_requests(goal_id);
        assert(pending && pending.value().size() == 1);
        const auto result_payload = make_payload(2, 99);
        assert(server.value()->write_result_response(
            pending.value().front(), &result_payload));
        ActionPayload response{};
        dmw::RequestId response_id;
        assert(client.value()->read_result_response(&response, response_id).value());
        assert(response.value == 99);

        // Late GetResult after terminal is answered from the typed cache by the
        // Client Library; DMW reports the Terminal disposition.
        const auto late_request = make_payload(2, 0);
        assert(client.value()->write_result_request(&late_request));
        assert(server.value()->read_result_request(&raw, request_id).value());
        const auto late = server.value()->associate_result_request(request_id, goal_id_of(raw));
        assert(late && late.value() == dmw::ResultRequestDisposition::Terminal);
    }

    // Cancel selection only offers cancelable goals; commit_cancel_goals commits
    // a batch of cancelable goals atomically.
    {
        dmw::CancelGoalCriteria criteria;
        const auto selection = server.value()->select_cancel_goals(criteria);
        assert(selection);
        assert(selection.value().code == dmw::CancelSelectionCode::Rejected);
        assert(selection.value().candidates.empty());

        const auto g_cancel = make_payload(12, 12);
        assert(client.value()->write_goal_request(&g_cancel));
        ActionPayload raw{};
        dmw::RequestId req_id;
        assert(server.value()->read_goal_request(&raw, req_id).value());
        dmw::GoalInfo info;
        info.goal_id = goal_id_of(raw);
        info.accepted_stamp = 200ns;
        const auto acc = make_payload(12, 1);
        assert(server.value()->accept_goal(req_id, info, dmw::GoalAcceptMode::Execute, &acc));
        ActionPayload resp{};
        dmw::RequestId resp_id;
        assert(client.value()->read_goal_response(&resp, resp_id).value());

        const auto sel2 = server.value()->select_cancel_goals(criteria);
        assert(sel2 && sel2.value().code == dmw::CancelSelectionCode::None);
        assert(sel2.value().candidates.size() == 1);
        assert(sel2.value().candidates.front().goal_id == info.goal_id);
        const auto committed = server.value()->commit_cancel_goals({info.goal_id});
        assert(committed && committed.value().size() == 1);
        assert(committed.value().front().goal_id == info.goal_id);
        assert(server.value()->goal_state(info.goal_id).value() == dmw::GoalState::Canceling);
        assert(server.value()->update_goal_state(info.goal_id, dmw::GoalEvent::Canceled));
    }

    // Mask only Result while Cancel remains attached. Unread Result data
    // must not cause repeated native wakeups or appear in logical readiness.
    {
        auto wait_set = server_context.value()->create_wait_set();
        assert(wait_set);
        auto registration = wait_set.value()->add(*server.value());
        assert(registration);
        assert(wait_set.value()->set_interest(registration.value(), dmw::kActionCancelRequestBit));
        auto invalid = wait_set.value()->set_interest(registration.value(), 1U << 31);
        assert(!invalid && invalid.error().code() == dmw::ErrorCode::InvalidArgument);
        const auto request = make_payload(91, 0);
        assert(client.value()->write_result_request(&request));
        assert(client.value()->write_cancel_request(&request));
        const auto ready = wait_set.value()->wait(dmw::WaitTimeout::finite(2s).value());
        assert(ready && !ready.value().ready().empty());
        assert(ready.value().ready().front().detail_mask == dmw::kActionCancelRequestBit);
        ActionPayload raw{};
        dmw::RequestId id;
        assert(server.value()->read_cancel_request(&raw, id).value());
        assert(server.value()->discard_cancel_request(id));
        auto masked = wait_set.value()->wait(dmw::WaitTimeout::finite(50ms).value());
        assert(masked && masked.value().ready().empty());
        assert(wait_set.value()->set_interest(registration.value(), dmw::kActionResultRequestBit));
        auto restored = wait_set.value()->wait(dmw::WaitTimeout::finite(2s).value());
        assert(restored && !restored.value().ready().empty());
        assert(restored.value().ready().front().detail_mask == dmw::kActionResultRequestBit);
        assert(server.value()->read_result_request(&raw, id).value());
        assert(server.value()->discard_result_request(id));
        auto association = server.value()->associate_result_request(id, goal_id);
        assert(!association && association.error().code() == dmw::ErrorCode::NotFound);
        assert(wait_set.value()->remove(registration.value()));
        auto stale = wait_set.value()->set_interest(registration.value(), 0);
        assert(!stale && stale.error().code() == dmw::ErrorCode::NotRegistered);
    }

    // Aggregate readiness: one token, driven by the feedback channel.
    {
        auto wait_set = client_context.value()->create_wait_set();
        assert(wait_set);
        const auto registration = wait_set.value()->add(*client.value());
        assert(registration);
        assert(registration.value().kind() == dmw::WaitableKind::ActionClient);

        const auto ping = make_payload(2, 77);
        assert(server.value()->write_feedback(&ping));
        const auto signalled = wait_set.value()->wait(dmw::WaitTimeout::infinite());
        assert(signalled);
        assert(signalled.value().status() == dmw::WaitStatus::Ready);
        assert(signalled.value().ready().size() == 1);
        const auto ready_waitable = signalled.value().ready().front();
        assert(ready_waitable.kind == dmw::WaitableKind::ActionClient);
        // The snapshot tells the Executor exactly which sub-channel fired.
        const auto detail = dmw::action_client_ready_set(ready_waitable.detail_mask);
        assert(detail.feedback);
        assert(detail.any());
        const auto readiness = client.value()->readiness();
        assert(readiness && readiness.value().feedback);
        assert(wait_set.value()->remove(registration.value()));
    }

    // Drain the earlier terminal goal so the following test starts without
    // an existing expiry deadline.
    std::this_thread::sleep_for(250ms);
    assert(!server.value()->take_expired_goals().value().empty());

    // One ActionServer token reports its own sub-channels, including the
    // logical goal_expired channel that no reader can express.
    {
        auto wait_set = server_context.value()->create_wait_set();
        assert(wait_set);
        const auto registration = wait_set.value()->add(*server.value());
        assert(registration);
        assert(registration.value().kind() == dmw::WaitableKind::ActionServer);

        const auto active_goal = make_payload(3, 33);
        assert(client.value()->write_goal_request(&active_goal));
        const auto signalled = wait_set.value()->wait(dmw::WaitTimeout::infinite());
        assert(signalled);
        const auto waitable = signalled.value().ready().front();
        assert(waitable.kind == dmw::WaitableKind::ActionServer);
        assert(dmw::action_server_ready_set(waitable.detail_mask).goal_request);

        // Accept and drive the goal to a terminal state, then wait for the
        // retention deadline to surface through the same token.
        ActionPayload raw{};
        dmw::RequestId request_id;
        assert(server.value()->read_goal_request(&raw, request_id).value());
        dmw::GoalInfo goal_info;
        goal_info.goal_id = goal_id_of(raw);
        const auto accepted_payload = make_payload(3, 1);
        assert(server.value()
                   ->accept_goal(
                       request_id, goal_info, dmw::GoalAcceptMode::Execute, &accepted_payload)
                   .value()
                   .current == dmw::GoalState::Executing);
        assert(wait_set.value()->set_interest(registration.value(), dmw::kActionGoalExpiredBit));
        // Start the infinite wait before the terminal transition introduces a
        // deadline; it must wake and recompute without any DDS traffic.
        auto expiry_wait = std::async(std::launch::async, [&] {
            return wait_set.value()->wait(dmw::WaitTimeout::infinite());
        });
        std::this_thread::sleep_for(20ms);
        assert(server.value()->update_goal_state(goal_info.goal_id, dmw::GoalEvent::Succeed));
        assert(expiry_wait.wait_for(2s) == std::future_status::ready);
        const auto expired_wait = expiry_wait.get();
        assert(expired_wait);
        const auto expired_waitable = expired_wait.value().ready().front();
        assert(dmw::action_server_ready_set(expired_waitable.detail_mask).goal_expired);
        assert(!server.value()->take_expired_goals().value().empty());
        assert(wait_set.value()->remove(registration.value()));
    }

    // Result expiry prunes terminal goals after the retention timeout.
    {
        std::this_thread::sleep_for(250ms);
        const auto expired = server.value()->take_expired_goals();
        assert(expired);
        assert(!server.value()->goal_state(goal_id));
        assert(server.value()->status_snapshot().value().empty());
    }

    // Proven pre-commit failure (size provider throws before native write) must
    // roll back both the Goal reservation and response claim so retry succeeds;
    // post-attempt indeterminate failure (serializer throws inside native write)
    // must return ProtocolFault, lock the GoalId against reuse, and forbid retry/discard.
    {
        const auto request = make_payload(90, 90);
        assert(client.value()->write_goal_request(&request));
        ActionPayload raw{};
        dmw::RequestId request_id;
        assert(server.value()->read_goal_request(&raw, request_id).value());
        dmw::GoalInfo info;
        info.goal_id = goal_id_of(raw);
        auto accepted = make_payload(90, 1);
        ActionPayloadType::throw_on_size.store(true);
        bool threw = false;
        try {
            (void)server.value()->accept_goal(request_id, info, dmw::GoalAcceptMode::Execute, &accepted);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        assert(threw);
        assert(!server.value()->goal_state(info.goal_id));
        assert(server.value()->accept_goal(request_id, info, dmw::GoalAcceptMode::Execute, &accepted));
        assert(server.value()->update_goal_state(info.goal_id, dmw::GoalEvent::Abort));
        ActionPayload response{};
        dmw::RequestId response_id;
        assert(client.value()->read_goal_response(&response, response_id).value());
    }
    {
        const auto request = make_payload(91, 91);
        assert(client.value()->write_goal_request(&request));
        ActionPayload raw{};
        dmw::RequestId request_id;
        assert(server.value()->read_goal_request(&raw, request_id).value());
        dmw::GoalInfo info;
        info.goal_id = goal_id_of(raw);
        auto accepted = make_payload(91, 1);
        ActionPayloadType::throw_on_serialize.store(true);
        auto failed = server.value()->accept_goal(request_id, info, dmw::GoalAcceptMode::Execute, &accepted);
        assert(!failed && failed.error().code() == dmw::ErrorCode::ProtocolFault);
        assert(!server.value()->goal_state(info.goal_id));
        // Retrying or discarding after indeterminate failure is forbidden (ProtocolFault).
        auto retry = server.value()->accept_goal(request_id, info, dmw::GoalAcceptMode::Execute, &accepted);
        assert(!retry && retry.error().code() == dmw::ErrorCode::ProtocolFault);
        auto write_after = server.value()->write_goal_response(request_id, &accepted);
        assert(!write_after && write_after.error().code() == dmw::ErrorCode::ProtocolFault);
        auto discard_after = server.value()->discard_goal_request(request_id);
        assert(!discard_after && discard_after.error().code() == dmw::ErrorCode::ProtocolFault);
        assert(!server.value()->goal_state(info.goal_id));
        // The indeterminate GoalId is locked against reuse by a fresh request.
        const auto reuse_req = make_payload(91, 92);
        assert(client.value()->write_goal_request(&reuse_req));
        dmw::RequestId reuse_id;
        assert(server.value()->read_goal_request(&raw, reuse_id).value());
        auto reuse_accept = server.value()->accept_goal(
            reuse_id, info, dmw::GoalAcceptMode::Execute, &accepted);
        assert(!reuse_accept && reuse_accept.error().code() == dmw::ErrorCode::AlreadyExists);
        assert(server.value()->discard_goal_request(reuse_id));
    }

    // SuppressedTargetGone: if the requesting client disconnects before
    // accept_goal, DMW suppresses the write, rolls back the GoalId reservation
    // cleanly without creating a GoalRecord, and returns NotFound.
    {
        auto wait_server_sees_clients = [&](const std::string& action_name, std::size_t min_clients) {
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            while (std::chrono::steady_clock::now() < deadline) {
                const auto snap = server_context.value()->graph_snapshot();
                assert(snap);
                std::size_t count = 0;
                for (const auto& a : snap.value().actions) {
                    if (a.action_name != action_name) continue;
                    for (const auto& ep : a.endpoints) {
                        if (ep.kind == dmw::ActionEndpointKind::Client) ++count;
                    }
                }
                if (count >= min_clients) return;
                std::this_thread::sleep_for(10ms);
            }
            assert(false && "timed out waiting for server to discover action client");
        };

        auto temp_context = dmw::Context::create({});
        assert(temp_context);
        dmw::NodeOptions temp_node_opts;
        temp_node_opts.node_name = "temp_action_client";
        auto temp_node = temp_context.value()->create_node(temp_node_opts);
        assert(temp_node);
        auto temp_client = temp_node.value()->create_action_client(action_type, "/dmw/move");
        assert(temp_client);
        assert(temp_client.value()->wait_for_server(dmw::WaitTimeout::finite(5s).value()).value());
        wait_server_sees_clients("/dmw/move", 2);
        std::this_thread::sleep_for(30ms);
        const auto gone_req = make_payload(93, 93);
        assert(temp_client.value()->write_goal_request(&gone_req));
        ActionPayload raw{};
        dmw::RequestId gone_req_id;
        bool got_req = false;
        for (int attempt = 0; attempt < 200 && !got_req; ++attempt) {
            const auto r = server.value()->read_goal_request(&raw, gone_req_id);
            assert(r);
            got_req = r.value();
            if (!got_req) std::this_thread::sleep_for(5ms);
        }
        assert(got_req);
        // Destroy temporary client and shut down its Context so its response
        // reader unmatches cleanly.
        temp_client.value().reset();
        temp_node.value().reset();
        assert(temp_context.value()->shutdown());
        temp_context.value().reset();
        // Wait until server's graph no longer sees the second client.
        {
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            while (std::chrono::steady_clock::now() < deadline) {
                const auto snap = server_context.value()->graph_snapshot();
                assert(snap);
                std::size_t count = 0;
                for (const auto& a : snap.value().actions) {
                    if (a.action_name != "/dmw/move") continue;
                    for (const auto& ep : a.endpoints) {
                        if (ep.kind == dmw::ActionEndpointKind::Client) ++count;
                    }
                }
                if (count < 2) break;
                std::this_thread::sleep_for(10ms);
            }
            std::this_thread::sleep_for(50ms);
        }
        dmw::GoalInfo gone_info;
        gone_info.goal_id = goal_id_of(raw);
        auto accepted = make_payload(93, 1);
        const auto suppressed = server.value()->accept_goal(
            gone_req_id, gone_info, dmw::GoalAcceptMode::Execute, &accepted);
        assert(!suppressed && suppressed.error().code() == dmw::ErrorCode::NotFound);
        assert(!server.value()->goal_state(gone_info.goal_id));

        // Constituent ServerOptions are independent: saturating result_requests does
        // not block cancel_requests on the same ActionServer.
        dmw::ActionServerOptions bounded_opts;
        bounded_opts.result_requests.max_pending_requests = 1;
        bounded_opts.cancel_requests.max_pending_requests = 2;
        auto bounded_server = server_node.value()->create_action_server(
            action_type, "/dmw/bounded_action", bounded_opts);
        assert(bounded_server);
        auto bounded_client = client_node.value()->create_action_client(
            action_type, "/dmw/bounded_action");
        assert(bounded_client);
        assert(bounded_client.value()->wait_for_server(dmw::WaitTimeout::finite(5s).value()).value());
        wait_server_sees_clients("/dmw/bounded_action", 1);
        std::this_thread::sleep_for(30ms);

        const auto res1 = make_payload(50, 1);
        const auto res2 = make_payload(51, 2);
        assert(bounded_client.value()->write_result_request(&res1));
        assert(bounded_client.value()->write_result_request(&res2));
        dmw::RequestId r1_id;
        bool read_r1 = false;
        for (int i = 0; i < 200 && !read_r1; ++i) {
            const auto r = bounded_server.value()->read_result_request(&raw, r1_id);
            assert(r);
            read_r1 = r.value();
            if (!read_r1) std::this_thread::sleep_for(5ms);
        }
        assert(read_r1);
        // Second result_request hits max_pending_requests == 1 -> ResourceExhausted.
        dmw::RequestId r2_id;
        auto r2 = bounded_server.value()->read_result_request(&raw, r2_id);
        assert(!r2 && r2.error().code() == dmw::ErrorCode::ResourceExhausted);

        // Cancel requests remain completely unaffected.
        const auto cancel_req = make_payload(52, 3);
        assert(bounded_client.value()->write_cancel_request(&cancel_req));
        dmw::RequestId c_id;
        bool read_c = false;
        for (int i = 0; i < 200 && !read_c; ++i) {
            const auto c = bounded_server.value()->read_cancel_request(&raw, c_id);
            assert(c);
            read_c = c.value();
            if (!read_c) std::this_thread::sleep_for(5ms);
        }
        assert(read_c);
        assert(bounded_server.value()->discard_cancel_request(c_id));
        assert(bounded_server.value()->discard_result_request(r1_id));
    }

    assert(server_context.value()->shutdown());
    const auto state_after_shutdown = server.value()->goal_state(goal_id);
    assert(!state_after_shutdown);
    assert(state_after_shutdown.error().code() == dmw::ErrorCode::ContextShutdown);
    const auto status_after_shutdown = server.value()->status_snapshot();
    assert(!status_after_shutdown);
    assert(status_after_shutdown.error().code() == dmw::ErrorCode::ContextShutdown);
    const auto readiness_after_shutdown = server.value()->readiness();
    assert(!readiness_after_shutdown);
    assert(readiness_after_shutdown.error().code() == dmw::ErrorCode::ContextShutdown);
    dmw::CancelGoalCriteria invalid_cancel;
    invalid_cancel.stamp = -1ns;
    const auto invalid_cancel_after_shutdown =
        server.value()->select_cancel_goals(invalid_cancel);
    assert(!invalid_cancel_after_shutdown);
    assert(invalid_cancel_after_shutdown.error().code() == dmw::ErrorCode::InvalidArgument);
    const auto cancel_after_shutdown =
        server.value()->select_cancel_goals(dmw::CancelGoalCriteria{});
    assert(!cancel_after_shutdown);
    assert(cancel_after_shutdown.error().code() == dmw::ErrorCode::ContextShutdown);

    assert(client_context.value()->shutdown());
    assert(!client.value()->write_goal_request(&goal_payload));
    const auto client_readiness_after_shutdown = client.value()->readiness();
    assert(!client_readiness_after_shutdown);
    assert(client_readiness_after_shutdown.error().code() == dmw::ErrorCode::ContextShutdown);
    return 0;
}
