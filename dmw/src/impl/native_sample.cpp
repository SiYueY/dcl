#include "impl/native_sample.hpp"

#include <cstring>
#include <memory>
#include <string>

#include "impl/message_type_access.hpp"
#include "impl/native_profile.hpp"
#include "impl/runtime_type_access.hpp"
#include "impl/type_identity.hpp"

namespace dmw::impl {
namespace {

bool serialize_raw_payload(
    NativeSample& sample, eprosima::fastrtps::rtps::SerializedPayload_t* payload,
    std::size_t max_serialized_bytes) noexcept {
    const auto* raw = static_cast<const RawSerializedInputView*>(sample.data);
    if (!raw || !raw->bytes || raw->size < 4 || !payload || !payload->data) {
        sample.failure = NativeSample::Failure::Codec;
        return false;
    }
    if (raw->size > max_serialized_bytes) {
        sample.failure = NativeSample::Failure::Resource;
        return false;
    }
    if (raw->size > payload->max_size) {
        sample.failure = NativeSample::Failure::Codec;
        return false;
    }
    std::memcpy(payload->data, raw->bytes, raw->size);
    payload->length = static_cast<std::uint32_t>(raw->size);
    payload->encapsulation =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(raw->bytes[0]) << 8U) | raw->bytes[1]);
    return true;
}

