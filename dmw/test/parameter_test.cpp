#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "dmw/arguments.hpp"
#include "dmw/clock.hpp"
#include "dmw/context.hpp"
#include "dmw/node.hpp"
#include "dmw/parameter.hpp"
#include "dmw/parameter_change_set.hpp"
#include "dmw/parameter_descriptor.hpp"
#include "dmw/time_jump_event.hpp"
#include "dmw/timer.hpp"
#include "dmw/wait_set.hpp"
#include "impl/parameter_store.hpp"

namespace dmw::impl {

struct ParameterStoreTestAccess {
    static void set_revision(ParameterStoreState& store, std::uint64_t value) {
        std::lock_guard lock(store.mutex_);
        store.revision_ = value;
    }
};

}  // namespace dmw::impl

namespace {

using namespace std::chrono_literals;
using dmw::ErrorCode;
using dmw::Parameter;
using dmw::ParameterChangeSet;
using dmw::ParameterDescriptor;
using dmw::ParameterValue;

ParameterValue integer(std::int64_t value) { return ParameterValue::make_integer(value); }
ParameterValue real(double value) { return ParameterValue::make_double(value); }

void test_value_types() {
    static_assert(!std::is_constructible_v<ParameterValue, const char*>);
    static_assert(std::is_same_v<decltype(std::declval<const ParameterValue&>().as_string()),
                                 const std::string&>);

    assert(ParameterValue{}.type() == dmw::ParameterType::NotSet);
    assert(!ParameterValue{}.is_set());

    const ParameterValue boolean(true);
    assert(boolean.type() == dmw::ParameterType::Bool);
    assert(boolean.as_bool());
    assert(boolean.is_set());

    const ParameterValue number(std::int64_t{-7});
    assert(number.type() == dmw::ParameterType::Integer);
    assert(number.as_integer() == -7);

    const ParameterValue ratio(1.5);
    assert(ratio.as_double() == 1.5);

    const ParameterValue text(std::string("alpha"));
    assert(text.as_string() == "alpha");

    const ParameterValue bytes(ParameterValue::ByteArray{1, 2, 3});
    assert(bytes.as_byte_array().size() == 3);
    const ParameterValue bools(ParameterValue::BoolArray{true, false});
    assert(bools.as_bool_array().size() == 2);
    const ParameterValue integers(ParameterValue::IntegerArray{1, 2});
    assert(integers.as_integer_array().front() == 1);
    const ParameterValue doubles(ParameterValue::DoubleArray{1.0, 2.0});
    assert(doubles.as_double_array().size() == 2);
    const ParameterValue strings(ParameterValue::StringArray{"a", "b"});
    assert(strings.as_string_array().back() == "b");

    assert(integer(3) == integer(3));
    assert(integer(3) != real(3.0));
}

void test_name_validation() {
    assert(dmw::impl::validate_parameter_name("plain"));
    assert(dmw::impl::validate_parameter_name("nested.name"));
    assert(dmw::impl::validate_parameter_name("_leading"));
    assert(!dmw::impl::validate_parameter_name(""));
    assert(!dmw::impl::validate_parameter_name(".leading"));
    assert(!dmw::impl::validate_parameter_name("trailing."));
    assert(!dmw::impl::validate_parameter_name("double..dot"));
    assert(!dmw::impl::validate_parameter_name("2starts_with_digit"));
    assert(!dmw::impl::validate_parameter_name("has-dash"));
    assert(
        dmw::impl::validate_parameter_name("").error().code() == ErrorCode::InvalidName);
}

void test_literal_parsing() {
    assert(dmw::impl::parse_parameter_literal("true").as_bool());
    assert(!dmw::impl::parse_parameter_literal("false").as_bool());
    assert(dmw::impl::parse_parameter_literal("-12").as_integer() == -12);
    assert(dmw::impl::parse_parameter_literal("2.5").as_double() == 2.5);
    assert(dmw::impl::parse_parameter_literal("1e3").as_double() == 1000.0);
    assert(dmw::impl::parse_parameter_literal("fast").as_string() == "fast");
    assert(
        dmw::impl::parse_parameter_literal("9223372036854775808").type() ==
        dmw::ParameterType::String);
    assert(
        dmw::impl::parse_parameter_literal("-9223372036854775808").as_integer() ==
        std::numeric_limits<std::int64_t>::min());
}

void test_store_declare_and_get() {
    dmw::impl::ParameterStoreState store(false, {});
    ParameterChangeSet cs;
    const auto declared =
        store.declare(Parameter{"use_sim_time", ParameterValue(false)}, {}, false, cs);
    assert(declared);
    assert(declared.value().name == "use_sim_time");
    assert(!declared.value().value.as_bool());
    assert(cs.revision == 1);
    assert(cs.new_parameters.size() == 1 && cs.new_parameters.front().name == "use_sim_time");

    ParameterChangeSet untouched;
    untouched.revision = 99;
    const auto duplicate =
        store.declare(Parameter{"use_sim_time", ParameterValue(true)}, {}, false, untouched);
    assert(!duplicate);
    assert(duplicate.error().code() == ErrorCode::AlreadyExists);
    assert(untouched.revision == 99);

    assert(store.has("use_sim_time").value());
    assert(!store.has("missing").value());
    assert(store.get("use_sim_time").value().value.type() == dmw::ParameterType::Bool);
    assert(store.get("missing").error().code() == ErrorCode::NotFound);

    const auto many = store.get_many({"use_sim_time"});
    assert(many && many.value().size() == 1);
    assert(!store.get_many({"use_sim_time", "missing"}));

    const auto described = store.describe("use_sim_time");
    assert(described);
    assert(store.describe("missing").error().code() == ErrorCode::NotFound);
    const auto described_many = store.describe_many({"use_sim_time"});
    assert(described_many && described_many.value().size() == 1);
    assert(!store.describe_many({"use_sim_time", "missing"}));

    const auto queried = store.query_many({"use_sim_time", "missing"});
    assert(queried && queried.value().size() == 2);
    assert(queried.value()[0].name == "use_sim_time" && queried.value()[0].declared &&
           !queried.value()[0].value.as_bool());
    assert(queried.value()[1].name == "missing" && !queried.value()[1].declared &&
           queried.value()[1].value.type() == dmw::ParameterType::NotSet);

    ParameterChangeSet del_cs;
    assert(store.undeclare("use_sim_time", del_cs));
    assert(del_cs.revision == 2);
    assert(del_cs.deleted_parameters.size() == 1);
    assert(store.undeclare("use_sim_time", del_cs).error().code() == ErrorCode::NotFound);
}

void test_typing_and_read_only() {
    dmw::impl::ParameterStoreState store(false, {});
    ParameterChangeSet cs;
    ParameterDescriptor fixed;
    assert(store.declare(Parameter{"count", integer(1)}, fixed, false, cs));
    const auto mismatched = store.set_atomically({dmw::Parameter{"count", real(1.0)}});
    assert(!mismatched);
    assert(mismatched.error().code() == ErrorCode::InvalidArgument);
    assert(store.get("count").value().value.as_integer() == 1);

    ParameterDescriptor dynamic;
    dynamic.dynamic_typing = true;
    assert(store.declare(Parameter{"flexible", integer(1)}, dynamic, false, cs));
    assert(store.set_atomically({dmw::Parameter{"flexible", ParameterValue::make_string("text")}}));
    assert(store.get("flexible").value().value.as_string() == "text");

    ParameterDescriptor read_only;
    read_only.read_only = true;
    assert(store.declare(Parameter{"frozen", integer(5)}, read_only, false, cs));
    const auto rejected = store.set_atomically({dmw::Parameter{"frozen", integer(6)}});
    assert(!rejected);
    assert(rejected.error().code() == ErrorCode::InvalidState);
    assert(store.get("frozen").value().value.as_integer() == 5);

    // A fixed-type parameter needs a typed default value.
    const auto untyped = store.declare(Parameter{"untyped", ParameterValue{}}, fixed, false, cs);
    assert(!untyped);
    assert(untyped.error().code() == ErrorCode::InvalidArgument);
}

void test_ranges_and_steps() {
    dmw::impl::ParameterStoreState store(false, {});
    ParameterChangeSet cs;
    ParameterDescriptor ranged;
    ranged.integer_ranges.push_back(dmw::IntegerRange{0, 10, 2});
    assert(store.declare(Parameter{"level", integer(0)}, ranged, false, cs));
    assert(store.set_atomically({dmw::Parameter{"level", integer(4)}}));
    const auto off_step = store.set_atomically({dmw::Parameter{"level", integer(5)}});
    assert(!off_step);
    assert(off_step.error().code() == ErrorCode::InvalidArgument);
    assert(!store.set_atomically({dmw::Parameter{"level", integer(11)}}));
    assert(!store.set_atomically({dmw::Parameter{"level", integer(-1)}}));
    assert(store.get("level").value().value.as_integer() == 4);

    // Multiple ranges use OR semantics.
    ParameterDescriptor multi_range;
    multi_range.integer_ranges.push_back(dmw::IntegerRange{0, 10, 2});
    multi_range.integer_ranges.push_back(dmw::IntegerRange{100, 110, 5});
    assert(store.declare(Parameter{"multi", integer(105)}, multi_range, false, cs));
    assert(store.set_atomically({Parameter{"multi", integer(4)}}));
    assert(!store.set_atomically({Parameter{"multi", integer(50)}}));

    ParameterDescriptor floating;
    floating.floating_point_ranges.push_back(dmw::FloatingPointRange{0.0, 1.0, 0.25});
    assert(store.declare(Parameter{"gain", real(0.0)}, floating, false, cs));
    assert(store.set_atomically({dmw::Parameter{"gain", real(0.5)}}));
    assert(!store.set_atomically({dmw::Parameter{"gain", real(0.3)}}));
    assert(!store.set_atomically({dmw::Parameter{"gain", real(1.5)}}));
    assert(store.get("gain").value().value.as_double() == 0.5);

    // Extreme signed endpoints must not overflow while computing the step offset.
    ParameterDescriptor extreme;
    extreme.integer_ranges.push_back(dmw::IntegerRange{
        std::numeric_limits<std::int64_t>::min(),
        std::numeric_limits<std::int64_t>::max(),
        std::numeric_limits<std::uint64_t>::max()});
    assert(store.declare(
        Parameter{"extreme", integer(std::numeric_limits<std::int64_t>::min())}, extreme, false, cs));
    assert(store.set_atomically(
        {dmw::Parameter{"extreme", integer(std::numeric_limits<std::int64_t>::max())}}));

    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto rejected_nan =
        store.set_atomically({dmw::Parameter{"gain", real(nan)}});
    assert(!rejected_nan);
    assert(rejected_nan.error().code() == ErrorCode::InvalidArgument);

    ParameterDescriptor invalid;
    invalid.integer_ranges.push_back(dmw::IntegerRange{10, 0, 0});
    const auto rejected = store.declare(Parameter{"broken", integer(1)}, invalid, false, cs);
    assert(!rejected);
    assert(rejected.error().code() == ErrorCode::InvalidArgument);

    ParameterDescriptor invalid_step;
    invalid_step.floating_point_ranges.push_back(
        dmw::FloatingPointRange{0.0, 1.0, nan});
    const auto rejected_step = store.declare(Parameter{"broken_step", real(0.0)}, invalid_step, false, cs);
    assert(!rejected_step);
    assert(rejected_step.error().code() == ErrorCode::InvalidArgument);
}

void test_atomic_set_and_revision_semantics() {
    dmw::impl::ParameterStoreState store(false, {});
    ParameterChangeSet cs1;
    assert(store.declare(Parameter{"alpha", integer(1)}, {}, false, cs1));
    assert(cs1.revision == 1 && cs1.new_parameters.size() == 1);
    ParameterChangeSet cs2;
    assert(store.declare(Parameter{"beta", integer(2)}, {}, false, cs2));
    assert(cs2.revision == 2 && cs2.new_parameters.size() == 1);

    // A failed atomic request must not apply any of its values or advance revision.
    const auto failed = store.set_atomically({
        dmw::Parameter{"alpha", integer(10)},
        dmw::Parameter{"missing", integer(1)},
    });
    assert(!failed);
    assert(failed.error().code() == ErrorCode::NotFound);
    assert(store.get("alpha").value().value.as_integer() == 1);

    const auto duplicates = store.set_atomically({
        dmw::Parameter{"alpha", integer(3)},
        dmw::Parameter{"alpha", integer(4)},
    });
    assert(!duplicates);
    assert(duplicates.error().code() == ErrorCode::InvalidArgument);

    // No-op set returns empty delta with revision == 0 and does not advance revision.
    const auto noop = store.set_atomically({
        dmw::Parameter{"alpha", integer(1)},
        dmw::Parameter{"beta", integer(2)},
    });
    assert(noop && noop.value().empty() && noop.value().revision == 0);

    const auto committed = store.set_atomically({
        dmw::Parameter{"alpha", integer(3)},
        dmw::Parameter{"beta", integer(2)},
    });
    assert(committed);
    assert(committed.value().revision == 3);
    assert(committed.value().changed_parameters.size() == 1);
    assert(committed.value().changed_parameters.front().name == "alpha");
    assert(committed.value().new_parameters.empty());
    assert(store.get("alpha").value().value.as_integer() == 3);

    // validate() must not mutate anything.
    const auto validated = store.validate({dmw::Parameter{"alpha", integer(4)}});
    assert(validated);
    assert(store.get("alpha").value().value.as_integer() == 3);

    ParameterChangeSet cs4;
    assert(store.undeclare("beta", cs4));
    assert(cs4.revision == 4);
    assert(cs4.deleted_parameters.size() == 1);
    assert(cs4.deleted_parameters.front().name == "beta");

    // Revision overflow refuses mutation without wrap.
    dmw::impl::ParameterStoreTestAccess::set_revision(
        store, std::numeric_limits<std::uint64_t>::max());
    const auto overflow_set = store.set_atomically({Parameter{"alpha", integer(99)}});
    assert(!overflow_set && overflow_set.error().code() == ErrorCode::ResourceExhausted);
    assert(store.get("alpha").value().value.as_integer() == 3);
    ParameterChangeSet overflow_cs;
    const auto overflow_decl = store.declare(Parameter{"gamma", integer(1)}, {}, false, overflow_cs);
    assert(!overflow_decl && overflow_decl.error().code() == ErrorCode::ResourceExhausted);
    const auto overflow_und = store.undeclare("alpha", overflow_cs);
    assert(!overflow_und && overflow_und.error().code() == ErrorCode::ResourceExhausted);
    // No-op still succeeds even at max revision.
    const auto noop_at_max = store.set_atomically({Parameter{"alpha", integer(3)}});
    assert(noop_at_max && noop_at_max.value().empty());
}

void test_listing() {
    dmw::impl::ParameterStoreState store(false, {});
    ParameterChangeSet cs;
    assert(store.declare(Parameter{"a.b.c", integer(1)}, {}, false, cs));
    assert(store.declare(Parameter{"a.b.d", integer(2)}, {}, false, cs));
    assert(store.declare(Parameter{"a.e", integer(3)}, {}, false, cs));

    const auto all = store.list({}, 0);
    assert(all);
    assert(all.value().names.size() == 3);
    assert(all.value().prefixes.empty());

    const auto shallow = store.list({}, 2);
    assert(shallow);
    assert(shallow.value().names.size() == 1);
    assert(shallow.value().names.front() == "a.e");
    assert(shallow.value().prefixes.size() == 1);
    assert(shallow.value().prefixes.front() == "a.b");

    const auto scoped = store.list({"a.b"}, 0);
    assert(scoped);
    assert(scoped.value().names.size() == 2);

    const auto empty = store.list({"nope"}, 0);
    assert(empty);
    assert(empty.value().names.empty());
}

void test_node_parameter_api_and_overrides() {
    auto context = dmw::Context::create({});
    assert(context);

    const auto arguments = dmw::parse_arguments({
        "--ros-args",
        "-p",
        "gain:=2.5",
        "-p",
        "/p/alpha:scoped:=7",
        "-p",
        "other:foreign:=1",
        "-p",
        "mode:=fast",
        "--",
    });
    assert(arguments);

    dmw::NodeOptions options;
    options.node_name = "alpha";
    options.node_namespace = "/p";
    options.arguments = arguments.value();
    auto node = context.value()->create_node(options);
    assert(node);
    assert(node.value()->fully_qualified_name() == "/p/alpha");

    ParameterChangeSet cs;
    const auto gain = node.value()->declare_parameter(Parameter{"gain", real(1.0)}, {}, false, cs);
    assert(gain && gain.value().value.as_double() == 2.5);
    assert(cs.revision == 1 && cs.new_parameters.size() == 1);

    const auto scoped =
        node.value()->declare_parameter(Parameter{"scoped", integer(0)}, {}, false, cs);
    assert(scoped && scoped.value().value.as_integer() == 7);
    assert(cs.revision == 2);

    const auto foreign =
        node.value()->declare_parameter(Parameter{"foreign", integer(0)}, {}, false, cs);
    assert(foreign && foreign.value().value.as_integer() == 0);
    assert(cs.revision == 3);

    const auto ignored =
        node.value()->declare_parameter(Parameter{"gain", real(1.0)}, {}, true, cs);
    assert(!ignored && ignored.error().code() == ErrorCode::AlreadyExists);

    const auto overridden_once = node.value()->declare_parameter(
        Parameter{"mode", ParameterValue::make_string("slow")}, {}, false, cs);
    assert(overridden_once && overridden_once.value().value.as_string() == "fast");
    assert(cs.revision == 4);

    assert(node.value()->get_parameter("gain").value().value.as_double() == 2.5);
    assert(node.value()->get_parameter("missing").error().code() == ErrorCode::NotFound);
    assert(node.value()->describe_parameter("gain"));
    assert(node.value()->describe_parameters({"gain", "mode"}).value().size() == 2);
    assert(node.value()->describe_parameters({"gain", "missing"}).error().code() ==
           ErrorCode::NotFound);
    const auto query = node.value()->query_parameters({"gain", "missing"});
    assert(query && query.value().size() == 2);
    assert(query.value()[0].declared && query.value()[0].value.as_double() == 2.5);
    assert(!query.value()[1].declared && query.value()[1].value.type() == dmw::ParameterType::NotSet);
    assert(node.value()->list_parameters({}, 0).value().names.size() == 4);

    ParameterChangeSet del_cs;
    assert(node.value()->undeclare_parameter("mode", del_cs));
    assert(del_cs.revision == 5 && del_cs.deleted_parameters.size() == 1);

    const auto rejected = node.value()->set_parameters_atomically(
        {dmw::Parameter{"undeclared", integer(1)}});
    assert(!rejected && rejected.error().code() == ErrorCode::NotFound);

    // DDS mode Node does not implicitly declare use_sim_time and allows manual
    // ROS clock override on its ros_clock() facade.
    assert(node.value()->get_parameter("use_sim_time").error().code() == ErrorCode::NotFound);
    auto dds_clock = node.value()->ros_clock();
    assert(dds_clock && !dds_clock.value()->ros_time_override_enabled().value());
    assert(dds_clock.value()->enable_ros_time_override(true));
    assert(dds_clock.value()->set_ros_time(dmw::TimePoint{5000, dmw::ClockType::Ros}));
    assert(dds_clock.value()->now().value().nanoseconds == 5000);

    // allow_undeclared_parameters makes unknown parameters observable and
    // implicitly declared by an atomic set.
    dmw::NodeOptions permissive;
    permissive.node_name = "beta";
    permissive.allow_undeclared_parameters = true;
    auto permissive_node = context.value()->create_node(permissive);
    assert(permissive_node);
    const auto unset = permissive_node.value()->get_parameter("unknown");
    assert(unset && unset.value().value.type() == dmw::ParameterType::NotSet);
    const auto unset_desc = permissive_node.value()->describe_parameter("unknown");
    assert(unset_desc && !unset_desc.value().read_only);
    const auto unset_descs = permissive_node.value()->describe_parameters({"unknown"});
    assert(unset_descs && unset_descs.value().size() == 1);
    const auto created = permissive_node.value()->set_parameters_atomically(
        {dmw::Parameter{"unknown", integer(9)}});
    assert(created && created.value().new_parameters.size() == 1 && created.value().revision == 1);
    assert(permissive_node.value()->get_parameter("unknown").value().value.as_integer() == 9);

    assert(context.value()->shutdown());
    const auto after_shutdown = node.value()->get_parameter("gain");
    assert(!after_shutdown && after_shutdown.error().code() == ErrorCode::ContextShutdown);
    const auto mutation_after_shutdown = node.value()->set_parameters_atomically(
        {dmw::Parameter{"gain", real(3.0)}});
    assert(!mutation_after_shutdown &&
           mutation_after_shutdown.error().code() == ErrorCode::ContextShutdown);

    const auto invalid_after_shutdown = node.value()->get_parameter("invalid-name");
    assert(!invalid_after_shutdown &&
           invalid_after_shutdown.error().code() == ErrorCode::InvalidName);
    const auto duplicate_after_shutdown = node.value()->set_parameters_atomically({
        dmw::Parameter{"gain", real(3.0)},
        dmw::Parameter{"gain", real(4.0)},
    });
    assert(!duplicate_after_shutdown &&
           duplicate_after_shutdown.error().code() == ErrorCode::InvalidArgument);
}

void test_ros2_use_sim_time_and_clock_atomicity() {
    dmw::ContextOptions ctx_opts;
    ctx_opts.runtime_mode = dmw::RuntimeMode::ROS2;
    ctx_opts.domain_id = 155;
    auto context = dmw::Context::create(ctx_opts);
    assert(context);

    // 1. Invalid override type for built-in use_sim_time fails Node creation.
    {
        dmw::NodeOptions bad_opts;
        bad_opts.node_name = "bad_sim_time_node";
        bad_opts.parameter_overrides = {Parameter{"use_sim_time", integer(42)}};
        auto bad_node = context.value()->create_node(bad_opts);
        assert(!bad_node && bad_node.error().code() == ErrorCode::InvalidArgument);
    }

    // 2. Override use_sim_time:=true starts Node with active ROS time override.
    {
        dmw::NodeOptions sim_opts;
        sim_opts.node_name = "sim_on_start";
        sim_opts.parameter_overrides = {Parameter{"use_sim_time", ParameterValue(true)}};
        auto sim_node = context.value()->create_node(sim_opts);
        assert(sim_node);
        assert(sim_node.value()->get_parameter("use_sim_time").value().value.as_bool());
        auto clock = sim_node.value()->ros_clock();
        assert(clock && clock.value()->ros_time_override_enabled().value());
        assert(clock.value()->now().value().nanoseconds == 0);
        // Manual Clock enable/set is rejected on ROS2 Node-owned clock.
        assert(clock.value()->enable_ros_time_override(false).error().code() ==
               ErrorCode::Unsupported);
        assert(clock.value()->set_ros_time(dmw::TimePoint{100, dmw::ClockType::Ros}).error().code() ==
               ErrorCode::Unsupported);
    }

    // 3. Default ROS2 Node starts with use_sim_time=false, forbids undeclare,
    //    commits activation atomically with ParameterStore, wakes TimeJumpEvent
    //    & Timer, and invalidates stale ClockUpdateTokens on deactivation.
    dmw::NodeOptions opts;
    opts.node_name = "ros2_param_clock";
    auto node = context.value()->create_node(opts);
    assert(node);
    assert(!node.value()->get_parameter("use_sim_time").value().value.as_bool());

    ParameterChangeSet cs;
    assert(node.value()->declare_parameter(
               Parameter{"use_sim_time", ParameterValue(false)}, {}, false, cs)
               .error()
               .code() == ErrorCode::AlreadyExists);
    assert(node.value()->undeclare_parameter("use_sim_time", cs).error().code() ==
           ErrorCode::InvalidState);

    auto ros_clock = node.value()->ros_clock();
    assert(ros_clock && !ros_clock.value()->ros_time_override_enabled().value());
    assert(node.value()->prepare_ros_time_update().error().code() == ErrorCode::InvalidState);

    auto jump_event = node.value()->create_time_jump_event();
    assert(jump_event);
    dmw::TimerOptions timer_opts;
    timer_opts.period = 100ms;
    auto timer = context.value()->create_timer(*ros_clock.value(), timer_opts);
    assert(timer);
    auto wait_set = context.value()->create_wait_set();
    assert(wait_set);
    auto jump_reg = wait_set.value()->add(*jump_event.value());
    auto timer_reg = wait_set.value()->add(*timer.value());
    assert(jump_reg && timer_reg);

    // Failed atomic batch containing use_sim_time MUST NOT activate the clock.
    const auto failed_batch = node.value()->set_parameters_atomically({
        Parameter{"use_sim_time", ParameterValue(true)},
        Parameter{"missing_param", integer(1)},
    });
    assert(!failed_batch && failed_batch.error().code() == ErrorCode::NotFound);
    assert(!node.value()->get_parameter("use_sim_time").value().value.as_bool());
    assert(!ros_clock.value()->ros_time_override_enabled().value());

    // Atomic activation: use_sim_time false -> true.
    const auto activated =
        node.value()->set_parameters_atomically({Parameter{"use_sim_time", ParameterValue(true)}});
    assert(activated && activated.value().revision == 1 &&
           activated.value().changed_parameters.size() == 1);
    assert(ros_clock.value()->ros_time_override_enabled().value());

    const auto jumped = wait_set.value()->wait(dmw::WaitTimeout::finite(1s).value());
    assert(jumped && jumped.value().status() == dmw::WaitStatus::Ready);
    dmw::TimeJumpInfo jump_info{};
    assert(jump_event.value()->take(jump_info).value());
    assert(jump_info.kind == dmw::TimeJumpKind::Activated);

    // Valid token updates ROS time and triggers Timer on WaitSet.
    const auto token1 = node.value()->prepare_ros_time_update();
    assert(token1);
    assert(node.value()->update_ros_time(
        token1.value(), dmw::TimePoint{100'000'000LL, dmw::ClockType::Ros}));
    assert(ros_clock.value()->now().value().nanoseconds == 100'000'000LL);
    assert(node.value()->update_ros_time(
        token1.value(), dmw::TimePoint{250'000'000LL, dmw::ClockType::Ros}));
    assert(timer.value()->is_ready().value());

    // Atomic deactivation invalidates token1.
    const auto deactivated =
        node.value()->set_parameters_atomically({Parameter{"use_sim_time", ParameterValue(false)}});
    assert(deactivated && deactivated.value().revision == 2);
    assert(!ros_clock.value()->ros_time_override_enabled().value());
    assert(node.value()->update_ros_time(
               token1.value(), dmw::TimePoint{300'000'000LL, dmw::ClockType::Ros})
               .error()
               .code() == ErrorCode::Interrupted);
    assert(jump_event.value()->take(jump_info).value());
    assert(jump_info.kind == dmw::TimeJumpKind::Deactivated);

    // Concurrent toggling & observation is race-free.
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire)) {
            (void)node.value()->get_parameter("use_sim_time");
            (void)ros_clock.value()->ros_time_override_enabled();
            (void)ros_clock.value()->now();
        }
    });
    for (int i = 0; i < 40; ++i) {
        const bool next = (i % 2) == 0;
        assert(node.value()->set_parameters_atomically(
            {Parameter{"use_sim_time", ParameterValue(next)}}));
    }
    stop.store(true, std::memory_order_release);
    reader.join();

    assert(wait_set.value()->remove(jump_reg.value()));
    assert(wait_set.value()->remove(timer_reg.value()));
    assert(context.value()->shutdown());
}

}  // namespace

int main() {
    test_value_types();
    test_name_validation();
    test_literal_parsing();
    test_store_declare_and_get();
    test_typing_and_read_only();
    test_ranges_and_steps();
    test_atomic_set_and_revision_semantics();
    test_listing();
    test_node_parameter_api_and_overrides();
    test_ros2_use_sim_time_and_clock_atomicity();
    return 0;
}
