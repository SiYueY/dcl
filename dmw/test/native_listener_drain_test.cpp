#include <atomic>
#include <cassert>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/DomainParticipantListener.hpp>

namespace {
using namespace std::chrono_literals;
using eprosima::fastrtps::types::ReturnCode_t;
using Discovery = eprosima::fastrtps::rtps::ParticipantDiscoveryInfo;
using Participant = eprosima::fastdds::dds::DomainParticipant;

class BlockingListener final : public eprosima::fastdds::dds::DomainParticipantListener {
public:
    std::promise<void> entered;
    std::promise<void> resume;
    std::shared_future<void> released{resume.get_future().share()};
    std::atomic<bool> first{true};

    void on_participant_discovery(Participant*, Discovery&& info) override {
        if (info.status != Discovery::DISCOVERED_PARTICIPANT || !first.exchange(false)) return;
        entered.set_value();
        released.wait();
    }
};

class CountingListener final : public eprosima::fastdds::dds::DomainParticipantListener {
public:
    std::promise<void> seen;
    std::atomic<bool> first{true};
    void on_participant_discovery(Participant*, Discovery&& info) override {
        if (info.status == Discovery::DISCOVERED_PARTICIPANT && first.exchange(false))
            seen.set_value();
    }
};
}  // namespace

int main() {
    auto* factory = eprosima::fastdds::dds::DomainParticipantFactory::get_instance();
    auto listener = std::make_unique<BlockingListener>();
    auto entered = listener->entered.get_future();
    auto qos = factory->get_default_participant_qos();
    qos.name("dcl-native-listener-owner");
    auto* owner = factory->create_participant(174, qos, listener.get());
    assert(owner);
    // Participant creation can itself dispatch discovery on some native
    // configurations. Keep that transaction off the coordinating thread.
    auto remote =
        std::async(std::launch::async, [&] { return factory->create_participant(174, qos); });
    assert(entered.wait_for(5s) == std::future_status::ready);
    std::promise<void> setter_entered;
    auto started = setter_entered.get_future();
    auto detach = std::async(std::launch::async, [&] {
        setter_entered.set_value();
        return owner->set_listener(nullptr);
    });
    started.wait();
    const bool drained = detach.wait_for(100ms) == std::future_status::timeout;
    // Always release the controlled callback, including on a known-unsafe SDK,
    // so a failing regression does not leave a blocked worker or future.
    listener->resume.set_value();
    assert(detach.wait_for(5s) == std::future_status::ready);
    assert(detach.get() == ReturnCode_t::RETCODE_OK);
    assert(remote.wait_for(5s) == std::future_status::ready);
    auto* peer = remote.get();
    assert(peer);
    std::cout << "native listener setter drained active callback=" << drained << '\n';
    if (!drained) {
        assert(factory->delete_participant(peer) == ReturnCode_t::RETCODE_OK);
        assert(factory->delete_participant(owner) == ReturnCode_t::RETCODE_OK);
        return 2;
    }
    // A successful detach must let its caller destroy the old listener.
    listener.reset();
    auto replacement = std::make_unique<CountingListener>();
    auto notified = replacement->seen.get_future();
    assert(owner->set_listener(replacement.get()) == ReturnCode_t::RETCODE_OK);
    auto* newcomer = factory->create_participant(174, qos);
    assert(newcomer);
    assert(notified.wait_for(5s) == std::future_status::ready);
    assert(owner->set_listener(nullptr) == ReturnCode_t::RETCODE_OK);
    replacement.reset();
    assert(factory->delete_participant(newcomer) == ReturnCode_t::RETCODE_OK);
    assert(factory->delete_participant(peer) == ReturnCode_t::RETCODE_OK);
    assert(factory->delete_participant(owner) == ReturnCode_t::RETCODE_OK);
}
