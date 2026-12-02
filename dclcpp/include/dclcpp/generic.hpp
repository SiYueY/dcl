#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/entity.hpp>
#include <dclcpp/type_support.hpp>
#include <dclcpp/private/runtime_bridge.hpp>
#include <optional>

namespace dclcpp {
class DCLCPP_PUBLIC GenericPublisher : public Entity
{
public:
    Result<void> publish(
        const SerializedSample& sample);

    Result<Qos> actual_qos() const;

private:
    GenericPublisher() = default;
    friend class Node;
};

class DCLCPP_PUBLIC GenericSubscription : public Entity
{
public:
    Result<Qos> actual_qos() const;

private:
    GenericSubscription() = default;
    friend class Node;
};

class Context;
enum class InterfaceKind { Message, Service, Action };
struct InterfaceInfo {
    std::string canonical_name;
    InterfaceKind kind;
    std::string provider_id;
    std::optional<std::string> schema_digest;
};
DCLCPP_PUBLIC Result<std::vector<InterfaceInfo>> list_interfaces();
DCLCPP_PUBLIC Result<InterfaceInfo> describe_interface(std::string_view canonical_name);

template<class M> Result<dmw::SerializedSample>
serialize_message(Context& context, const dmw::TopicIdentity& topic, const M& message) {
    auto* dmw_ctx = api_private::context_dmw(context);
    if (!dmw_ctx) {
        return Result<dmw::SerializedSample>::failure(
            Error(ErrorCode::ContextShutdown, "Context is not active"));
    }
    auto mt = MessageTypeSupport<M>::type();
    if (!mt) return Result<dmw::SerializedSample>::failure(std::move(mt.error()));
    auto measured = MessageTypeSupport<M>::measure(message);
    if (!measured) return Result<dmw::SerializedSample>::failure(std::move(measured.error()));
    return dmw_ctx->serialize_message(mt.value(), topic, &message);
}

template<class M> Result<std::shared_ptr<const M>>
deserialize_message(Context& context, const dmw::SerializedSample& sample) {
    auto* dmw_ctx = api_private::context_dmw(context);
    if (!dmw_ctx) {
        return Result<std::shared_ptr<const M>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is not active"));
    }
    auto mt = MessageTypeSupport<M>::type();
    if (!mt) return Result<std::shared_ptr<const M>>::failure(std::move(mt.error()));
    auto out = std::make_shared<M>();
    auto r = dmw_ctx->deserialize_message(mt.value(), sample, out.get());
    if (!r) return Result<std::shared_ptr<const M>>::failure(std::move(r.error()));
    return Result<std::shared_ptr<const M>>::success(std::move(out));
}

template<class M> Result<std::shared_ptr<const M>>
deserialize_message(
    Context& context, const dmw::TopicIdentity& topic, dmw::ByteView cdr,
    std::string_view recorded_schema_digest) {
    auto* dmw_ctx = api_private::context_dmw(context);
    if (!dmw_ctx) {
        return Result<std::shared_ptr<const M>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is not active"));
    }
    auto mt = MessageTypeSupport<M>::type();
    if (!mt) return Result<std::shared_ptr<const M>>::failure(std::move(mt.error()));
    auto out = std::make_shared<M>();
    auto r = dmw_ctx->deserialize_message(
        mt.value(), topic, cdr, recorded_schema_digest, out.get());
    if (!r) return Result<std::shared_ptr<const M>>::failure(std::move(r.error()));
    return Result<std::shared_ptr<const M>>::success(std::move(out));
}

}
