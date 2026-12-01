#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <thread>
#include <utility>
#include <vector>

#include "dmw/action_common.hpp"
#include "impl/action_goal_registry.hpp"
#include "impl/discovery_graph.hpp"
#include "impl/graph_candidates.hpp"
#include "impl/graph_names.hpp"
#include "impl/identity.hpp"

namespace {

using namespace std::chrono_literals;
using dmw::CancelSelectionCode;
using dmw::GoalAcceptMode;
using dmw::GoalEvent;
using dmw::GoalId;
using dmw::GoalInfo;
using dmw::GoalState;
using dmw::GoalTransition;
using dmw::ResultRequestDisposition;

GoalId goal_id(std::uint8_t seed) {
    GoalId id;
    id.data[0] = seed;
    id.data[15] = seed;
    return id;
}

GoalInfo goal_info(std::uint8_t seed, std::int64_t stamp_ns) {
    GoalInfo info;
    info.goal_id = goal_id(seed);
    info.accepted_stamp = std::chrono::nanoseconds(stamp_ns);
    return info;
}

dmw::RequestId request_id(std::uint8_t seed) {
    dmw::RequestId id;
    id.client_gid.data[0] = seed;
    id.sequence_number = seed;
    return id;
}

void test_reservation_and_commit() {
    dmw::impl::ActionGoalRegistry registry(10s);
    const auto first = goal_id(1);

    assert(registry.reserve(first));
    const auto dup_reserve = registry.reserve(first);
    assert(!dup_reserve && dup_reserve.error().code() == dmw::ErrorCode::AlreadyExists);
    // A reserved goal is not publicly visible before the accept transaction
    // commits it.
    assert(!registry.state(first));
    assert(registry.state(first).error().code() == dmw::ErrorCode::NotFound);
    assert(registry.committed_goal_count() == 0);

    assert(registry.commit(goal_info(1, 100), GoalAcceptMode::Defer));
    assert(!registry.commit(goal_info(1, 100), GoalAcceptMode::Defer));
    assert(registry.committed_goal_count() == 1);
    assert(registry.state(first).value() == GoalState::Accepted);

    const auto second = goal_id(2);
    assert(registry.reserve(second));
    registry.rollback_reservation(second);
    assert(!registry.is_reserved(second));
    assert(!registry.commit(goal_info(2, 200), GoalAcceptMode::Execute));

    const auto third = goal_id(3);
    assert(registry.reserve(third));
    assert(registry.commit(goal_info(3, 300), GoalAcceptMode::Execute));
    assert(registry.state(third).value() == GoalState::Executing);
}

void test_state_machine() {
    dmw::impl::ActionGoalRegistry registry(10s);
    const auto deferred = goal_id(1);
    const auto executing = goal_id(2);
    const auto canceling = goal_id(3);
    assert(registry.reserve(deferred));
    assert(registry.commit(goal_info(1, 1), GoalAcceptMode::Defer));
    assert(registry.reserve(executing));
    assert(registry.commit(goal_info(2, 2), GoalAcceptMode::Execute));
    assert(registry.reserve(canceling));
    assert(registry.commit(goal_info(3, 3), GoalAcceptMode::Execute));

    const auto transition = registry.update_state(deferred, GoalEvent::Execute);
    assert(transition);
    assert(transition.value().goal.goal_id == deferred);
    assert(transition.value().previous == GoalState::Accepted);
    assert(transition.value().current == GoalState::Executing);
    assert(!dmw::is_terminal_goal_state(transition.value().current));

    // Illegal transition leaves the state untouched.  Canceled is only
    // reachable from Canceling, never directly from Executing.
    const auto illegal = registry.update_state(deferred, GoalEvent::Canceled);
    assert(!illegal);
    assert(illegal.error().code() == dmw::ErrorCode::InvalidState);
    assert(registry.state(deferred).value() == GoalState::Executing);

    assert(registry.update_state(executing, GoalEvent::CancelGoal));
    assert(registry.update_state(executing, GoalEvent::Canceled));
    assert(registry.state(executing).value() == GoalState::Canceled);
    const auto after_terminal = registry.update_state(executing, GoalEvent::Succeed);
    assert(!after_terminal);
    assert(after_terminal.error().code() == dmw::ErrorCode::InvalidState);

    const auto terminal = registry.update_state(canceling, GoalEvent::CancelGoal);
    assert(terminal);
    assert(terminal.value().current == GoalState::Canceling);
    const auto canceled = registry.update_state(canceling, GoalEvent::Canceled);
    assert(canceled);
    assert(dmw::is_terminal_goal_state(canceled.value().current));
    assert(canceled.value().current == GoalState::Canceled);

    const auto missing = registry.update_state(goal_id(9), GoalEvent::Execute);
    assert(!missing);
    assert(missing.error().code() == dmw::ErrorCode::NotFound);
}

void test_cancel_selection() {
    dmw::impl::ActionGoalRegistry registry(10s);
    // 1 = Accepted at stamp 100, 2 = Executing at stamp 200, 3 = terminal.
    assert(registry.reserve(goal_id(1)));
    assert(registry.commit(goal_info(1, 100), GoalAcceptMode::Defer));
    assert(registry.reserve(goal_id(2)));
    assert(registry.commit(goal_info(2, 200), GoalAcceptMode::Execute));
    assert(registry.reserve(goal_id(3)));
    assert(registry.commit(goal_info(3, 300), GoalAcceptMode::Execute));
    assert(registry.update_state(goal_id(3), GoalEvent::Succeed));

    // Exact id, no time bound.
    dmw::CancelGoalCriteria exact;
    exact.goal_id = goal_id(1);
    const auto exact_selection = registry.select_cancel_goals(exact);
    assert(exact_selection);
    assert(exact_selection.value().code == CancelSelectionCode::None);
    assert(exact_selection.value().candidates.size() == 1);
    assert(exact_selection.value().candidates.front().goal_id == goal_id(1));

    // Wildcard, no time bound: every cancelable goal, never terminal ones.
    dmw::CancelGoalCriteria all;
    const auto all_selection = registry.select_cancel_goals(all);
    assert(all_selection);
    assert(all_selection.value().code == CancelSelectionCode::None);
    assert(all_selection.value().candidates.size() == 2);

    // Wildcard with a stamp selects goals accepted at or before it.
    dmw::CancelGoalCriteria bounded;
    bounded.stamp = 150ns;
    const auto bounded_selection = registry.select_cancel_goals(bounded);
    assert(bounded_selection);
    assert(bounded_selection.value().code == CancelSelectionCode::None);
    assert(bounded_selection.value().candidates.size() == 1);
    assert(bounded_selection.value().candidates.front().goal_id == goal_id(1));

    // Explicit id plus a stamp selects the exact goal or everything older.
    dmw::CancelGoalCriteria combined;
    combined.goal_id = goal_id(2);
    combined.stamp = 150ns;
    const auto combined_selection = registry.select_cancel_goals(combined);
    assert(combined_selection);
    assert(combined_selection.value().code == CancelSelectionCode::None);
    assert(combined_selection.value().candidates.size() == 2);

    // Boundary: a stamp equal to accepted_stamp is included.
    dmw::CancelGoalCriteria boundary;
    boundary.stamp = 100ns;
    const auto boundary_selection = registry.select_cancel_goals(boundary);
    assert(boundary_selection);
    assert(boundary_selection.value().code == CancelSelectionCode::None);
    assert(boundary_selection.value().candidates.size() == 1);

    dmw::CancelGoalCriteria unknown;
    unknown.goal_id = goal_id(7);
    const auto unknown_selection = registry.select_cancel_goals(unknown);
    assert(unknown_selection);
    assert(unknown_selection.value().code == CancelSelectionCode::UnknownGoal);
    assert(unknown_selection.value().candidates.empty());

    dmw::CancelGoalCriteria terminated;
    terminated.goal_id = goal_id(3);
    const auto terminated_selection = registry.select_cancel_goals(terminated);
    assert(terminated_selection);
    assert(terminated_selection.value().code == CancelSelectionCode::GoalTerminated);
    assert(terminated_selection.value().candidates.empty());

    dmw::CancelGoalCriteria none_before;
    none_before.stamp = 50ns;
    const auto none_before_selection = registry.select_cancel_goals(none_before);
    assert(none_before_selection);
    assert(none_before_selection.value().code == CancelSelectionCode::Rejected);
    assert(none_before_selection.value().candidates.empty());

    dmw::CancelGoalCriteria negative;
    negative.stamp = -1ns;
    const auto rejected = registry.select_cancel_goals(negative);
    assert(!rejected);
    assert(rejected.error().code() == dmw::ErrorCode::InvalidArgument);
}

void test_commit_cancel_goals_and_tie_break() {
    dmw::impl::ActionGoalRegistry registry(10s);
    // Insert equal-stamp goals out of GoalId order to verify (stamp, goal_id) ordering.
    assert(registry.reserve(goal_id(20)));
    assert(registry.commit(goal_info(20, 500), GoalAcceptMode::Execute));
    assert(registry.reserve(goal_id(10)));
    assert(registry.commit(goal_info(10, 500), GoalAcceptMode::Defer));
    assert(registry.reserve(goal_id(30)));
    assert(registry.commit(goal_info(30, 500), GoalAcceptMode::Execute));

    const auto selected = registry.select_cancel_goals(dmw::CancelGoalCriteria{});
    assert(selected && selected.value().candidates.size() == 3);
    assert(selected.value().candidates[0].goal_id == goal_id(10));
    assert(selected.value().candidates[1].goal_id == goal_id(20));
    assert(selected.value().candidates[2].goal_id == goal_id(30));

    // Race goal 20 to terminal before commit_cancel_goals; pass duplicate IDs too.
    assert(registry.update_state(goal_id(20), GoalEvent::Succeed));
    const auto committed = registry.commit_cancel_goals(
        {goal_id(30), goal_id(20), goal_id(10), goal_id(30), goal_id(99)});
    assert(committed);
    assert(committed.value().size() == 2);
    assert(committed.value()[0].goal_id == goal_id(10));
    assert(committed.value()[1].goal_id == goal_id(30));
    assert(registry.state(goal_id(10)).value() == GoalState::Canceling);
    assert(registry.state(goal_id(20)).value() == GoalState::Succeeded);
    assert(registry.state(goal_id(30)).value() == GoalState::Canceling);
}

void test_result_requests_and_expiry() {
    dmw::impl::ActionGoalRegistry registry(60ms);
    const auto active = goal_id(1);
    const auto terminal = goal_id(2);
    assert(registry.reserve(active));
    assert(registry.commit(goal_info(1, 1), GoalAcceptMode::Execute));
    assert(registry.reserve(terminal));
    assert(registry.commit(goal_info(2, 2), GoalAcceptMode::Execute));

    assert(
        registry.associate_result_request(request_id(9), goal_id(9)).value() ==
        ResultRequestDisposition::UnknownGoal);
    assert(
        registry.associate_result_request(request_id(1), active).value() ==
        ResultRequestDisposition::Pending);
    assert(
        registry.associate_result_request(request_id(2), active).value() ==
        ResultRequestDisposition::Pending);
    const auto duplicate_req = registry.associate_result_request(request_id(1), terminal);
    assert(!duplicate_req && duplicate_req.error().code() == dmw::ErrorCode::AlreadyExists);

    assert(registry.update_state(active, GoalEvent::Succeed));
    assert(
        registry.associate_result_request(request_id(3), active).value() ==
        ResultRequestDisposition::Terminal);
    const auto pending = registry.take_pending_result_requests(active);
    assert(pending);
    assert(pending.value().size() == 2);
    assert(registry.take_pending_result_requests(active).value().empty());

    const auto expiry = registry.earliest_expiry();
    assert(expiry && expiry.value().has_value());

    const auto snapshot = registry.status_snapshot();
    assert(snapshot && snapshot.value().size() == 2);
    assert(snapshot.value()[0].goal.goal_id == active);
    assert(snapshot.value()[1].goal.goal_id == terminal);

    // Nothing expires before the retention timeout elapses.
    assert(registry.take_expired_goals().value().empty());
    assert(registry.committed_goal_count() == 2);

    std::this_thread::sleep_for(80ms);
    const auto expired = registry.take_expired_goals();
    assert(expired);
    assert(expired.value().size() == 1);
    assert(expired.value().front() == active);
    assert(registry.committed_goal_count() == 1);
    assert(!registry.state(active));
    assert(registry.state(terminal).value() == GoalState::Executing);
    assert(registry.take_pending_result_requests(terminal).value().empty());
}

void test_expiry_notification_survives_other_pruning() {
    dmw::impl::ActionGoalRegistry registry(0ns);
    for (unsigned char id = 1; id <= 3; ++id) {
        assert(registry.reserve(goal_id(id)));
        assert(registry.commit(goal_info(id, id), GoalAcceptMode::Execute));
        assert(registry.update_state(goal_id(id), GoalEvent::Succeed));
    }
    assert(registry.status_snapshot().value().empty());
    assert(!registry.earliest_expiry().value());
    assert(registry.expiry_ready());
    auto expired = registry.take_expired_goals();
    assert(expired && expired.value().size() == 3);
    std::sort(expired.value().begin(), expired.value().end(),
              [](const GoalId& lhs, const GoalId& rhs) { return lhs.data < rhs.data; });
    assert(expired.value()[0] == goal_id(1));
    assert(expired.value()[1] == goal_id(2));
    assert(expired.value()[2] == goal_id(3));
    assert(!registry.expiry_ready());
    assert(registry.take_expired_goals().value().empty());

    assert(registry.reserve(goal_id(4)));
    assert(registry.commit(goal_info(4, 4), GoalAcceptMode::Execute));
    assert(registry.associate_result_request(request_id(4), goal_id(4)));
    registry.remove_result_request(request_id(4));
    assert(registry.take_pending_result_requests(goal_id(4)).value().empty());
    assert(registry.update_state(goal_id(4), GoalEvent::Succeed));
    assert(registry.associate_result_request(request_id(5), goal_id(4)).value() ==
           ResultRequestDisposition::UnknownGoal);
    assert(registry.take_expired_goals().value().size() == 1);
}

void test_zero_expiry_preserves_pending_result_requests() {
    dmw::impl::ActionGoalRegistry registry(0ns);
    const auto g = goal_id(40);
    assert(registry.reserve(g));
    assert(registry.commit(goal_info(40, 40), GoalAcceptMode::Execute));
    assert(registry.associate_result_request(request_id(40), g).value() ==
           ResultRequestDisposition::Pending);
    assert(registry.update_state(g, GoalEvent::Succeed));

    // Goal is logically expired for public visibility and new GetResult requests,
    // but already-associated pending result requests are preserved until drained,
    // and earliest_expiry() does not emit empty spin wakeups while held.
    assert(!registry.state(g));
    assert(registry.status_snapshot().value().empty());
    assert(registry.associate_result_request(request_id(41), g).value() ==
           ResultRequestDisposition::UnknownGoal);
    assert(!registry.earliest_expiry().value().has_value());
    assert(!registry.expiry_ready());
    assert(registry.take_expired_goals().value().empty());

    const auto pending = registry.take_pending_result_requests(g);
    assert(pending && pending.value().size() == 1 && pending.value()[0] == request_id(40));
    // Once pending result requests drain, expiry notification becomes ready.
    assert(registry.expiry_ready());
    const auto expired = registry.take_expired_goals();
    assert(expired && expired.value().size() == 1 && expired.value()[0] == g);
    assert(!registry.expiry_ready());
}

void test_max_goal_records_and_indeterminate_fault() {
    dmw::impl::ActionGoalRegistry registry(0ns, /*max_goal_records=*/2);
    assert(registry.reserve(goal_id(1)));
    assert(registry.commit(goal_info(1, 1), GoalAcceptMode::Execute));
    assert(registry.reserve(goal_id(2)));
    assert(registry.commit(goal_info(2, 2), GoalAcceptMode::Execute));

    // Capacity saturated: must fail with ResourceExhausted without evicting.
    const auto full = registry.reserve(goal_id(3));
    assert(!full && full.error().code() == dmw::ErrorCode::ResourceExhausted);

    // Succeeding goal 1 with 0ns retention transfers its slot to the undrained
    // expiry notification queue; capacity stays full until take_expired_goals().
    assert(registry.update_state(goal_id(1), GoalEvent::Succeed));
    const auto still_full = registry.reserve(goal_id(3));
    assert(!still_full && still_full.error().code() == dmw::ErrorCode::ResourceExhausted);
    const auto drained = registry.take_expired_goals();
    assert(drained && drained.value().size() == 1 && drained.value()[0] == goal_id(1));

    // Now capacity is freed for goal 3; test indeterminate accept fault locking.
    assert(registry.reserve(goal_id(3)));
    registry.mark_indeterminate_fault(goal_id(3));
    assert(!registry.state(goal_id(3)));
    assert(registry.status_snapshot().value().size() == 1);
    assert(registry.status_snapshot().value()[0].goal.goal_id == goal_id(2));
    // Locked GoalId cannot be reused or committed or transitioned.
    const auto reuse = registry.reserve(goal_id(3));
    assert(!reuse && reuse.error().code() == dmw::ErrorCode::AlreadyExists);
    assert(!registry.commit(goal_info(3, 3), GoalAcceptMode::Execute));
    const auto update_faulted = registry.update_state(goal_id(3), GoalEvent::Abort);
    assert(!update_faulted && update_faulted.error().code() == dmw::ErrorCode::NotFound);
    // And the faulted record still occupies its capacity slot.
    const auto capacity_charged = registry.reserve(goal_id(4));
    assert(!capacity_charged && capacity_charged.error().code() == dmw::ErrorCode::ResourceExhausted);
}

void test_has_action_server_ros2_rules() {
    using dmw::impl::DiscoveryChange;
    using dmw::impl::EndpointKind;
    using dmw::impl::EndpointRecord;
    using dmw::impl::GraphView;
    using dmw::impl::ParticipantRecord;
    using dmw::impl::RemoteMetadataStatus;
    using dmw::impl::RemoteNodeRecord;
    using dmw::impl::RemoteParticipantNodes;

    const auto names = dmw::impl::derive_action_endpoint_names("/move");
    assert(names);
    dmw::impl::ActionEndpointTypes types;
    types.send_goal_request = "SendGoal_Request";
    types.send_goal_response = "SendGoal_Response";
    types.cancel_goal_request = "CancelGoal_Request";
    types.cancel_goal_response = "CancelGoal_Response";
    types.get_result_request = "GetResult_Request";
    types.get_result_response = "GetResult_Response";
    types.feedback = "FeedbackMessage";
    types.status = "GoalStatusArray";

    auto make_guid = [](std::uint8_t participant, std::uint8_t entity) {
        eprosima::fastrtps::rtps::GUID_t guid{};
        for (std::size_t i = 0; i < 12; ++i) guid.guidPrefix.value[i] = participant;
        guid.entityId.value[3] = entity;
        return guid;
    };
    auto add_8_server_endpoints = [&](GraphView& view, std::uint8_t participant,
                                      std::uint8_t entity_base,
                                      std::vector<std::array<std::uint8_t, 16>>* reader_gids,
                                      std::vector<std::array<std::uint8_t, 16>>* writer_gids) {
        struct Spec {
            EndpointKind kind;
            std::string topic;
            std::string type;
        };
        const std::vector<Spec> specs = {
            {EndpointKind::Reader, "rq/move/_action/send_goalRequest", types.send_goal_request},
            {EndpointKind::Writer, "rr/move/_action/send_goalReply", types.send_goal_response},
            {EndpointKind::Reader, "rq/move/_action/cancel_goalRequest", types.cancel_goal_request},
            {EndpointKind::Writer, "rr/move/_action/cancel_goalReply", types.cancel_goal_response},
            {EndpointKind::Reader, "rq/move/_action/get_resultRequest", types.get_result_request},
            {EndpointKind::Writer, "rr/move/_action/get_resultReply", types.get_result_response},
            {EndpointKind::Writer, "rt/move/_action/feedback", types.feedback},
            {EndpointKind::Writer, "rt/move/_action/status", types.status},
        };
        for (std::size_t i = 0; i < specs.size(); ++i) {
            EndpointRecord rec{};
            rec.kind = specs[i].kind;
            rec.guid = make_guid(participant, static_cast<std::uint8_t>(entity_base + i));
            rec.topic = specs[i].topic;
            rec.type = specs[i].type;
            rec.lifecycle = DiscoveryChange::Added;
            view.endpoints.push_back(rec);
            std::array<std::uint8_t, 16> raw{};
            for (std::size_t b = 0; b < 12; ++b) raw[b] = rec.guid.guidPrefix.value[b];
            for (std::size_t b = 0; b < 4; ++b) raw[12 + b] = rec.guid.entityId.value[b];
            if (specs[i].kind == EndpointKind::Reader && reader_gids) reader_gids->push_back(raw);
            if (specs[i].kind == EndpointKind::Writer && writer_gids) writer_gids->push_back(raw);
        }
    };
    auto add_participant = [&](GraphView& view, std::uint8_t participant,
                               DiscoveryChange lifecycle = DiscoveryChange::Added) {
        ParticipantRecord rec{};
        rec.prefix = make_guid(participant, 0).guidPrefix;
        rec.lifecycle = lifecycle;
        rec.generation = 1;
        view.participants.push_back(rec);
    };

    // 1. Absent metadata + strictly unique 8 endpoints on 1 participant => true.
    {
        GraphView view;
        add_participant(view, 1);
        add_8_server_endpoints(view, 1, 1, nullptr, nullptr);
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        assert(dmw::impl::has_action_server(
            candidates, *names, types, dmw::RuntimeMode::ROS2, nullptr, &view));
    }

    // 2. Absent metadata + missing 1 endpoint => false.
    {
        GraphView view;
        add_participant(view, 1);
        add_8_server_endpoints(view, 1, 1, nullptr, nullptr);
        view.endpoints.pop_back();
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        assert(!dmw::impl::has_action_server(
            candidates, *names, types, dmw::RuntimeMode::ROS2, nullptr, &view));
    }

    // 3. Absent metadata + role ambiguity (2 status writers on same participant) => false.
    {
        GraphView view;
        add_participant(view, 1);
        add_8_server_endpoints(view, 1, 1, nullptr, nullptr);
        EndpointRecord extra = view.endpoints.back();
        extra.guid = make_guid(1, 50);
        view.endpoints.push_back(extra);
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        assert(!dmw::impl::has_action_server(
            candidates, *names, types, dmw::RuntimeMode::ROS2, nullptr, &view));
    }

    // 4. Absent metadata + endpoints split across 2 participants => false.
    {
        GraphView view;
        add_participant(view, 1);
        add_participant(view, 2);
        add_8_server_endpoints(view, 1, 1, nullptr, nullptr);
        view.endpoints.back().guid = make_guid(2, 9);
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        assert(!dmw::impl::has_action_server(
            candidates, *names, types, dmw::RuntimeMode::ROS2, nullptr, &view));
    }

    // 5. PresentEmpty metadata forbids structural fallback => false.
    {
        GraphView view;
        add_participant(view, 1);
        add_8_server_endpoints(view, 1, 1, nullptr, nullptr);
        RemoteParticipantNodes rn{};
        rn.prefix = make_guid(1, 0).guidPrefix;
        rn.generation = 1;
        rn.status = RemoteMetadataStatus::PresentEmpty;
        view.remote_nodes.push_back(rn);
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        assert(!dmw::impl::has_action_server(
            candidates, *names, types, dmw::RuntimeMode::ROS2, nullptr, &view));
    }

    // 6. Conflict metadata forbids structural fallback => false.
    {
        GraphView view;
        add_participant(view, 1);
        add_8_server_endpoints(view, 1, 1, nullptr, nullptr);
        RemoteParticipantNodes rn{};
        rn.prefix = make_guid(1, 0).guidPrefix;
        rn.generation = 1;
        rn.status = RemoteMetadataStatus::Conflict;
        view.remote_nodes.push_back(rn);
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        assert(!dmw::impl::has_action_server(
            candidates, *names, types, dmw::RuntimeMode::ROS2, nullptr, &view));
    }

    // 7. PresentValid same-Node association => true even with a second server on another Node.
    {
        GraphView view;
        add_participant(view, 1);
        RemoteParticipantNodes rn{};
        rn.prefix = make_guid(1, 0).guidPrefix;
        rn.generation = 1;
        rn.status = RemoteMetadataStatus::PresentValid;
        RemoteNodeRecord node_a{};
        node_a.node_name = "server_a";
        node_a.node_namespace = "/";
        add_8_server_endpoints(view, 1, 1, &node_a.reader_gids, &node_a.writer_gids);
        RemoteNodeRecord node_b{};
        node_b.node_name = "server_b";
        node_b.node_namespace = "/";
        add_8_server_endpoints(view, 1, 20, &node_b.reader_gids, &node_b.writer_gids);
        rn.nodes.push_back(node_a);
        rn.nodes.push_back(node_b);
        view.remote_nodes.push_back(rn);
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        assert(dmw::impl::has_action_server(
            candidates, *names, types, dmw::RuntimeMode::ROS2, nullptr, &view));
    }

    // 8. Removed participant => false.
    {
        GraphView view;
        add_participant(view, 1, DiscoveryChange::Removed);
        add_8_server_endpoints(view, 1, 1, nullptr, nullptr);
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        assert(!dmw::impl::has_action_server(
            candidates, *names, types, dmw::RuntimeMode::ROS2, nullptr, &view));
    }
}

void test_expiry_deadline_saturates() {
    dmw::impl::ActionGoalRegistry registry(std::chrono::nanoseconds::max());
    const auto goal = goal_id(4);
    assert(registry.reserve(goal));
    assert(registry.commit(goal_info(4, 4), GoalAcceptMode::Execute));
    assert(registry.update_state(goal, GoalEvent::Succeed));

    const auto expiry = registry.earliest_expiry();
    assert(expiry);
    assert(expiry.value().has_value());
    assert(*expiry.value() == std::chrono::steady_clock::time_point::max());
}

void test_concurrent_accept_is_exactly_once() {
    dmw::impl::ActionGoalRegistry registry(10s);
    const auto shared = goal_id(5);
    std::atomic<int> reservations{0};
    std::vector<std::thread> threads;
    for (int index = 0; index < 4; ++index) {
        threads.emplace_back([&registry, &reservations, shared] {
            if (registry.reserve(shared)) reservations.fetch_add(1);
        });
    }
    for (auto& thread : threads) thread.join();
    assert(reservations.load() == 1);
    assert(registry.commit(goal_info(5, 5), GoalAcceptMode::Defer));
}

void test_action_endpoint_naming() {
    const auto names = dmw::impl::derive_action_endpoint_names("/move");
    assert(names);
    assert(names->send_goal == "/move/_action/send_goal");
    assert(names->cancel_goal == "/move/_action/cancel_goal");
    assert(names->get_result == "/move/_action/get_result");
    assert(names->feedback == "/move/_action/feedback");
    assert(names->status == "/move/_action/status");

    const auto nested = dmw::impl::derive_action_endpoint_names("/robot/move");
    assert(nested);
    assert(nested->send_goal == "/robot/move/_action/send_goal");

    assert(!dmw::impl::derive_action_endpoint_names("move"));
    assert(!dmw::impl::derive_action_endpoint_names("/move/"));
    assert(!dmw::impl::derive_action_endpoint_names("/"));
    assert(!dmw::impl::derive_action_endpoint_names("/move/_action/send_goal"));

    // The derived names must round-trip through the graph classifier with the
    // roles the Action runtime expects.
    const auto send_goal = dmw::impl::classify_action_endpoint(
        dmw::impl::NormalizedEndpointName{names->send_goal, dmw::impl::GraphEndpointRole::ServiceRequest});
    assert(send_goal);
    assert(send_goal->action_name == "/move");
    assert(send_goal->role == dmw::impl::ActionEndpointRole::SendGoalRequest);

    const auto cancel_goal = dmw::impl::classify_action_endpoint(
        dmw::impl::NormalizedEndpointName{names->cancel_goal, dmw::impl::GraphEndpointRole::ServiceResponse});
    assert(cancel_goal);
    assert(cancel_goal->role == dmw::impl::ActionEndpointRole::CancelGoalResponse);

    const auto get_result = dmw::impl::classify_action_endpoint(
        dmw::impl::NormalizedEndpointName{names->get_result, dmw::impl::GraphEndpointRole::ServiceRequest});
    assert(get_result);
    assert(get_result->role == dmw::impl::ActionEndpointRole::GetResultRequest);

    const auto feedback = dmw::impl::classify_action_endpoint(
        dmw::impl::NormalizedEndpointName{names->feedback, dmw::impl::GraphEndpointRole::Topic});
    assert(feedback);
    assert(feedback->role == dmw::impl::ActionEndpointRole::Feedback);

    const auto status = dmw::impl::classify_action_endpoint(
        dmw::impl::NormalizedEndpointName{names->status, dmw::impl::GraphEndpointRole::Topic});
    assert(status);
    assert(status->role == dmw::impl::ActionEndpointRole::Status);

    // ROS 2 transport mapping of an Action endpoint stays consistent.
    const auto resolved =
        dmw::impl::normalize_endpoint_name(dmw::RuntimeMode::ROS2, "rq/move/_action/send_goalRequest");
    assert(resolved);
    assert(resolved->logical_name == "/move/_action/send_goal");
    assert(resolved->role == dmw::impl::GraphEndpointRole::ServiceRequest);
    const auto resolved_feedback =
        dmw::impl::normalize_endpoint_name(dmw::RuntimeMode::ROS2, "rt/move/_action/feedback");
    assert(resolved_feedback);
    assert(resolved_feedback->logical_name == "/move/_action/feedback");
}

}  // namespace

int main() {
    test_reservation_and_commit();
    test_state_machine();
    test_cancel_selection();
    test_commit_cancel_goals_and_tie_break();
    test_result_requests_and_expiry();
    test_expiry_notification_survives_other_pruning();
    test_zero_expiry_preserves_pending_result_requests();
    test_max_goal_records_and_indeterminate_fault();
    test_expiry_deadline_saturates();
    test_concurrent_accept_is_exactly_once();
    test_action_endpoint_naming();
    test_has_action_server_ros2_rules();
    return 0;
}
