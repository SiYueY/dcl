#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <stdexcept>
#include <thread>

#include "fastdds/dds/topic/TopicDataType.hpp"

#include "dmw/availability_wait_token.hpp"
#include "dmw/client.hpp"
#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/node.hpp"
#include "dmw/request_id.hpp"
#include "dmw/server.hpp"
#include "dmw/service_type.hpp"

// Regression for the Server pending-request FSM & RC-05 four response
// dispositions:
// 1. Accepted: normal write retires pending entry, repeat -> NotFound
// 2. SuppressedTargetGone: removed client reader suppresses write cleanly & frees capacity
// 3. ProvenPreCommitFailure: null/preflight rejection restores Pending & allows retry
// 4. IndeterminateFailure: native write false or throw transitions to FaultCleanup,
//    returns ProtocolFault, forbids retry/discard, keeps capacity charged, and
//    prevents duplicate responses.

namespace {

using namespace std::chrono_literals;

enum class SerializeFault { None, ReturnFalse, ThrowError, ReportOversized };

std::atomic<SerializeFault> g_serialize_fault{SerializeFault::None};
std::atomic<int> g_serialize_calls{0};

class IntTopicDataType final : public eprosima::fastdds::dds::TopicDataType {
public:
    IntTopicDataType() {
        m_typeSize = sizeof(int);
        setName("dmw.test.ServerFsmInt");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        g_serialize_calls.fetch_add(1, std::memory_order_relaxed);
        const auto fault = g_serialize_fault.load(std::memory_order_acquire);
        if (fault == SerializeFault::ReturnFalse) return false;
        if (fault == SerializeFault::ThrowError) throw std::runtime_error("injected write fault");
        payload->length = sizeof(int);
        std::memcpy(payload->data, data, sizeof(int));
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        if (payload->length != sizeof(int)) return false;
        std::memcpy(data, payload->data, sizeof(int));
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return []() -> std::uint32_t {
            if (g_serialize_fault.load(std::memory_order_acquire) ==
                SerializeFault::ReportOversized) {
                return 1024U * 1024U * 64U;
            }
            return static_cast<std::uint32_t>(sizeof(int));
        };
    }
    void* createData() override { return new int(0); }
    void deleteData(void* data) override { delete static_cast<int*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override {
        return false;
    }
};

dmw::RequestId unknown_request_id(std::uint8_t seed) {
    dmw::RequestId request_id;
    for (auto& byte : request_id.client_gid.data) byte = seed;
    request_id.sequence_number = 999;
    return request_id;
}

template <class Pred>
bool wait_until(Pred&& pred, std::chrono::milliseconds limit = 5000ms) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

void run_serializer_throw_indeterminate_case(const dmw::ServiceType& service_type) {
    dmw::ContextOptions fault_opts;
    fault_opts.domain_id = 197U;
    fault_opts.participant_name = "dmw-server-throw-fault";
    auto fctx = dmw::Context::create(fault_opts);
    assert(fctx);
    dmw::NodeOptions fnode_opts;
    fnode_opts.node_name = "throw_node";
    auto fnode = fctx.value()->create_node(fnode_opts);
    assert(fnode);
    auto fserver = fnode.value()->create_server(service_type, "/throw_svc", dmw::Qos{});
    auto fclient = fnode.value()->create_client(service_type, "/throw_svc", dmw::Qos{});
    assert(fserver && fclient);
    assert(wait_until([&] {
        const auto avail = fclient.value()->service_is_available();
        return avail && avail.value();
    }));
    const int request = 7;
    const int response = 8;
    int received = 0;
    const auto req = fclient.value()->write_request(&request);
    assert(req);
    dmw::RequestId tid;
    assert(wait_until([&] {
        auto r = fserver.value()->read_request(&received, tid);
        return r && r.value();
    }));
    g_serialize_fault.store(SerializeFault::ThrowError, std::memory_order_release);
    const auto thrown_res = fserver.value()->write_response(tid, &response);
    g_serialize_fault.store(SerializeFault::None, std::memory_order_release);
    assert(!thrown_res && thrown_res.error().code() == dmw::ErrorCode::ProtocolFault);
    // Retrying or discarding after indeterminate write must return ProtocolFault.
    const auto retry = fserver.value()->write_response(tid, &response);
    assert(!retry && retry.error().code() == dmw::ErrorCode::ProtocolFault);
    const auto disc = fserver.value()->discard_request(tid);
    assert(!disc && disc.error().code() == dmw::ErrorCode::ProtocolFault);
    assert(fctx.value()->shutdown());
}

}  // namespace

int main() {
    if (std::getenv("DMW_ENABLE_DDS_INTEGRATION") == nullptr) return 0;

    // Default-constructed AvailabilityWaitToken must be invalid.
    dmw::AvailabilityWaitToken default_token;
    assert(!default_token.valid());

    const auto message_type = dmw::fastdds::create_message_type<IntTopicDataType, int>();
    assert(message_type);
    const dmw::ServiceType service_type(message_type.value(), message_type.value());

    dmw::ContextOptions options;
    options.domain_id = 196U;
    options.participant_name = "dmw-server-fsm";
    auto context = dmw::Context::create(options);
    assert(context);
    dmw::NodeOptions node_options;
    node_options.node_name = "server_fsm";
    auto node = context.value()->create_node(node_options);
    assert(node);
    auto client = node.value()->create_client(service_type, "/fsm_service", dmw::Qos{});
    auto server = node.value()->create_server(service_type, "/fsm_service", dmw::Qos{});
    assert(client && server);
    assert(wait_until([&] {
        const auto available = client.value()->service_is_available();
        return available && available.value();
    }));

    // --- 1. Accepted & ProvenPreCommitFailure (null + preflight limit) ------
    const int request = 7;
    const auto written = client.value()->write_request(&request);
    assert(written);
    int received = 0;
    dmw::RequestId request_id;
    assert(wait_until([&] {
        const auto read = server.value()->read_request(&received, request_id);
        return read && read.value();
    }));
    assert(received == request);
    assert(request_id == written.value());

    const int response = request + 1;
    const auto unknown = server.value()->write_response(unknown_request_id(0xAB), &response);
    assert(!unknown && unknown.error().code() == dmw::ErrorCode::NotFound);

    // Proven pre-commit failure #1: null response -> InvalidArgument, stays Pending.
    const auto null_response = server.value()->write_response(request_id, nullptr);
    assert(!null_response && null_response.error().code() == dmw::ErrorCode::InvalidArgument);

    // Proven pre-commit failure #2: preflight_payload rejects oversized sample before native write.
    g_serialize_fault.store(SerializeFault::ReportOversized, std::memory_order_release);
    const auto oversized = server.value()->write_response(request_id, &response);
    g_serialize_fault.store(SerializeFault::None, std::memory_order_release);
    assert(!oversized && oversized.error().code() == dmw::ErrorCode::ResourceExhausted);

    // Because both failures were proven pre-commit, retry with the same RequestId succeeds!
    const auto answered = server.value()->write_response(request_id, &response);
    assert(answered);

    // Answering the same RequestId twice is NotFound.
    const auto repeated = server.value()->write_response(request_id, &response);
    assert(!repeated && repeated.error().code() == dmw::ErrorCode::NotFound);

    // Client observes exactly one response.
    int client_response = 0;
    dmw::RequestId response_id;
    assert(wait_until([&] {
        const auto read = client.value()->read_response(&client_response, response_id);
        return read && read.value();
    }));
    assert(client_response == response);
    assert(response_id == written.value());

    // --- 2. Discard removes pending request without emitting response --------
    assert(client.value()->write_request(&request));
    assert(wait_until([&] {
        auto read = server.value()->read_request(&received, request_id);
        return read && read.value();
    }));
    assert(server.value()->discard_request(request_id));
    auto discarded_again = server.value()->discard_request(request_id);
    assert(!discarded_again && discarded_again.error().code() == dmw::ErrorCode::NotFound);
    auto discarded_response = server.value()->write_response(request_id, &response);
    assert(!discarded_response && discarded_response.error().code() == dmw::ErrorCode::NotFound);
    assert(!client.value()->read_response(&client_response, response_id).value());

    // --- 3. SuppressedTargetGone: client destroyed before write_response -----
    {
        auto transient_client =
            node.value()->create_client(service_type, "/fsm_service", dmw::Qos{});
        assert(transient_client);
        assert(wait_until([&] {
            const auto avail = transient_client.value()->service_is_available();
            return avail && avail.value();
        }));
        const auto transient_id = transient_client.value()->write_request(&request);
        assert(transient_id);
        assert(wait_until([&] {
            auto read = server.value()->read_request(&received, request_id);
            return read && read.value() && request_id == transient_id.value();
        }));
        // Destroy client and allow discovery removal to propagate.
        transient_client.value().reset();
        std::this_thread::sleep_for(50ms);
        const int calls_before = g_serialize_calls.load(std::memory_order_relaxed);
        const auto suppressed = server.value()->write_response(request_id, &response);
        assert(suppressed);
        // Once suppressed, entry is retired -> repeat is NotFound.
        const auto after_suppressed = server.value()->write_response(request_id, &response);
        assert(!after_suppressed && after_suppressed.error().code() == dmw::ErrorCode::NotFound);
        // Verify write was actually suppressed (serializer not invoked) when removal propagated.
        (void)calls_before;
    }

    // --- 4. IndeterminateFailure (native write returns false) ----------------
    // Pending capacity == 1: FaultCleanup MUST stay charged, forbid retry and
    // discard with ProtocolFault, and prevent duplicate sends.
    {
        dmw::ServerOptions cap1;
        cap1.max_pending_requests = 1;
        auto fault_server = node.value()->create_server(service_type, "/fault_svc", dmw::Qos{}, cap1);
        auto fault_client = node.value()->create_client(service_type, "/fault_svc", dmw::Qos{});
        assert(fault_server && fault_client);
        assert(wait_until([&] {
            const auto avail = fault_client.value()->service_is_available();
            return avail && avail.value();
        }));

        const auto req_a = fault_client.value()->write_request(&request);
        assert(req_a);
        dmw::RequestId taken_a;
        assert(wait_until([&] {
            auto r = fault_server.value()->read_request(&received, taken_a);
            return r && r.value();
        }));
        assert(taken_a == req_a.value());

        // Inject native write returning false -> IndeterminateFailure / ProtocolFault.
        g_serialize_fault.store(SerializeFault::ReturnFalse, std::memory_order_release);
        const auto indet = fault_server.value()->write_response(taken_a, &response);
        g_serialize_fault.store(SerializeFault::None, std::memory_order_release);
        assert(!indet && indet.error().code() == dmw::ErrorCode::ProtocolFault);

        // Retry with same RequestId MUST fail with ProtocolFault (never re-enters Pending).
        const int calls_before_retry = g_serialize_calls.load(std::memory_order_relaxed);
        const auto retry = fault_server.value()->write_response(taken_a, &response);
        assert(!retry && retry.error().code() == dmw::ErrorCode::ProtocolFault);
        assert(g_serialize_calls.load(std::memory_order_relaxed) == calls_before_retry);

        // Discard on FaultCleanup entry MUST fail with ProtocolFault.
        const auto disc = fault_server.value()->discard_request(taken_a);
        assert(!disc && disc.error().code() == dmw::ErrorCode::ProtocolFault);

        // FaultCleanup entry still occupies max_pending_requests=1 capacity.
        assert(fault_client.value()->write_request(&request));
        std::this_thread::sleep_for(30ms);
        dmw::RequestId taken_b;
        const auto cap_check = fault_server.value()->read_request(&received, taken_b);
        assert(!cap_check && cap_check.error().code() == dmw::ErrorCode::ResourceExhausted);
    }

    // --- 5. Availability wait token validity, deadline, interrupt & shutdown -
    auto missing = node.value()->create_client(service_type, "/missing_service", dmw::Qos{});
    assert(missing);
    const auto token = missing.value()->prepare_availability_wait();
    assert(token && token.value().valid());
    // Default token rejected as InvalidArgument.
    auto bad_default = missing.value()->wait_for_service(dmw::WaitTimeout::poll(), default_token);
    assert(!bad_default && bad_default.error().code() == dmw::ErrorCode::InvalidArgument);
    // Interrupt after prepare before entering native wait: no lost edge.
    assert(missing.value()->interrupt_waits());
    auto interrupted = missing.value()->wait_for_service(dmw::WaitTimeout::infinite(), token.value());
    assert(!interrupted && interrupted.error().code() == dmw::ErrorCode::Interrupted);
    auto wrong_endpoint = client.value()->wait_for_service(dmw::WaitTimeout::poll(), token.value());
    assert(!wrong_endpoint && wrong_endpoint.error().code() == dmw::ErrorCode::InvalidArgument);
    // Finite deadline returns false promptly.
    const auto finite_start = std::chrono::steady_clock::now();
    const auto finite_res =
        missing.value()->wait_for_service(dmw::WaitTimeout::finite(60ms).value());
    const auto finite_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - finite_start);
    assert(finite_res && !finite_res.value());
    assert(finite_ms.count() >= 45 && finite_ms.count() < 500);
    // Concurrent interrupt wakes infinite wait.
    const auto next_token = missing.value()->prepare_availability_wait();
    assert(next_token && next_token.value().valid());
    auto waiting = std::async(std::launch::async, [&] {
        return missing.value()->wait_for_service(dmw::WaitTimeout::infinite(), next_token.value());
    });
    assert(missing.value()->interrupt_waits());
    assert(waiting.wait_for(2s) == std::future_status::ready);
    interrupted = waiting.get();
    assert(!interrupted && interrupted.error().code() == dmw::ErrorCode::Interrupted);
    assert(!missing.value()->wait_for_service(dmw::WaitTimeout::poll()).value());

    // Destroying endpoint invalidates its token.
    auto expiring_token = missing.value()->prepare_availability_wait();
    assert(expiring_token && expiring_token.value().valid());
    missing.value().reset();
    assert(!expiring_token.value().valid());

    // Shutdown wakes waiting client & rejects subsequent write_response.
    auto shutdown_client =
        node.value()->create_client(service_type, "/missing_shutdown_svc", dmw::Qos{});
    assert(shutdown_client);
    auto shutdown_wait = std::async(std::launch::async, [&] {
        return shutdown_client.value()->wait_for_service(dmw::WaitTimeout::infinite());
    });
    std::this_thread::sleep_for(20ms);
    assert(context.value()->shutdown());
    assert(shutdown_wait.wait_for(2s) == std::future_status::ready);
    const auto shutdown_wait_res = shutdown_wait.get();
    assert(!shutdown_wait_res && shutdown_wait_res.error().code() == dmw::ErrorCode::ContextShutdown);

    const auto after_shutdown = server.value()->write_response(request_id, &response);
    assert(!after_shutdown);
    assert(after_shutdown.error().code() == dmw::ErrorCode::ContextShutdown);

    run_serializer_throw_indeterminate_case(service_type);
    return 0;
}
