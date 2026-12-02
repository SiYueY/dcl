#pragma once
#include <dmw/context.hpp>
#include <dmw/generic_conversion.hpp>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>
#include <string>
#include <string_view>
#include <chrono>

namespace dclcpp {
using Error = dmw::Error;
using ErrorCode = dmw::ErrorCode;
template<class T> using Result = dmw::Result<T>;
using Qos = dmw::Qos;
using MessageInfo = dmw::MessageInfo;
using RuntimeMode = dmw::RuntimeMode;
using WaitTimeout = dmw::WaitTimeout;
using Parameter = dmw::Parameter;
using ParameterDescriptor = dmw::ParameterDescriptor;
using ParameterChangeSet = dmw::ParameterChangeSet;


using TypeIdentity = dmw::TypeIdentity;
using RuntimeType = dmw::RuntimeType;
using TypeArchive = dmw::TypeArchive;
using TypeArchiveCodec = dmw::TypeArchiveCodec;
using OwnedPayload = dmw::OwnedPayload;
using SerializedSample = dmw::SerializedSample;
using GenericInstanceKey = dmw::GenericInstanceKey;
using GenericInstanceIdentity = dmw::GenericInstanceIdentity;
using KeyHash = dmw::KeyHash;
using DynamicValue = dmw::DynamicValue;
using DynamicValueBuilder = dmw::DynamicValueBuilder;
using MetricQuery = dmw::MetricQuery;
using MetricKind = dmw::MetricKind;
using MetricTarget = dmw::MetricTarget;
using StatisticsSnapshot = dmw::StatisticsSnapshot;
using ExtensionDiagnostics = dmw::ExtensionDiagnostics;
using TopicIdentity = dmw::TopicIdentity;
using SchemaFormat = dmw::SchemaFormat;
using TypeSchema = dmw::TypeSchema;
using ByteView = dmw::ByteView;
using ExtensionResourcePolicy = dmw::ExtensionResourcePolicy;
}
