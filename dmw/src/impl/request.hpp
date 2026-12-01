#ifndef DMW_IMPL__REQUEST_HPP_
#define DMW_IMPL__REQUEST_HPP_

#include "impl/retained_listener.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <fastdds/dds/publisher/DataWriterListener.hpp>
#include <fastdds/dds/subscriber/DataReaderListener.hpp>
#include <fastdds/rtps/common/Guid.h>

#include "impl/lock_rank.hpp"
#include "impl/discovery_graph.hpp"
#include "impl/logical_wait_observer.hpp"

namespace dmw {

namespace impl {

/// Tracks matched request readers and response writers by remote endpoint GUID.
class RequestState {
public:
    explicit RequestState(
        std::weak_ptr<DiscoveryGraph> graph = {}, std::string request_topic = {},
        std::string request_type = {}, std::string response_topic = {},
        std::string response_type = {}, bool require_node_association = false) noexcept
    : graph_(std::move(graph)),
      request_topic_(std::move(request_topic)),
      request_type_(std::move(request_type)),
      response_topic_(std::move(response_topic)),
      response_type_(std::move(response_type)),
      require_node_association_(require_node_association) {}

    void set_wake_observer(std::weak_ptr<LogicalWaitObserver> observer) noexcept {
        std::lock_guard lock(mutex_);
        wake_observer_ = std::move(observer);
    }

    void observe_request_reader(
        const eprosima::fastdds::dds::InstanceHandle_t& handle, std::int32_t change) {
        update(request_endpoints_, handle, change);
    }

    void observe_response_writer(
        const eprosima::fastdds::dds::InstanceHandle_t& handle, std::int32_t change) {
        update(response_endpoints_, handle, change);
    }

    bool is_available() const {
        // Do not hold the request-state lock while entering the discovery
        // graph.  It has a lower rank, and a DDS callback is deliberately only
        // a local snapshot rather than discovery authority.
        std::vector<EndpointCount> requests;
        std::vector<EndpointCount> responses;
        std::weak_ptr<DiscoveryGraph> graph;
        std::string request_topic;
        std::string request_type;
        std::string response_topic;
        std::string response_type;
        {
            std::lock_guard lock(mutex_);
            if (degraded_) return false;
            requests = request_endpoints_;
            responses = response_endpoints_;
            graph = graph_;
            request_topic = request_topic_;
            request_type = request_type_;
            response_topic = response_topic_;
            response_type = response_type_;
        }

        const auto discovery = graph.lock();
        if (discovery && discovery->health() != DiscoveryHealth::Healthy) return false;

        // Collect unique participant prefixes that have at least one matched
        // request reader AND at least one matched response writer.
        std::vector<GuidPrefix> candidate_prefixes;
        for (const auto& request : requests) {
            const auto& prefix = request.guid.guidPrefix;
            if (std::find(candidate_prefixes.begin(), candidate_prefixes.end(), prefix) !=
                candidate_prefixes.end()) {
                continue;
            }
            const bool has_response = std::any_of(
                responses.begin(), responses.end(),
                [&prefix](const EndpointCount& value) { return value.guid.guidPrefix == prefix; });
            if (has_response) candidate_prefixes.push_back(prefix);
        }

        for (const auto& prefix : candidate_prefixes) {
            if (!discovery) return true;
            std::vector<eprosima::fastrtps::rtps::GUID_t> matched_req;
            for (const auto& value : requests) {
                if (value.guid.guidPrefix == prefix) matched_req.push_back(value.guid);
            }
            std::vector<eprosima::fastrtps::rtps::GUID_t> matched_resp;
            for (const auto& value : responses) {
                if (value.guid.guidPrefix == prefix) matched_resp.push_back(value.guid);
            }
            const auto pairing = discovery->service(
                prefix, request_topic, request_type, response_topic, response_type,
                require_node_association_, &matched_req, &matched_resp);
            if (pairing == ServiceState::Unavailable) return false;
            if (pairing == ServiceState::Complete) return true;
        }
        return false;
    }

    bool is_degraded() const noexcept {
        std::lock_guard lock(mutex_);
        const auto graph = graph_.lock();
        return degraded_ || (graph && graph->health() != DiscoveryHealth::Healthy);
    }

    void degrade() noexcept {
        std::shared_ptr<LogicalWaitObserver> observer;
        {
            std::lock_guard lock(mutex_);
            degraded_ = true;
            request_endpoints_.clear();
            response_endpoints_.clear();
            observer = wake_observer_.lock();
        }
        if (observer) observer->wake();
    }

private:
    using GuidPrefix = eprosima::fastrtps::rtps::GuidPrefix_t;

    struct EndpointCount {
        eprosima::fastrtps::rtps::GUID_t guid;
        std::size_t count{0};
    };

