#include "impl/native_sample.hpp"
#include "impl/message_type_access.hpp"
#include "impl/native_profile.hpp"

#include <memory>

#include "impl/type_identity.hpp"

namespace dmw::impl {
namespace {

class NativeTypeSupport final : public eprosima::fastdds::dds::TopicDataType {
public:
    NativeTypeSupport(
        const MessageType& type, std::size_t max_serialized_bytes,
        std::shared_ptr<TypeIdentityRelations> relations,
        std::shared_ptr<TypeIdentityRelations::Facts> facts)
    : TopicDataType(*dmw::impl::MessageTypeAccess::codec(type).get()),
      type_(type),
      max_serialized_bytes_(max_serialized_bytes),
      relations_(std::move(relations)),
      facts_(std::move(facts)) {
        if (const auto id = type_identifier()) type_identifier(*id);
        if (const auto info = type_information()) type_information(*info);
        if (const auto object = type_object()) type_object(*object);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        auto* sample = checked(data);
        if (!sample || !payload || !payload->data || payload->max_size < 4 ||
            sample->kind == NativeSample::Kind::TypedOutput)
            return false;
        if (sample->kind == NativeSample::Kind::Internal && !sample->valid) return false;
        if (sample->failure != NativeSample::Failure::None) return false;
        try {
            const auto& codec = dmw::impl::MessageTypeAccess::codec(sample->type);
            const auto size =
                sample->serialized_size
                    ? sample->serialized_size
                    : codec->getSerializedSizeProvider(const_cast<void*>(sample->data))();
            if (size > max_serialized_bytes_) {
                sample->failure = NativeSample::Failure::Resource;
                return false;
            }
            if (size > payload->max_size) return fail(*sample);
            return codec->serialize(const_cast<void*>(sample->data), payload) || fail(*sample);
        } catch (const std::bad_alloc&) {
            sample->failure = NativeSample::Failure::Allocation;
        } catch (...) {
            sample->failure = NativeSample::Failure::Codec;
        }
        return false;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        auto* sample = checked(data);
        if (!sample || sample->kind == NativeSample::Kind::TypedInput) return false;
        sample->valid = false;
        sample->failure = NativeSample::Failure::None;
        sample->serialized_size = 0;
        if (payload && payload->length > max_serialized_bytes_) {
            sample->failure = NativeSample::Failure::Resource;
            report_native_key_failure(true);
            return false;
        }
        if (!payload || payload->length < 4 || payload->length > payload->max_size ||
            !payload->data) {
            report_native_key_failure(true);
            return fail(*sample);
        }
        try {
            const auto& codec = dmw::impl::MessageTypeAccess::codec(sample->type);
            sample->valid = codec->deserialize(payload, const_cast<void*>(sample->data));
            if (!sample->valid) {
                report_native_key_failure(true);
                return fail(*sample);
            }
            return true;
        } catch (const std::bad_alloc&) {
            sample->failure = NativeSample::Failure::Allocation;
            report_native_key_failure(false);
        } catch (...) {
            sample->failure = NativeSample::Failure::Codec;
            report_native_key_failure(true);
        }
        return false;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        // The returned callback borrows only the synchronous native operation.
        return [this, data]() -> std::uint32_t {
            auto* sample = checked(data);
            if (!sample || sample->kind == NativeSample::Kind::TypedOutput) return 0;
            try {
                if (!sample->serialized_size)
                    sample->serialized_size =
                        dmw::impl::MessageTypeAccess::codec(sample->type)
                            ->getSerializedSizeProvider(const_cast<void*>(sample->data))();
                return sample->serialized_size;
            } catch (const std::bad_alloc&) {
                sample->failure = NativeSample::Failure::Allocation;
            } catch (...) {
                sample->failure = NativeSample::Failure::Codec;
            }
            return 0;
        };
    }

    void* createData() override {
        const auto& codec = dmw::impl::MessageTypeAccess::codec(type_);
        void* storage = codec->createData();
        if (!storage) return nullptr;
        try {
            return new NativeSample(type_, NativeSample::Kind::Internal, storage);
        } catch (...) {
            codec->deleteData(storage);
            throw;
        }
    }

    void deleteData(void* data) override {
        auto* sample = checked(data);
        if (!sample || sample->kind != NativeSample::Kind::Internal) return;
        // Keep the provider alive through destruction of its concrete scratch.
        std::unique_ptr<NativeSample> owner(sample);
        dmw::impl::MessageTypeAccess::codec(sample->type)
            ->deleteData(const_cast<void*>(sample->data));
    }

    bool getKey(
        void* data, eprosima::fastrtps::rtps::InstanceHandle_t* handle,
        bool force_md5 = false) override {
        auto* sample = checked(data);
        if (!handle) return false;
        *handle = eprosima::fastrtps::rtps::InstanceHandle_t{};
        if (!sample || !m_isGetKeyDefined ||
            (sample->kind != NativeSample::Kind::TypedInput && !sample->valid))
            return false;
        try {
            if (dmw::impl::MessageTypeAccess::codec(sample->type)
                    ->getKey(const_cast<void*>(sample->data), handle, force_md5))
                return true;
            report_native_key_failure(true);
        } catch (const std::bad_alloc&) {
            sample->failure = NativeSample::Failure::Allocation;
            report_native_key_failure(false);
        } catch (...) {
            sample->failure = NativeSample::Failure::Codec;
            report_native_key_failure(true);
        }
        *handle = eprosima::fastrtps::rtps::InstanceHandle_t{};
        return false;
    }

    bool is_bounded() const override {
        return dmw::impl::MessageTypeAccess::codec(type_)->is_bounded();
    }
    bool is_plain() const override { return false; }
    bool construct_sample(void*) const override { return false; }

private:
    NativeSample* checked(void* data) const noexcept {
        if (!data) return nullptr;
        auto* sample = static_cast<NativeSample*>(data);
        if (sample->magic != NativeSample::Magic || !sample->data) return nullptr;
        if (sample->type.type_name() != type_.type_name()) return nullptr;
        const auto& codec = dmw::impl::MessageTypeAccess::codec(sample->type);
        if (codec->m_isGetKeyDefined != m_isGetKeyDefined || codec->m_typeSize > m_typeSize)
            return nullptr;
        const auto match = relations_->compare(*facts_, sample->type.identity());
        if (match == TypeIdentityMatch::Different) return nullptr;
        if (match != TypeIdentityMatch::Same &&
            fastdds::MessageTypeAdapter::pubsub_type(type_) !=
                fastdds::MessageTypeAdapter::pubsub_type(sample->type))
            return nullptr;
        return sample;
    }

    static bool fail(NativeSample& sample) noexcept {
        sample.failure = NativeSample::Failure::Codec;
        return false;
    }

    const MessageType type_;
    const std::size_t max_serialized_bytes_;
    const std::shared_ptr<TypeIdentityRelations> relations_;
    const std::shared_ptr<TypeIdentityRelations::Facts> facts_;
};

}  // namespace

eprosima::fastdds::dds::TypeSupport make_native_type_support(
    const MessageType& type, std::size_t max_serialized_bytes,
    std::shared_ptr<TypeIdentityRelations> relations,
    std::shared_ptr<TypeIdentityRelations::Facts> facts) {
    if (!relations) relations = std::make_shared<TypeIdentityRelations>();
    if (!facts) facts = relations->retain(type.identity());
    return eprosima::fastdds::dds::TypeSupport(
        new NativeTypeSupport(type, max_serialized_bytes, std::move(relations), std::move(facts)));
}

}  // namespace dmw::impl
