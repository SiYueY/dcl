#include <cassert>
#include <cstdlib>
#include <cstring>
#include <future>
#include <typeindex>
#include <string>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"

#ifdef DMW_TEST_NATIVE_CREATION_FAULT
#include "impl/process_lifetime.hpp"

extern "C" void dmw_test_fault_mode(unsigned mode) noexcept;
extern "C" unsigned dmw_test_probe_creation_listeners();

namespace dmw::impl {
class ProcessLifetimeTestAccess {
public:
    static void check_unknown_root() {
        auto& owner = ProcessLifetime::instance();
        const auto* node = owner.participants_;
        assert(node && !node->participant && node->listener && !node->backing);
        assert(node->outcome->snapshot().state == ShutdownState::FaultRetained);
        assert(owner.quarantined_participant_count() == 1);
    }
};
}  // namespace dmw::impl
#endif

namespace {

// This test exercises real DDS entity creation and teardown, not sample I/O.
class QuotaType final : public eprosima::fastdds::dds::TopicDataType {
public:
    QuotaType() {
        setName("dmw.test.QuotaType");
        m_typeSize = sizeof(int);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        std::memcpy(payload->data, data, sizeof(int));
        payload->length = sizeof(int);
        return true;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        if (payload->length != sizeof(int)) return false;
        std::memcpy(data, payload->data, sizeof(int));
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return static_cast<std::uint32_t>(sizeof(int)); };
    }

    void* createData() override { return new int(0); }

    void deleteData(void* value) override { delete static_cast<int*>(value); }

    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

dmw::MessageType message_type() {
    eprosima::fastdds::dds::TypeSupport support(new QuotaType());
    auto type = dmw::fastdds::MessageTypeAdapter::create(
        std::move(support), typeid(QuotaType),
        &dmw::fastdds::detail::transactional_receive_commit<int>);
    assert(type);
    return std::move(type.value());
}

void expect_exhausted(const dmw::Error& error) {
    assert(error.code() == dmw::ErrorCode::ResourceExhausted);
}

}  // namespace

