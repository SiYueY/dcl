#include <atomic>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <future>
#include <string>
#include <typeindex>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"

extern "C" void dmw_test_fault_mode(unsigned mode) noexcept;
extern "C" unsigned dmw_test_child_fault_calls() noexcept;
extern "C" unsigned dmw_test_contained_calls() noexcept;
extern "C" unsigned dmw_test_participant_calls() noexcept;

namespace {

struct WriteBarrier {
    std::promise<void> entered;
    std::promise<void> resume;
    std::shared_future<void> released{resume.get_future().share()};
};

class IntType final : public eprosima::fastdds::dds::TopicDataType {
public:
    IntType(const char* name, std::shared_ptr<WriteBarrier> barrier = {})
    : barrier_(std::move(barrier)) {
        setName(name);
        m_typeSize = sizeof(int);
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        if (barrier_) {
            barrier_->entered.set_value();
            barrier_->released.wait();
        }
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
    void deleteData(void* data) override { delete static_cast<int*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }

private:
    std::shared_ptr<WriteBarrier> barrier_;
};

dmw::MessageType type(const char* name, std::shared_ptr<WriteBarrier> barrier = {}) {
    eprosima::fastdds::dds::TypeSupport support(new IntType(name, std::move(barrier)));
    auto result = dmw::fastdds::MessageTypeAdapter::create(
        std::move(support), typeid(IntType),
        &dmw::fastdds::detail::transactional_receive_commit<int>);
    assert(result);
    return std::move(result.value());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return EXIT_FAILURE;
    const auto mode = static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10));
    if (mode < 7 || mode > 18) return EXIT_FAILURE;
    const auto operation = mode > 12 ? mode - 6 : mode;
    dmw::ContextOptions options;
    options.domain_id = 142;
    auto context = dmw::Context::create(options);
    assert(context);
    dmw::NodeOptions node_options;
    node_options.node_name = "fault_test";
    auto node = context.value()->create_node(node_options);
    assert(node);
    auto barrier = std::make_shared<WriteBarrier>();
    auto entered = barrier->entered.get_future();
    auto held_writer = node.value()->create_publisher(type("dmw.test.Held", barrier), "held", {});
    assert(held_writer);
    std::unique_ptr<dmw::Publisher> writer;
    std::unique_ptr<dmw::Subscriber> reader;
    if (operation == 8 || operation == 10) {
        auto result = node.value()->create_subscriber(type("dmw.test.Fault"), "fault", {});
        assert(result);
        reader = std::move(result.value());
        auto event = reader->create_event(dmw::EventType::RequestedDeadlineMissed);
        assert(event);
    } else {
        auto result = node.value()->create_publisher(type("dmw.test.Fault"), "fault", {});
        assert(result);
        writer = std::move(result.value());
        auto event = writer->create_event(dmw::EventType::OfferedDeadlineMissed);
        assert(event);
    }
    auto pending_write = std::async(std::launch::async, [&] {
        int value = 1;
        return held_writer.value()->write(&value);
    });
    entered.wait();
    dmw_test_fault_mode(mode);
    if (operation == 9 || operation == 10) {
        // These retired setter-failure modes now perform a real native delete.
        // Its participant lock may wait for the serializer; don't intentionally
        // hold that serializer until after deletion on the same test thread.
        barrier->resume.set_value();
        assert(pending_write.get());
    }
    writer.reset();
    reader.reset();
    if (operation == 9 || operation == 10) {
        // These modes break set_listener; fixed owner teardown must not call it
        // or fault the independent write that was already admitted.
        assert(dmw_test_child_fault_calls() == 0);
        assert(!context.value()->shutdown_info().first_error);
        held_writer.value().reset();
        node.value().reset();
        assert(context.value()->shutdown());
        assert(context.value()->finalize());
        assert(dmw_test_child_fault_calls() == 0);
        return EXIT_SUCCESS;
    }
    assert(dmw_test_child_fault_calls() == 1);
    auto outcome = context.value()->shutdown_info();
    assert(outcome.state == dmw::ShutdownState::ShuttingDown);
    assert(!context.value()->is_shutdown());
    assert(outcome.first_error && outcome.first_error->code() == dmw::ErrorCode::DDSError);
    assert(outcome.retained_native_roots == 1);
    auto new_node = context.value()->create_node(node_options);
    assert(!new_node && new_node.error().code() == dmw::ErrorCode::ContextShutdown);
    auto new_root = dmw::Context::create(options);
    assert(!new_root && new_root.error().code() == dmw::ErrorCode::ProtocolFault);
    // Fault takes precedence over Busy / InvalidState while children and the
    // admitted operation still exist. It must not wait for its own lease.
    auto early_finalize = context.value()->finalize();
    assert(!early_finalize && early_finalize.error().message() == outcome.first_error->message());
    barrier->resume.set_value();
    assert(pending_write.get());
    assert(context.value()->is_shutdown());
    assert(context.value()->shutdown_info().state == dmw::ShutdownState::FaultRetained);
    assert(!context.value()->shutdown());
    held_writer.value().reset();
    node.value().reset();
    assert(!context.value()->finalize());
    context.value().reset();
    assert(dmw_test_child_fault_calls() == 1);
    assert(dmw_test_contained_calls() == 0);
    assert(dmw_test_participant_calls() == 0);
    std::_Exit(EXIT_SUCCESS);
}
