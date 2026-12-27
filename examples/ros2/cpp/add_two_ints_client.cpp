#include <dclcpp/dclcpp.hpp>

#include <dcl_example_interfaces/srv/AddTwoInts.h>
#include <dcl_example_interfaces/srv/AddTwoIntsPubSubTypes.h>

#include <chrono>
#include <cstdlib>
#include <iostream>

int main(int argc, char** argv) {
    const int64_t a = argc > 1 ? std::atoll(argv[1]) : 20;
    const int64_t b = argc > 2 ? std::atoll(argv[2]) : 22;
    try {
        dclcpp::Context::Options options;
        options.domain_id = 0;
        dclcpp::Context context(options);
        auto node = context.create_node("dcl_example_add_two_ints_client");
        using RequestType = dcl_example_interfaces::srv::AddTwoInts_RequestPubSubType;
        using ResponseType = dcl_example_interfaces::srv::AddTwoInts_ResponsePubSubType;
        auto client = node->create_client<RequestType, ResponseType>(
            "rq/add_two_intsRequest", "rr/add_two_intsReply");

        dclcpp::Executor executor(context);
        executor.add_node(node);
        bool matched = false;
        for (int i = 0; i < 100 && !matched; ++i) {
            executor.spin_once(std::chrono::milliseconds(20));
            matched = client->wait_for_service(std::chrono::milliseconds(0));
        }
        if (!matched) {
            std::cerr << "add_two_ints_client: service not available\n";
            return 1;
        }

        dcl_example_interfaces::srv::AddTwoInts_Request request;
        request.a() = a;
        request.b() = b;
        auto future = client->async_send_request(request, std::chrono::seconds(2));
        for (int i = 0; i < 200 && !future.done(); ++i) {
            executor.spin_once(std::chrono::milliseconds(20));
        }
        if (!future.done() || future.state() != dclcpp::RequestState::Succeeded) {
            std::cerr << "add_two_ints_client: request failed, status="
                      << static_cast<int>(future.state()) << '\n';
            return 1;
        }
        const auto response = future.get();
        std::cout << "Result: " << a << " + " << b << " = " << response.sum() << std::endl;

        return 0;
    } catch (const dclcpp::Error& error) {
        std::cerr << "client error: " << error.what() << '\n';
        return 1;
    }
}
