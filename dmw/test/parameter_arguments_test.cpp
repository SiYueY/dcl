#include <cassert>
#include <string>
#include <vector>

#include "dmw/context.hpp"

namespace {

void invalid_file(
    const std::vector<std::string>& argv, const std::vector<dmw::ParameterFileOverrides>& files) {
    const auto result = dmw::parse_arguments(argv, files);
    assert(!result && result.error().code() == dmw::ErrorCode::InvalidArgument);
}

}  // namespace

int main() {
    using Value = dmw::ParameterValue;
    const std::vector<std::string> argv{
        "--ros-args", "-p",      "gain:=1", "--params-file",   "/not/read/by/dmw.yaml",
        "-p",         "gain:=3", "-r",      "__node:=renamed", "-r",
        "__ns:=/p"};
    const dmw::ParameterFileOverrides file{
        3,
        {{"gain", Value::make_integer(2), "/**"},
         {"text", Value::make_string("42"), "/p/*"},
         {"scoped", Value::make_integer(7), "/**/renamed"},
         {"zero_segments", Value::make_integer(8), "/p/**/renamed"},
         {"foreign", Value::make_bool(true), "/q/**"}}};
    auto unexpanded = dmw::parse_arguments(argv);
    assert(!unexpanded && unexpanded.error().code() == dmw::ErrorCode::Unsupported);
    auto global = dmw::parse_arguments(argv, {file});
    assert(global && global.value().parameter_overrides().size() == 7);
    assert(std::get<std::string>(global.value().parameter_overrides().front().value) == "1");
    assert(std::get<Value>(global.value().parameter_overrides()[2].value).as_string() == "42");
    assert(std::get<std::string>(global.value().parameter_overrides().back().value) == "3");

    invalid_file(argv, {});
    invalid_file(argv, {file, file});
    auto wrong_index = file;
    wrong_index.argument_index = 4;
    invalid_file(argv, {wrong_index});
    auto text_in_file = file;
    text_in_file.overrides.front().value = std::string("2");
    invalid_file(argv, {text_in_file});
    for (const auto* selector : {"relative/name", "/p/part*", "/p/***", "/p/", "/p//renamed"}) {
        auto invalid = file;
        invalid.overrides.front().node_selector = selector;
        invalid_file(argv, {invalid});
    }
    invalid_file({"--params-file", "outside-ros.yaml"}, {{0, {}}});
    invalid_file({"--ros-args", "--params-file"}, {{1, {}}});

    dmw::ContextOptions context_options;
    context_options.domain_id = 152;
    context_options.arguments = global.value();
    auto context = dmw::Context::create(context_options);
    assert(context);
    auto local = dmw::parse_arguments(
        {"--ros-args", "--params-file", "local.yaml", "-p", "gain:=5"},
        {{1, {{"gain", Value::make_integer(4), "/**"}}}});
    assert(local);
    dmw::NodeOptions options;
    options.node_name = "original";
    options.arguments = local.value();
    auto node = context.value()->create_node(options);
    assert(node && node.value()->fully_qualified_name() == "/p/renamed");
    dmw::ParameterChangeSet cs;
    auto gain = node.value()->declare_parameter({"gain", Value::make_integer(0)}, {}, false, cs);
    assert(gain && gain.value().value.as_integer() == 5);
    auto text = node.value()->declare_parameter({"text", Value::make_string("default")}, {}, false, cs);
    assert(text && text.value().value.as_string() == "42");
    auto scoped = node.value()->declare_parameter({"scoped", Value::make_integer(0)}, {}, false, cs);
    assert(scoped && scoped.value().value.as_integer() == 7);
    auto zero = node.value()->declare_parameter({"zero_segments", Value::make_integer(0)}, {}, false, cs);
    assert(zero && zero.value().value.as_integer() == 8);
    auto foreign = node.value()->declare_parameter({"foreign", Value::make_bool(false)}, {}, false, cs);
    assert(foreign && !foreign.value().value.as_bool());
    node.value().reset();

    options.parameter_overrides = {{"gain", Value::make_integer(6)}};
    node = context.value()->create_node(options);
    assert(node);
    gain = node.value()->declare_parameter({"gain", Value::make_integer(0)}, {}, false, cs);
    assert(gain && gain.value().value.as_integer() == 6);
    node.value().reset();
    options.parameter_overrides.push_back({"gain", Value::make_integer(9)});
    auto duplicate = context.value()->create_node(options);
    assert(!duplicate && duplicate.error().code() == dmw::ErrorCode::InvalidArgument);

    options.parameter_overrides.clear();
    options.use_global_arguments = false;
    node = context.value()->create_node(options);
    assert(node && node.value()->fully_qualified_name() == "/original");
    gain = node.value()->declare_parameter({"gain", Value::make_integer(0)}, {}, false, cs);
    assert(gain && gain.value().value.as_integer() == 5);
    text = node.value()->declare_parameter({"text", Value::make_string("default")}, {}, false, cs);
    assert(text && text.value().value.as_string() == "default");
    node.value().reset();
    assert(context.value()->shutdown());
    assert(context.value()->finalize());
}