bool deserialize_raw_payload(
    NativeSample& sample, eprosima::fastrtps::rtps::SerializedPayload_t* payload,
    std::size_t max_serialized_bytes) noexcept {
    if (payload && payload->length > max_serialized_bytes) {
        sample.failure = NativeSample::Failure::Resource;
        report_native_key_failure(true);
        return false;
    }
    if (!payload || payload->length < 4 || payload->length > payload->max_size || !payload->data) {
        sample.failure = NativeSample::Failure::Codec;
        report_native_key_failure(true);
        return false;
    }
    try {
        auto* out = static_cast<std::vector<std::uint8_t>*>(const_cast<void*>(sample.data));
        out->assign(payload->data, payload->data + payload->length);
        sample.valid = true;
        sample.serialized_size = payload->length;
        return true;
    } catch (const std::bad_alloc&) {
        sample.failure = NativeSample::Failure::Allocation;
        report_native_key_failure(false);
    } catch (...) {
        sample.failure = NativeSample::Failure::Codec;
        report_native_key_failure(true);
    }
    return false;
}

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
        auto_fill_type_object(false);
        auto_fill_type_information(false);
        if (const auto id = type_identifier()) type_identifier(*id);
        if (const auto info = type_information()) type_information(*info);
        if (const auto object = type_object()) type_object(*object);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        auto* sample = checked(data);
        if (!sample || !payload || !payload->data || payload->max_size < 4 ||
            sample->kind == NativeSample::Kind::TypedOutput ||
            sample->kind == NativeSample::Kind::RawSerializedOutput)
            return false;
        if (sample->kind == NativeSample::Kind::RawSerializedInput) {
            return serialize_raw_payload(*sample, payload, max_serialized_bytes_);
        }
        if (sample->kind == NativeSample::Kind::Internal && !sample->valid) return false;
        if (sample->failure != NativeSample::Failure::None) return false;
        try {
            const auto& codec = dmw::impl::MessageTypeAccess::codec(*sample->type);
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
        if (!sample || sample->kind == NativeSample::Kind::TypedInput ||
            sample->kind == NativeSample::Kind::RawSerializedInput)
            return false;
        sample->valid = false;
        sample->failure = NativeSample::Failure::None;
        sample->serialized_size = 0;
        if (sample->kind == NativeSample::Kind::RawSerializedOutput) {
            return deserialize_raw_payload(*sample, payload, max_serialized_bytes_);
        }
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
            const auto& codec = dmw::impl::MessageTypeAccess::codec(*sample->type);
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
        return [this, data]() -> std::uint32_t {
            auto* sample = checked(data);
            if (!sample || sample->kind == NativeSample::Kind::TypedOutput ||
                sample->kind == NativeSample::Kind::RawSerializedOutput)
                return 0;
            if (sample->kind == NativeSample::Kind::RawSerializedInput) {
                const auto* raw = static_cast<const RawSerializedInputView*>(sample->data);
                return raw ? static_cast<std::uint32_t>(raw->size) : 0U;
            }
            try {
                if (!sample->serialized_size)
                    sample->serialized_size =
                        dmw::impl::MessageTypeAccess::codec(*sample->type)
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
        if (!sample || sample->kind != NativeSample::Kind::Internal || !sample->type) return;
        std::unique_ptr<NativeSample> owner(sample);
        dmw::impl::MessageTypeAccess::codec(*sample->type)
            ->deleteData(const_cast<void*>(sample->data));
    }

    bool getKey(
        void* data, eprosima::fastrtps::rtps::InstanceHandle_t* handle,
        bool force_md5 = false) override {
        auto* sample = checked(data);
        if (!handle) return false;
        *handle = eprosima::fastrtps::rtps::InstanceHandle_t{};
        if (!sample || !m_isGetKeyDefined) return false;
        if (sample->kind == NativeSample::Kind::RawSerializedInput ||
            sample->kind == NativeSample::Kind::RawSerializedOutput) {
            return false;
        }
        if (sample->kind != NativeSample::Kind::TypedInput && !sample->valid) return false;
        try {
            if (dmw::impl::MessageTypeAccess::codec(*sample->type)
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
        if (sample->kind == NativeSample::Kind::RawSerializedInput ||
            sample->kind == NativeSample::Kind::RawSerializedOutput) {
            if (sample->type_identity.wire_type_name() != type_.type_name()) return nullptr;
            const auto match = relations_->compare(*facts_, sample->type_identity);
            return (match == TypeIdentityMatch::Same) ? sample : nullptr;
        }
        if (!sample->type || sample->type->type_name() != type_.type_name()) return nullptr;
        const auto& codec = dmw::impl::MessageTypeAccess::codec(*sample->type);
        if (codec->m_isGetKeyDefined != m_isGetKeyDefined || codec->m_typeSize > m_typeSize)
            return nullptr;
        const auto match = relations_->compare(*facts_, sample->type->identity());
        if (match == TypeIdentityMatch::Different) return nullptr;
        if (match != TypeIdentityMatch::Same &&
            fastdds::MessageTypeAdapter::pubsub_type(type_) !=
                fastdds::MessageTypeAdapter::pubsub_type(*sample->type))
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

class GenericTypeSupport final : public eprosima::fastdds::dds::TopicDataType {
public:
    GenericTypeSupport(
        const RuntimeType& type, std::size_t max_serialized_bytes,
        std::shared_ptr<TypeIdentityRelations> relations,
        std::shared_ptr<TypeIdentityRelations::Facts> facts)
    : wire_name_(type.identity().wire_type_name()),
      max_serialized_bytes_(max_serialized_bytes),
      relations_(std::move(relations)),
      facts_(std::move(facts)) {
        setName(wire_name_.c_str());
        m_typeSize = static_cast<std::uint32_t>(
            std::min<std::size_t>(max_serialized_bytes_, 65536U));
        const auto& model = detail::RuntimeTypeAccess::model(type);
        m_isGetKeyDefined = (model && model->has_key_members());
        auto_fill_type_object(false);
        auto_fill_type_information(false);

        const auto& complete_obj = detail::RuntimeTypeAccess::complete_object(type);
        if (complete_obj._d() == eprosima::fastrtps::types::EK_COMPLETE) {
            type_object(eprosima::fastdds::dds::TypeObjectV1(complete_obj));
        }
        const auto cid = type.identity().complete_identifier();
        if (cid.valid() && cid.bytes().size() == 15) {
            eprosima::fastrtps::types::TypeIdentifier tid;
            eprosima::fastrtps::types::EquivalenceHash hash{};
            std::memcpy(hash, cid.bytes().data() + 1, sizeof(hash));
            tid.equivalence_hash(hash);
            tid._d(cid.bytes().data()[0]);
            type_identifier(eprosima::fastdds::dds::TypeIdV1(tid));

            eprosima::fastrtps::types::TypeInformation info;
            info.complete().typeid_with_size().type_id(tid);
            const auto mid = type.identity().minimal_identifier();
            if (mid.valid() && mid.bytes().size() == 15) {
                eprosima::fastrtps::types::TypeIdentifier mtid;
                eprosima::fastrtps::types::EquivalenceHash mhash{};
                std::memcpy(mhash, mid.bytes().data() + 1, sizeof(mhash));
                mtid.equivalence_hash(mhash);
                mtid._d(mid.bytes().data()[0]);
                info.minimal().typeid_with_size().type_id(mtid);
            }
            type_information(eprosima::fastdds::dds::xtypes::TypeInformation(info));
        }
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        auto* sample = checked(data);
        if (!sample || !payload || !payload->data || payload->max_size < 4) return false;
        if (sample->kind == NativeSample::Kind::RawSerializedInput) {
            return serialize_raw_payload(*sample, payload, max_serialized_bytes_);
        }
        if (sample->kind == NativeSample::Kind::TypedInput && sample->type.has_value()) {
            try {
                const auto& codec = dmw::impl::MessageTypeAccess::codec(*sample->type);
                const auto size =
                    sample->serialized_size
                        ? sample->serialized_size
                        : codec->getSerializedSizeProvider(const_cast<void*>(sample->data))();
                if (size > max_serialized_bytes_) {
                    sample->failure = NativeSample::Failure::Resource;
                    return false;
                }
                if (size > payload->max_size) {
                    sample->failure = NativeSample::Failure::Codec;
                    return false;
                }
                return codec->serialize(const_cast<void*>(sample->data), payload);
            } catch (const std::bad_alloc&) {
                sample->failure = NativeSample::Failure::Allocation;
            } catch (...) {
                sample->failure = NativeSample::Failure::Codec;
            }
        }
        return false;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        auto* sample = checked(data);
        if (!sample) return false;
        sample->valid = false;
        sample->failure = NativeSample::Failure::None;
        sample->serialized_size = 0;
        if (sample->kind == NativeSample::Kind::RawSerializedOutput) {
            return deserialize_raw_payload(*sample, payload, max_serialized_bytes_);
        }
        if (sample->kind == NativeSample::Kind::TypedOutput && sample->type.has_value()) {
            if (payload && payload->length > max_serialized_bytes_) {
                sample->failure = NativeSample::Failure::Resource;
                report_native_key_failure(true);
                return false;
            }
            if (!payload || payload->length < 4 || payload->length > payload->max_size ||
                !payload->data) {
                sample->failure = NativeSample::Failure::Codec;
                report_native_key_failure(true);
                return false;
            }
            try {
                const auto& codec = dmw::impl::MessageTypeAccess::codec(*sample->type);
                sample->valid = codec->deserialize(payload, const_cast<void*>(sample->data));
                if (!sample->valid) {
                    sample->failure = NativeSample::Failure::Codec;
                    report_native_key_failure(true);
                    return false;
                }
                return true;
            } catch (const std::bad_alloc&) {
                sample->failure = NativeSample::Failure::Allocation;
                report_native_key_failure(false);
            } catch (...) {
                sample->failure = NativeSample::Failure::Codec;
                report_native_key_failure(true);
            }
        }
        return false;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        return [this, data]() -> std::uint32_t {
            auto* sample = checked(data);
            if (!sample) return 0;
            if (sample->kind == NativeSample::Kind::RawSerializedInput) {
                const auto* raw = static_cast<const RawSerializedInputView*>(sample->data);
                return raw ? static_cast<std::uint32_t>(raw->size) : 0U;
            }
            if (sample->kind == NativeSample::Kind::TypedInput && sample->type.has_value()) {
                try {
                    if (!sample->serialized_size) {
                        sample->serialized_size =
                            dmw::impl::MessageTypeAccess::codec(*sample->type)
                                ->getSerializedSizeProvider(const_cast<void*>(sample->data))();
                    }
                    return sample->serialized_size;
                } catch (...) {
                    sample->failure = NativeSample::Failure::Codec;
                }
            }
            return 0;
        };
    }

    void* createData() override {
        auto* buf = new std::vector<std::uint8_t>();
        return new NativeSample(
            TypeIdentity{}, NativeSample::Kind::RawSerializedOutput, buf);
    }

    void deleteData(void* data) override {
        if (!data) return;
        auto* sample = static_cast<NativeSample*>(data);
        if (sample->magic != NativeSample::Magic) return;
        std::unique_ptr<NativeSample> owner(sample);
        delete static_cast<std::vector<std::uint8_t>*>(const_cast<void*>(sample->data));
    }

    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t* handle, bool) override {
        if (handle) *handle = eprosima::fastrtps::rtps::InstanceHandle_t{};
        return false;
    }

    bool is_bounded() const override { return false; }
    bool is_plain() const override { return false; }
    bool construct_sample(void*) const override { return false; }

private:
    NativeSample* checked(void* data) const noexcept {
        if (!data) return nullptr;
        auto* sample = static_cast<NativeSample*>(data);
        if (sample->magic != NativeSample::Magic || !sample->data) return nullptr;
        if (sample->type_identity.wire_type_name() != wire_name_) return nullptr;
        const auto match = relations_->compare(*facts_, sample->type_identity);
        return (match == TypeIdentityMatch::Same) ? sample : nullptr;
    }

    const std::string wire_name_;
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

eprosima::fastdds::dds::TypeSupport make_generic_type_support(
    const RuntimeType& type, std::size_t max_serialized_bytes,
    std::shared_ptr<TypeIdentityRelations> relations,
    std::shared_ptr<TypeIdentityRelations::Facts> facts) {
    if (!relations) relations = std::make_shared<TypeIdentityRelations>();
    if (!facts) facts = relations->retain(type.identity());
    return eprosima::fastdds::dds::TypeSupport(
        new GenericTypeSupport(type, max_serialized_bytes, std::move(relations), std::move(facts)));
}

}  // namespace dmw::impl