#ifdef DMW_TEST_NATIVE_CREATION_FAULT
int main(int argc, char** argv) {
    if (argc != 2) return EXIT_FAILURE;
    const std::string role(argv[1]);
    const unsigned mode =
        role == "root"
            ? 25
            : (role == "publisher" || role == "client_writer" || role == "server_writer" ? 26 : 27);
    dmw::ContextOptions options;
    options.domain_id = 148;
    if (role == "root") {
        dmw_test_fault_mode(mode);
        bool original_exception = false;
        try {
            (void)dmw::Context::create(options);
        } catch (int value) {
            original_exception = value == 25;
        }
        assert(original_exception);
        dmw::impl::ProcessLifetimeTestAccess::check_unknown_root();
        assert(dmw_test_probe_creation_listeners() == 4);
    } else {
        auto context = dmw::Context::create(options);
        assert(context);
        dmw::NodeOptions node_options;
        node_options.node_name = "creation_fault";
        auto node = context.value()->create_node(node_options);
        assert(node);
        const auto type = message_type();
        const dmw::ServiceType service(type, type);
        dmw_test_fault_mode(mode);
        bool original_exception = false;
        try {
            if (role == "publisher")
                (void)node.value()->create_publisher(type, "sample", {});
            else if (role == "subscriber")
                (void)node.value()->create_subscriber(type, "sample", {});
            else if (role == "client_writer" || role == "client_reader")
                (void)node.value()->create_client(service, "service", {});
            else if (role == "server_writer" || role == "server_reader")
                (void)node.value()->create_server(service, "service", {});
            else
                return EXIT_FAILURE;
        } catch (int value) {
            original_exception = value == static_cast<int>(mode);
        }
        assert(original_exception);
        auto outcome = context.value()->shutdown_info();
        assert(outcome.state == dmw::ShutdownState::FaultRetained);
        assert(outcome.first_error && outcome.retained_native_roots == 1);
        assert(!context.value()->shutdown());
        assert(!context.value()->finalize());
        node.value().reset();
        context.value().reset();
        const unsigned expected =
            role == "client_reader" ? 3
                                    : (role == "client_writer" || role == "server_writer" || role == "publisher" ? 1
                                       : (role == "subscriber" ? 2 : 0));
        assert(dmw_test_probe_creation_listeners() == expected);
    }
    auto rejected = dmw::Context::create(options);
    assert(!rejected && rejected.error().code() == dmw::ErrorCode::ProtocolFault);
    // This isolated irreversible-fault test does not qualify native static
    // exit cleanup or leaks. Native bindings intentionally remain retained.
    std::_Exit(EXIT_SUCCESS);
}
#else
int main() {
    dmw::ContextOptions options;
    options.domain_id = 145;
    options.native_limits.max_nodes = 1;
    options.native_limits.max_endpoints = 2;
    auto context = dmw::Context::create(options);
    assert(context);
    dmw::NodeOptions node_options;
    node_options.node_name = "quota_node";
    auto node = context.value()->create_node(node_options);
    assert(node);
    auto rejected_node = context.value()->create_node(node_options);
    assert(!rejected_node);
    expect_exhausted(rejected_node.error());

    const auto type = message_type();
    auto publisher = node.value()->create_publisher(type, "sample", {});
    auto subscriber = node.value()->create_subscriber(type, "sample", {});
    assert(publisher && subscriber);
    auto extra = node.value()->create_publisher(type, "extra", {});
    assert(!extra);
    expect_exhausted(extra.error());

    publisher.value().reset();
    const dmw::ServiceType service(type, type);
    auto rejected_client = node.value()->create_client(service, "service", {});
    assert(!rejected_client);
    expect_exhausted(rejected_client.error());  // Two endpoint slots must be reserved together.
    subscriber.value().reset();
    auto client = node.value()->create_client(service, "service", {});
    assert(client);
    auto rejected_server = node.value()->create_server(service, "service", {});
    assert(!rejected_server);
    expect_exhausted(rejected_server.error());
    client.value().reset();
    auto server = node.value()->create_server(service, "service", {});
    assert(server);
    server.value().reset();

    publisher = node.value()->create_publisher(type, "retained_parent", {});
    assert(publisher);
    node.value().reset();
    rejected_node = context.value()->create_node(node_options);
    assert(!rejected_node);
    expect_exhausted(rejected_node.error());  // A live endpoint retains its Node backing quota.
    publisher.value().reset();

    std::promise<void> start;
    auto ready = start.get_future().share();
    auto create = [&] {
        ready.wait();
        return context.value()->create_node(node_options);
    };
    auto first_future = std::async(std::launch::async, create);
    auto second_future = std::async(std::launch::async, create);
    start.set_value();
    auto first = first_future.get();
    auto second = second_future.get();
    assert(static_cast<bool>(first) != static_cast<bool>(second));
    if (first) {
        expect_exhausted(second.error());
        first.value().reset();
    } else {
        expect_exhausted(first.error());
        second.value().reset();
    }
    assert(context.value()->shutdown());
    assert(context.value()->finalize());

    {
        auto bounded_options = options;
        bounded_options.native_limits.max_samples = 2;
        bounded_options.native_limits.max_samples_per_instance = 2;
        bounded_options.native_limits.allocated_samples = 2;
        auto bounded = dmw::Context::create(bounded_options);
        assert(bounded);
        auto bounded_node = bounded.value()->create_node(node_options);
        assert(bounded_node);
        dmw::Qos requested;
        assert(requested.set_history({dmw::HistoryKind::KeepLast, 3}));
        auto too_deep = bounded_node.value()->create_publisher(type, "bounded", requested);
        assert(!too_deep && too_deep.error().code() == dmw::ErrorCode::InvalidArgument);
        assert(requested.set_history({dmw::HistoryKind::KeepLast, 2}));
        auto accepted = bounded_node.value()->create_publisher(type, "bounded", requested);
        assert(accepted && accepted.value()->actual_qos().value().history().depth == 2);
        accepted.value().reset();
        bounded_node.value().reset();
        assert(bounded.value()->shutdown());
        assert(bounded.value()->finalize());
    }

    // ROS graph metadata is a real pair of Context-owned endpoints and is
    // charged even when the application has created no publishers/readers.
    options.domain_id = 146;
    options.runtime_mode = dmw::RuntimeMode::ROS2;
    options.native_limits.max_endpoints = 1;
    auto insufficient = dmw::Context::create(options);
    assert(!insufficient);
    expect_exhausted(insufficient.error());
    options.native_limits.max_endpoints = 2;
    auto metadata = dmw::Context::create(options);
    assert(metadata);
    node = metadata.value()->create_node(node_options);
    assert(node);
    extra = node.value()->create_publisher(type, "extra", {});
    assert(!extra);
    expect_exhausted(extra.error());
    node.value().reset();
    assert(metadata.value()->shutdown());
    assert(metadata.value()->finalize());
}
#endif
