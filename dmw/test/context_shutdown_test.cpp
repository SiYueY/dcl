#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <typeindex>
#include <utility>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"

namespace {

struct SerializationBarrier {
    std::promise<void> entered;
    std::promise<void> resume;
    std::shared_future<void> released{resume.get_future().share()};
    std::atomic<bool> block_creation{false};
};

class BlockingIntType final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit BlockingIntType(std::shared_ptr<SerializationBarrier> barrier)
    : barrier_(std::move(barrier)) {
        setName("dmw.test.ShutdownBlockedWrite");
        m_typeSize = sizeof(int);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        barrier_->entered.set_value();
        barrier_->released.wait();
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

    bool is_bounded() const override {
        if (barrier_->block_creation.exchange(false, std::memory_order_acq_rel)) {
            barrier_->entered.set_value();
            barrier_->released.wait();
        }
        return false;
    }

private:
    std::shared_ptr<SerializationBarrier> barrier_;
};

}  // namespace

void test_shutdown_drains_write() {
    dmw::ContextOptions options;
    options.domain_id = 138;
    auto context = dmw::Context::create(options);
    assert(context);
    assert(context.value()->shutdown_info().state == dmw::ShutdownState::Active);
    auto premature = context.value()->finalize();
    assert(!premature);
    assert(premature.error().code() == dmw::ErrorCode::InvalidState);
    dmw::NodeOptions node_options;
    node_options.node_name = "shutdown_test";
    auto node = context.value()->create_node(node_options);
    assert(node);
    auto barrier = std::make_shared<SerializationBarrier>();
    auto entered = barrier->entered.get_future();
    eprosima::fastdds::dds::TypeSupport support(new BlockingIntType(barrier));
    auto type =
        dmw::fastdds::MessageTypeAdapter::create(std::move(support), typeid(BlockingIntType));
    assert(type);
    auto publisher = node.value()->create_publisher(type.value(), "blocked_write", dmw::Qos{});
    auto wait_set = context.value()->create_wait_set();
    assert(publisher);
    assert(wait_set);

    int value = 17;
    auto write = std::async(std::launch::async, [&] { return publisher.value()->write(&value); });
    entered.wait();
    auto interrupted_wait = std::async(
        std::launch::async, [&] { return wait_set.value()->wait(dmw::WaitTimeout::infinite()); });
    auto shutdown = std::async(std::launch::async, [&] { return context.value()->shutdown(); });

    // An interrupted public wait proves admission has closed. The serializer
    // barrier keeps an admitted operation live, so logical shutdown is not
    // terminal yet. No native timing assumption or fixed sleep is involved.
    auto interrupted = interrupted_wait.get();
    assert(!interrupted);
    assert(interrupted.error().code() == dmw::ErrorCode::ContextShutdown);
    assert(!context.value()->is_shutdown());
    assert(context.value()->shutdown_info().state == dmw::ShutdownState::ShuttingDown);
    auto rejected = context.value()->create_clock(dmw::ClockType::Steady);
    assert(!rejected);
    assert(rejected.error().code() == dmw::ErrorCode::ContextShutdown);

    barrier->resume.set_value();
    auto written = write.get();
    auto stopped = shutdown.get();
    assert(written);
    assert(stopped);
    assert(context.value()->is_shutdown());
    assert(context.value()->shutdown_info().state == dmw::ShutdownState::Shutdown);
    auto busy = context.value()->finalize();
    assert(!busy);
    assert(busy.error().code() == dmw::ErrorCode::Busy);
    publisher.value().reset();
    wait_set.value().reset();
    node.value().reset();
    std::promise<void> finalize_start;
    auto start = finalize_start.get_future().share();
    auto first_finalize = std::async(std::launch::async, [&] {
        start.wait();
        return context.value()->finalize();
    });
    auto second_finalize = std::async(std::launch::async, [&] {
        start.wait();
        return context.value()->finalize();
    });
    finalize_start.set_value();
    auto finalized = first_finalize.get();
    auto joined = second_finalize.get();
    assert(finalized);
    assert(joined);
    assert(context.value()->shutdown_info().state == dmw::ShutdownState::Destroyed);
    auto repeated = context.value()->finalize();
    assert(repeated);
    auto repeated_shutdown = context.value()->shutdown();
    assert(repeated_shutdown);
    assert(context.value()->shutdown_info().state == dmw::ShutdownState::Destroyed);
}

void test_shutdown_wins_factory_publication() {
    dmw::ContextOptions options;
    options.domain_id = 139;
    auto context = dmw::Context::create(options);
    assert(context);
    dmw::NodeOptions node_options;
    node_options.node_name = "factory_shutdown_test";
    auto node = context.value()->create_node(node_options);
    auto wait_set = context.value()->create_wait_set();
    assert(node);
    assert(wait_set);
    auto barrier = std::make_shared<SerializationBarrier>();
    auto entered = barrier->entered.get_future();
    eprosima::fastdds::dds::TypeSupport support(new BlockingIntType(barrier));
    auto type =
        dmw::fastdds::MessageTypeAdapter::create(std::move(support), typeid(BlockingIntType));
    assert(type);
    // Register the type once so the second create_publisher enters acquire_type()'s
    // compatibility check (which invokes is_bounded() regardless of DataSharing policy).
    auto seed_publisher = node.value()->create_publisher(type.value(), "seed_topic", dmw::Qos{});
    assert(seed_publisher);
    barrier->block_creation.store(true, std::memory_order_release);
    auto factory = std::async(std::launch::async, [&] {
        return node.value()->create_publisher(type.value(), "close_wins", dmw::Qos{});
    });
    entered.wait();
    auto interrupted_wait = std::async(
        std::launch::async, [&] { return wait_set.value()->wait(dmw::WaitTimeout::infinite()); });
    auto shutdown = std::async(std::launch::async, [&] { return context.value()->shutdown(); });
    auto interrupted = interrupted_wait.get();
    assert(!interrupted);
    assert(interrupted.error().code() == dmw::ErrorCode::ContextShutdown);
    assert(!context.value()->is_shutdown());
    barrier->resume.set_value();
    auto rejected = factory.get();
    assert(!rejected);
    assert(rejected.error().code() == dmw::ErrorCode::ContextShutdown);
    auto stopped = shutdown.get();
    assert(stopped);
    assert(context.value()->is_shutdown());
}

int main() {
    test_shutdown_drains_write();
    test_shutdown_wins_factory_publication();
    dmw::ContextOptions ros_options;
    ros_options.domain_id = 140;
    ros_options.runtime_mode = dmw::RuntimeMode::ROS2;
    auto ros_context = dmw::Context::create(ros_options);
    assert(ros_context);
    auto stopped = ros_context.value()->shutdown();
    assert(stopped);
    auto finalized = ros_context.value()->finalize();
    assert(finalized);
    assert(ros_context.value()->shutdown_info().state == dmw::ShutdownState::Destroyed);
}
