#include <dclcpp/dclcpp.hpp>

#include <dcl_example_interfaces/srv/AddTwoInts.h>
#include <dcl_example_interfaces/srv/AddTwoIntsPubSubTypes.h>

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
    const int max_requests = argc > 1 ? std::atoi(argv[1]) : 0;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    try {
        dclcpp::Context::Options options;
        options.domain_id = 0;
        dclcpp::Context context(options);
        auto node = context.create_node("dcl_example_add_two_ints_server");
        using RequestType = dcl_example_interfaces::srv::AddTwoInts_RequestPubSubType;
        using ResponseType = dcl_example_interfaces::srv::AddTwoInts_ResponsePubSubType;
        std::atomic<int> served{0};
        auto server = node->create_server<RequestType, ResponseType>(
            "rq/add_two_intsRequest", "rr/add_two_intsReply",
            [&served,
             max_requests](const dcl_example_interfaces::srv::AddTwoInts_Request& request) {
                const auto sum = request.a() + request.b();
                std::cout << "Incoming request: a=" << request.a() << " b=" << request.b()
                          << " -> sum=" << sum << std::endl;
                if (max_requests > 0 && served.fetch_add(1) + 1 >= max_requests) g_stop = 1;
                dcl_example_interfaces::srv::AddTwoInts_Response response;
                response.sum() = sum;
                return response;
            });

        dclcpp::Executor executor(context);
        executor.add_node(node);
        while (g_stop == 0) {
            executor.spin_once(std::chrono::milliseconds(100));
        }

        return 0;
    } catch (const dclcpp::Error& error) {
        std::cerr << "server error: " << error.what() << '\n';
        return 1;
    }
}
