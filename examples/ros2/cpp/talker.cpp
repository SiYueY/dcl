#include <dclcpp/dclcpp.hpp>

#include <dcl_example_interfaces/msg/HelloWorld.h>
#include <dcl_example_interfaces/msg/HelloWorldPubSubTypes.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

int main(int argc, char** argv) {
    const int count = argc > 1 ? std::atoi(argv[1]) : 5;
    const int messages = count > 0 ? count : 5;
    try {
        dclcpp::Context::Options options;
        options.domain_id = 0;
        dclcpp::Context context(options);
        auto node = context.create_node("dcl_example_talker");
        const auto qos = dclcpp::QoS::reliable(10);
        auto publisher = node->create_publisher<dcl_example_interfaces::msg::HelloWorldPubSubType>(
            "rt/dcl_example_topic", qos);

        for (int i = 0; i < 200 && publisher->get_subscriber_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        for (int i = 0; i < messages; ++i) {
            dcl_example_interfaces::msg::HelloWorld message;
            message.text() = "Hello World";
            message.count() = i;
            publisher->publish(message);
            std::cout << "Publishing: '" << message.text() << "' " << message.count() << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));

        return 0;
    } catch (const dclcpp::Error& error) {
        std::cerr << "talker error: " << error.what() << '\n';
        return 1;
    }
}
