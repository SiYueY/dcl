#include <dclcpp/dclcpp.hpp>

#include <dcl_example_interfaces/msg/HelloWorld.h>
#include <dcl_example_interfaces/msg/HelloWorldPubSubTypes.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>

namespace {
volatile std::sig_atomic_t g_stop = 0;

void handle_signal(int) { g_stop = 1; }
}  // namespace

int main(int argc, char** argv) {
    const int expected = argc > 1 ? std::atoi(argv[1]) : 0;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    try {
        dclcpp::Context::Options options;
        options.domain_id = 0;
        dclcpp::Context context(options);
        auto node = context.create_node("dcl_example_listener");
        std::atomic<int> received{0};
        const auto qos = dclcpp::QoS::reliable(10);
        auto subscriber =
            node->create_subscriber<dcl_example_interfaces::msg::HelloWorldPubSubType>(
                "rt/dcl_example_topic", qos,
                [&received](const dcl_example_interfaces::msg::HelloWorld& message) {
                    std::cout << "I heard: '" << message.text() << "' " << message.count()
                              << std::endl;
                    ++received;
                });

        dclcpp::Executor executor(context);
        executor.add_node(node);
        while (g_stop == 0) {
            executor.spin_once(std::chrono::milliseconds(100));
            if (expected > 0 && received.load() >= expected) break;
        }

        return 0;
    } catch (const dclcpp::Error& error) {
        std::cerr << "listener error: " << error.what() << '\n';
        return 1;
    }
}
