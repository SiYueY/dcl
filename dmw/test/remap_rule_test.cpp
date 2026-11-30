#include <cassert>
#include <string>
#include <vector>

#include "impl/remap.hpp"

#ifdef DMW_TEST_RCL
#include <rcl/arguments.h>
#include <rcl/remap.h>
#endif

namespace {

std::vector<std::string> argv(const std::vector<std::string>& rules) {
    std::vector<std::string> result{"app", "--ros-args"};
    for (const auto& rule : rules) {
        result.push_back("-r");
        result.push_back(rule);
    }
    result.push_back("--");
    return result;
}

struct Case {
    std::vector<std::string> local;
    std::vector<std::string> global;
    std::string request{"input"};
    std::string node{"node"};
    std::string node_namespace{"/ns"};
    std::string expected{"/ns/output"};
};

#ifdef DMW_TEST_RCL
class RclArguments {
public:
    explicit RclArguments(const std::vector<std::string>& rules) {
        const auto storage = argv(rules);
        std::vector<const char*> pointers;
        for (const auto& value : storage) pointers.push_back(value.c_str());
        assert(
            rcl_parse_arguments(
                static_cast<int>(pointers.size()), pointers.data(), rcl_get_default_allocator(),
                &value) == RCL_RET_OK);
    }

    ~RclArguments() { assert(rcl_arguments_fini(&value) == RCL_RET_OK); }
    rcl_arguments_t value{rcl_get_zero_initialized_arguments()};
};

std::string take(char* value, const std::string& fallback) {
    if (value == nullptr) return fallback;
    const std::string result(value);
    rcl_get_default_allocator().deallocate(value, nullptr);
    return result;
}
#endif

void check(const Case& test) {
    auto local = dmw::parse_arguments(argv(test.local));
    auto global = dmw::parse_arguments(argv(test.global));
    assert(local && global);
    auto rules = local.value().remaps();
    rules.insert(rules.end(), global.value().remaps().begin(), global.value().remaps().end());
    std::string node = "node";
    std::string node_namespace = "/ns";
    if (auto value = dmw::impl::special_remap(rules, node, true)) node = *value;
    if (auto value = dmw::impl::special_remap(rules, node, false)) node_namespace = *value;
    assert(node == test.node && node_namespace == test.node_namespace);
    auto resolved = dmw::impl::resolve_remapped_name(node, node_namespace, rules, test.request);
    assert(resolved && resolved.value() == test.expected);
#ifdef DMW_TEST_RCL
    RclArguments local_rcl(test.local), global_rcl(test.global);
    auto allocator = rcl_get_default_allocator();
    char* output = nullptr;
    assert(
        rcl_remap_node_name(&local_rcl.value, &global_rcl.value, "node", allocator, &output) ==
        RCL_RET_OK);
    const auto actual_node = take(output, "node");
    output = nullptr;
    assert(
        rcl_remap_node_namespace(
            &local_rcl.value, &global_rcl.value, actual_node.c_str(), allocator, &output) ==
        RCL_RET_OK);
    const auto actual_namespace = take(output, "/ns");
    assert(actual_node == node && actual_namespace == node_namespace);
    const auto expanded = dmw::impl::expand_entity_name(node, node_namespace, test.request);
    assert(expanded);
    for (bool service : {false, true}) {
        output = nullptr;
        const auto remap = service ? rcl_remap_service_name : rcl_remap_topic_name;
        assert(
            remap(
                &local_rcl.value, &global_rcl.value, expanded.value().c_str(), actual_node.c_str(),
                actual_namespace.c_str(), allocator, &output) == RCL_RET_OK);
        assert(take(output, expanded.value()) == resolved.value());
    }
#endif
}

}  // namespace

int main() {
    check({{"input:=output", "input:=later"}, {}});
    check({{"input:=output", "input:=later"}, {"input:=global"}});
    check({{"unrelated:=elsewhere"}, {"input:=output"}});
    check({{"other:input:=wrong", "node:input:=output"}, {}});
    check({{"input:=output", "node:input:=later"}, {}});
    check({{"input:=output", "output:=chained"}, {}});
    check(
        {{"__node:=renamed", "node:__ns:=/wrong", "renamed:__ns:=/new", "node:input:=wrong",
          "renamed:input:=output"},
         {},
         "input",
         "renamed",
         "/new",
         "/new/output"});
    check(
        {{"node:__name:=renamed", "__node:=later", "renamed:__ns:=/new", "input:=output"},
         {},
         "input",
         "renamed",
         "/new",
         "/new/output"});
    check(
        {{"__node:=local", "input:=output"},
         {"__node:=global"},
         "input",
         "local",
         "/ns",
         "/ns/output"});
    check({{"~/input:=~/output"}, {}, "~/input", "node", "/ns", "/ns/node/output"});
    check({{"/absolute:=~/output"}, {}, "/absolute", "node", "/ns", "/ns/node/output"});

    auto parsed = dmw::parse_arguments(argv(
        {"other:__node:=ignored", "__name:=first", "__node:=last", "node:__ns:=/scoped",
         "__ns:=/first", "__ns:=/last"}));
    assert(parsed && parsed.value().remaps().size() == 6);
    assert(parsed.value().node_name_remap() == "first");
    assert(parsed.value().namespace_remap() == "/first");
    for (const auto* rule : {"*:=target", "input:=\\1", "rostopic://input:=target"}) {
        auto invalid = dmw::parse_arguments(argv({rule}));
        assert(!invalid && invalid.error().code() == dmw::ErrorCode::Unsupported);
    }
    for (const auto* rule :
         {"bad/:=target", "9node:input:=output", "__node:=bad/name", "input:=bad//name"}) {
        auto invalid = dmw::parse_arguments(argv({rule}));
        assert(!invalid && invalid.error().code() == dmw::ErrorCode::InvalidName);
    }
    auto unterminated = dmw::parse_arguments({"--ros-args", "-r", "input:=output"});
    assert(unterminated && unterminated.value().remaps().size() == 1);
    auto parameters = dmw::parse_arguments({"--ros-args", "-p", "gain:=1", "-p", "gain:=2"});
    assert(parameters && parameters.value().parameter_overrides().size() == 2);
    assert(std::get<std::string>(parameters.value().parameter_overrides().front().value) == "1");
    assert(std::get<std::string>(parameters.value().parameter_overrides().back().value) == "2");
    auto unparsed = dmw::parse_arguments({"--ros-args", "--unknown", "value", "--"});
    assert(
        unparsed &&
        unparsed.value().unparsed_arguments() == std::vector<std::string>({"--unknown", "value"}));
}