    void update(
        std::vector<EndpointCount>& endpoints,
        const eprosima::fastdds::dds::InstanceHandle_t& handle, std::int32_t change) {
        if (!handle.isDefined() || change == 0) return;
        const auto guid = eprosima::fastrtps::rtps::iHandle2GUID(handle);
        if (guid == eprosima::fastrtps::rtps::GUID_t::unknown() ||
            guid.guidPrefix == eprosima::fastrtps::rtps::c_GuidPrefix_Unknown) {
            return;
        }

        std::shared_ptr<LogicalWaitObserver> observer;
        {
            std::lock_guard lock(mutex_);
            const auto found = std::find_if(
                endpoints.begin(), endpoints.end(),
                [&guid](const EndpointCount& candidate) { return candidate.guid == guid; });
            if (change > 0) {
                if (found == endpoints.end()) {
                    endpoints.push_back(EndpointCount{guid, static_cast<std::size_t>(change)});
                } else {
                    found->count += static_cast<std::size_t>(change);
                }
            } else if (found != endpoints.end()) {
                const auto decrement = static_cast<std::size_t>(-static_cast<std::int64_t>(change));
                if (decrement >= found->count) {
                    endpoints.erase(found);
                } else {
                    found->count -= decrement;
                }
            }
            observer = wake_observer_.lock();
        }
        if (observer) observer->wake();
    }

    mutable RankedMutex<LockRank::RequestState> mutex_;
    bool degraded_{false};
    std::vector<EndpointCount> request_endpoints_;
    std::vector<EndpointCount> response_endpoints_;
    std::weak_ptr<LogicalWaitObserver> wake_observer_;
    std::weak_ptr<DiscoveryGraph> graph_;
    std::string request_topic_;
    std::string request_type_;
    std::string response_topic_;
    std::string response_type_;
    bool require_node_association_{false};
};

/// Keeps a DDS listener alive until every callback that entered before its
/// removal has returned.  Fast DDS does not make endpoint deletion a
/// substitute for draining user callbacks, so endpoint owners call
/// close_and_drain() after set_listener(nullptr) and before deleting the DDS
/// endpoint.
class CallbackInFlightGate {
public:
    class Guard {
    public:
        Guard() noexcept = default;
        explicit Guard(CallbackInFlightGate* gate) noexcept : gate_(gate) {}
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Guard(Guard&& other) noexcept : gate_(std::exchange(other.gate_, nullptr)) {}
        Guard& operator=(Guard&& other) noexcept {
            if (this != &other) {
                release();
                gate_ = std::exchange(other.gate_, nullptr);
            }
            return *this;
        }
        ~Guard() { release(); }
        explicit operator bool() const noexcept { return gate_ != nullptr; }

    private:
        void release() noexcept {
            if (gate_ == nullptr) return;
            std::lock_guard lock(gate_->mutex_);
            --gate_->callbacks_in_flight_;
            if (gate_->callbacks_in_flight_ == 0) gate_->cv_.notify_all();
            gate_ = nullptr;
        }
        CallbackInFlightGate* gate_{nullptr};
    };

    Guard enter() noexcept {
        std::lock_guard lock(mutex_);
        if (!accepting_callbacks_) return Guard{};
        ++callbacks_in_flight_;
        return Guard(this);
    }

    void close_and_drain() noexcept {
        std::unique_lock lock(mutex_);
        accepting_callbacks_ = false;
        cv_.wait(lock, [this] { return callbacks_in_flight_ == 0; });
    }

private:
    mutable RankedMutex<LockRank::ListenerState> mutex_;
    std::condition_variable_any cv_;
    bool accepting_callbacks_{true};
    std::size_t callbacks_in_flight_{0};
};

class RequestWriterListener final : public eprosima::fastdds::dds::DataWriterListener,
                                    public RetainedListener {
public:
    explicit RequestWriterListener(std::weak_ptr<RequestState> state) noexcept
    : state_(std::move(state)) {}

    void on_publication_matched(
        eprosima::fastdds::dds::DataWriter*,
        const eprosima::fastdds::dds::PublicationMatchedStatus& status) override {
        const auto callback = callbacks_.enter();
        if (!callback) return;
        if (const auto state = state_.lock()) {
            try {
                state->observe_request_reader(
                    status.last_subscription_handle, status.current_count_change);
            } catch (...) {
                state->degrade();
            }
        }
    }

    void close_and_drain() noexcept { callbacks_.close_and_drain(); }

private:
    std::weak_ptr<RequestState> state_;
    CallbackInFlightGate callbacks_;
};

}  // namespace impl
}  // namespace dmw

#endif  // DMW_IMPL__REQUEST_HPP_
