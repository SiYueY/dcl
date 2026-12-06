#include <dclcpp/dclcpp.hpp>
#include <dclcpp/serialization.hpp>
#include "rosidl_test_provider.hpp"

#include <cassert>
#include <vector>

void test_cdr_bridge_and_schema_digest() {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = 181;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));

    dmw::TopicIdentity topic{};
    topic.topic_name = "/cdr_bridge_topic";
    topic.wire_type_name = "std_msgs::msg::dds_::String_";

    std_msgs::msg::String in{};
    in.data = "public_cdr_roundtrip";

    auto sample = dclcpp::value_or_throw(dclcpp::serialize_message(*ctx, topic, in));
    assert(sample.payload().size() > 0);

    // 2-arg deserialize_message
    auto out1 = dclcpp::value_or_throw(dclcpp::deserialize_message<std_msgs::msg::String>(*ctx, sample));
    assert(out1->data == "public_cdr_roundtrip");

    // 4-arg deserialize_message with matching schema_digest succeeds.
    auto out2 = dclcpp::value_or_throw(dclcpp::deserialize_message<std_msgs::msg::String>(
        *ctx, topic, sample.payload().bytes(), "sha256:std_msgs_msg_String_v1"));
    assert(out2->data == "public_cdr_roundtrip");

    // 4-arg deserialize_message with mismatched schema_digest must be rejected!
    auto bad = dclcpp::deserialize_message<std_msgs::msg::String>(
        *ctx, topic, sample.payload().bytes(), "sha256:WRONG_DIGEST");
    assert(!bad);

    // OwnedPayload and installed Provider enumeration.
    const std::vector<std::uint8_t> raw = {0x00, 0x01, 0x02, 0x03};
    auto owned = dclcpp::value_or_throw(ctx->make_owned_payload(dmw::ByteView{raw.data(), raw.size()}));
    assert(owned.size() == 4U);
    assert(owned.bytes().data()[2] == 0x02);

    auto ifaces = dclcpp::value_or_throw(dclcpp::list_interfaces());
    (void)ifaces;
    auto missing = dclcpp::describe_interface("nonexistent/msg/Missing");
    assert(!missing && missing.error().code() == dclcpp::ErrorCode::NotFound);

    dclcpp::value_or_throw(ctx->shutdown());
}

int main() {
    test_cdr_bridge_and_schema_digest();
    auto register_provider = [](const char* provider) {
        dclcpp::api_private::register_interface_provider(
            "test/msg/Conflict", 0, provider, std::string(64, 'a'), "test::msg::dds_::Conflict_",
            "test/msg/Conflict", "ros2idl", "fixture");
    };
    register_provider("first");
    register_provider("first");
    assert(dclcpp::describe_interface("test/msg/Conflict"));
    register_provider("second");
    const auto conflict = dclcpp::describe_interface("test/msg/Conflict");
    assert(!conflict && conflict.error().code() == dclcpp::ErrorCode::TypeMismatch);
    assert(!dclcpp::list_interfaces());
}
