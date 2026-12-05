// A stock Fast DDS process must not receive implicitly generated XTypes
// metadata from ordinary DMW graph and typed endpoints.
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantListener.hpp>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.h>
#include <fastdds/rtps/builtin/data/WriterProxyData.h>

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <spawn.h>
#include <sys/wait.h>
#include <signal.h>

extern char** environ;

namespace {
namespace fd = eprosima::fastdds::dds;
namespace rt = eprosima::fastrtps::rtps;

class Observer final : public fd::DomainParticipantListener {
public:
    void on_publisher_discovery(
        fd::DomainParticipant*, rt::WriterDiscoveryInfo&& info) override {
        if (info.status != rt::WriterDiscoveryInfo::DISCOVERED_WRITER) return;
        const auto topic = info.info.topicName().to_string();
        if (topic != "rt/dmw_graph_topic" && topic != "ros_discovery_info") return;
        std::ostringstream prefix;
        prefix << info.info.guid().guidPrefix;
        const bool clean = !info.info.has_type_id() && !info.info.has_type() &&
                           !info.info.has_type_information();
        std::lock_guard<std::mutex> lock(mutex_);
        auto& entry = observed_[prefix.str()];
        if (topic == "rt/dmw_graph_topic") entry.typed = true;
        else entry.graph = true;
        entry.clean = entry.clean && clean;
    }

    bool verified() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& item : observed_) {
            const auto& e = item.second;
            if (e.typed && e.graph && e.clean) return true;
        }
        return false;
    }

private:
    struct Entry { bool typed{false}; bool graph{false}; bool clean{true}; };
    std::mutex mutex_;
    std::map<std::string, Entry> observed_;
};
}  // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    const char* domain = std::getenv("ROS_DOMAIN_ID");
    assert(domain != nullptr);
    Observer observer;
    auto* factory = fd::DomainParticipantFactory::get_instance();
    fd::DomainParticipantQos qos;
    factory->get_default_participant_qos(qos);
    qos.transport().use_builtin_transports = false;
    qos.transport().user_transports.push_back(
        std::make_shared<eprosima::fastdds::rtps::UDPv4TransportDescriptor>());
    qos.wire_protocol().builtin.typelookup_config.use_client = false;
    qos.wire_protocol().builtin.typelookup_config.use_server = false;
    auto* participant = factory->create_participant(std::atoi(domain), qos, &observer);
    assert(participant);
    pid_t child{};
    char* child_args[]{argv[1], nullptr};
    assert(posix_spawn(&child, argv[1], nullptr, nullptr, child_args, environ) == 0);
    int status{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(55);
    bool exited = false;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto result = waitpid(child, &status, WNOHANG);
        assert(result >= 0);
        if (result == child) { exited = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!exited) { kill(child, SIGKILL); (void)waitpid(child, &status, 0); }
    const auto verified = observer.verified();
    assert(factory->delete_participant(participant) ==
           eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
    assert(exited && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(verified);
}
