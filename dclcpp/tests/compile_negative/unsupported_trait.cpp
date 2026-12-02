#include <dclcpp/dclcpp.hpp>

struct UnsupportedMessage {
    int x{0};
};

int main() {
    auto ctx = dclcpp::Context::create();
    auto node = ctx.value()->create_node("neg");
    // Must fail to compile because MessageTypeSupport<UnsupportedMessage>::type() is deleted!
    auto pub = node.value()->create_publisher<UnsupportedMessage>("/neg");
    (void)pub;
    return 0;
}
