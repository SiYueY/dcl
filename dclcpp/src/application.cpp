#include "internal.hpp"

#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace dclcpp {

DclException::DclException(Error err)
: std::runtime_error(std::string(err.message())), error_(std::move(err)) {}

const Error& DclException::error() const noexcept { return error_; }

Result<dmw::Arguments> parse_arguments(const std::vector<std::string>& arguments) {
    return dmw::parse_arguments(arguments);
}

namespace {

std::string trim(std::string_view sv) {
    std::size_t s = 0;
    while (s < sv.size() && (sv[s] == ' ' || sv[s] == '\t' || sv[s] == '\r' || sv[s] == '\n')) ++s;
    std::size_t e = sv.size();
    while (e > s && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) --e;
    return std::string(sv.substr(s, e - s));
}

std::string format_param_value_yaml(const dmw::ParameterValue& v) {
    switch (v.type()) {
        case dmw::ParameterType::NotSet:
            return "null";
        case dmw::ParameterType::Bool:
            return v.as_bool() ? "true" : "false";
        case dmw::ParameterType::Integer:
            return std::to_string(v.as_integer());
        case dmw::ParameterType::Double: {
            std::ostringstream oss;
            oss << v.as_double();
            std::string s = oss.str();
            if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
                s.find('E') == std::string::npos) {
                s += ".0";
            }
            return s;
        }
        case dmw::ParameterType::String: {
            std::string out = "\"";
            for (char c : v.as_string()) {
                if (c == '"' || c == '\\') out.push_back('\\');
                out.push_back(c);
            }
            out.push_back('"');
            return out;
        }
        default:
            return "[]";
    }
}

dmw::ParameterValue parse_yaml_scalar(const std::string& raw) {
    if (raw == "true" || raw == "True" || raw == "TRUE") {
        return dmw::ParameterValue::make_bool(true);
    }
    if (raw == "false" || raw == "False" || raw == "FALSE") {
        return dmw::ParameterValue::make_bool(false);
    }
    if (raw.size() >= 2 && ((raw.front() == '"' && raw.back() == '"') ||
                            (raw.front() == '\'' && raw.back() == '\''))) {
        return dmw::ParameterValue::make_string(raw.substr(1, raw.size() - 2));
    }
    try {
        std::size_t pos = 0;
        const long long iv = std::stoll(raw, &pos, 10);
        if (pos == raw.size()) return dmw::ParameterValue::make_integer(iv);
    } catch (...) {
    }
    try {
        std::size_t pos = 0;
        const double dv = std::stod(raw, &pos);
        if (pos == raw.size()) return dmw::ParameterValue::make_double(dv);
    } catch (...) {
    }
    return dmw::ParameterValue::make_string(raw);
}

struct GlobalAppState {
    std::mutex mutex;
    std::shared_ptr<Context> context;
    std::shared_ptr<SingleThreadedExecutor> executor;
};

GlobalAppState& app_state() {
    static GlobalAppState s;
    return s;
}

}  // namespace

Result<std::vector<Parameter>> load_parameter_file(
    std::string_view path, std::string_view node_fqn) {
    std::ifstream file{std::string(path)};
    if (!file.is_open()) {
        return Result<std::vector<Parameter>>::failure(
            Error(ErrorCode::NotFound, "Parameter file could not be opened"));
    }
    std::vector<Parameter> out;
    std::string line;
    bool in_target_node = false;
    bool in_ros_params = false;
    while (std::getline(file, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        const std::string trimmed = trim(line);
        if (trimmed.empty()) continue;

        const std::size_t indent = line.find_first_not_of(" \t");
        if (indent == 0 && trimmed.back() == ':') {
            const std::string section = trim(trimmed.substr(0, trimmed.size() - 1));
            in_target_node = (section == node_fqn || section == "/**");
            in_ros_params = false;
            continue;
        }
        if (in_target_node && trimmed == "ros__parameters:") {
            in_ros_params = true;
            continue;
        }
        if (in_target_node && in_ros_params) {
            const auto colon = trimmed.find(':');
            if (colon == std::string::npos) continue;
            const std::string key = trim(trimmed.substr(0, colon));
            const std::string val = trim(trimmed.substr(colon + 1));
            if (!key.empty()) {
                out.push_back(Parameter{key, parse_yaml_scalar(val)});
            }
        }
    }
    return Result<std::vector<Parameter>>::success(std::move(out));
}

Result<std::string> format_parameter_file(
    std::string_view node_fqn, const std::vector<Parameter>& parameters) {
    if (node_fqn.empty()) {
        return Result<std::string>::failure(
            Error(ErrorCode::InvalidName, "node_fqn must not be empty"));
    }
    std::ostringstream oss;
    oss << node_fqn << ":\n";
    oss << "  ros__parameters:\n";
    for (const auto& p : parameters) {
        oss << "    " << p.name << ": " << format_param_value_yaml(p.value) << "\n";
    }
    return Result<std::string>::success(oss.str());
}

namespace {

bool arguments_non_empty(const dmw::Arguments& a) noexcept {
    return !a.remaps().empty() || !a.parameter_overrides().empty() ||
           !a.unparsed_arguments().empty() || !a.node_name_remap().empty() ||
           !a.namespace_remap().empty();
}

Result<std::uint32_t> parse_ros_domain_id_env() {
    const char* raw = std::getenv("ROS_DOMAIN_ID");
    if (raw == nullptr || raw[0] == '\0') {
        return Result<std::uint32_t>::success(0U);
    }
    std::string s = trim(raw);
    if (s.empty()) {
        return Result<std::uint32_t>::success(0U);
    }
    if (s[0] == '-' || s[0] == '+') {
        return Result<std::uint32_t>::failure(
            Error(ErrorCode::InvalidArgument, "ROS_DOMAIN_ID must be an unsigned integer in [0, 232]"));
    }
    try {
        std::size_t pos = 0;
        const unsigned long val = std::stoul(s, &pos, 10);
        if (pos != s.size() || val > 232UL) {
            return Result<std::uint32_t>::failure(
                Error(ErrorCode::InvalidArgument, "ROS_DOMAIN_ID must be an integer in [0, 232]"));
        }
        return Result<std::uint32_t>::success(static_cast<std::uint32_t>(val));
    } catch (...) {
        return Result<std::uint32_t>::failure(
            Error(ErrorCode::InvalidArgument, "ROS_DOMAIN_ID is not a valid integer"));
    }
}

}  // namespace

Result<void> init(int argc, char* const* argv) {
    auto dom = parse_ros_domain_id_env();
    if (!dom) return Result<void>::failure(std::move(dom.error()));
    ContextOptions opts;
    opts.runtime.domain_id = dom.value();
    return init(argc, argv, opts);
}

Result<void> init(int argc, char* const* argv, const ContextOptions& options) {
    if (argc < 0) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "argc must be non-negative"));
    }
    if (argc > 1 && argv == nullptr) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "argv must not be null when argc > 1"));
    }
    if (argc > 1 && arguments_non_empty(options.runtime.arguments)) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "Ambiguous arguments: ContextOptions::runtime.arguments and argc/argv cannot both be set"));
    }

    auto& s = app_state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.context && !s.context->is_shutdown()) {
        return Result<void>::failure(
            Error(ErrorCode::AlreadyExists, "Global default dclcpp Context is already initialized"));
    }
    ContextOptions opts = options;
    if (argc > 1 && argv != nullptr) {
        std::vector<std::string> args;
        args.reserve(static_cast<std::size_t>(argc - 1));
        for (int i = 1; i < argc; ++i) {
            if (argv[i] != nullptr) args.emplace_back(argv[i]);
        }
        auto parsed = dmw::parse_arguments(args);
        if (!parsed) return Result<void>::failure(std::move(parsed.error()));
        opts.runtime.arguments = std::move(parsed.value());
    }
    auto ctx = Context::create(opts);
    if (!ctx) return Result<void>::failure(std::move(ctx.error()));
    auto exec = SingleThreadedExecutor::create(ctx.value());
    if (!exec) {
        (void)ctx.value()->shutdown();
        return Result<void>::failure(std::move(exec.error()));
    }
    s.context = std::move(ctx.value());
    s.executor = std::move(exec.value());
    return Result<void>::success();
}

Result<std::shared_ptr<Node>> create_node(std::string_view name, const NodeOptions& options) {
    std::shared_ptr<Context> ctx;
    std::shared_ptr<SingleThreadedExecutor> exec;
    {
        auto& s = app_state();
        std::lock_guard<std::mutex> lock(s.mutex);
        ctx = s.context;
        exec = s.executor;
    }
    if (!ctx || ctx->is_shutdown() || !exec) {
        return Result<std::shared_ptr<Node>>::failure(
            Error(ErrorCode::InvalidState, "Global default dclcpp Context is not initialized"));
    }
    NodeOptions opts = options;
    opts.runtime.node_name = std::string(name);
    auto node = ctx->create_node(opts);
    if (!node) return node;
    auto added = exec->add_node(node.value());
    if (!added) {
        (void)node.value()->close();
        return Result<std::shared_ptr<Node>>::failure(std::move(added.error()));
    }
    return node;
}

bool ok() noexcept {
    auto& s = app_state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.context && !s.context->is_shutdown();
}

namespace {

Result<std::shared_ptr<SingleThreadedExecutor>> get_or_create_app_executor(
    const std::shared_ptr<Node>& node) {
    if (!node) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(
            Error(ErrorCode::InvalidArgument, "Node must not be null"));
    }
    std::shared_ptr<Context> ctx;
    std::shared_ptr<SingleThreadedExecutor> exec;
    {
        auto& s = app_state();
        std::lock_guard<std::mutex> lock(s.mutex);
        ctx = s.context;
        exec = s.executor;
    }
    if (!ctx || ctx->is_shutdown() || !exec) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(
            Error(ErrorCode::ContextShutdown, "Global default Context is not active"));
    }
    auto nb = NodeAccess::backing(*node);
    if (!nb || node->is_closed()) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto added = exec->add_node(node);
    if (!added) {
        // Already attached to the default executor is expected (create_node auto-attaches).
        // Distinguish "attached to THIS executor" vs "attached to a DIFFERENT executor".
        bool already_on_default = false;
        if (added.error().code() == ErrorCode::Busy) {
            std::lock_guard<std::mutex> lock(nb->mutex);
            if (auto cur = nb->attached_executor.lock()) {
                // Verify by checking whether add_node returned Busy because it's already ours:
                // We can check attached_nodes membership on exec cleanly by checking node's context.
                already_on_default = (cur->context == nb->context);
            }
        }
        if (!already_on_default) {
            return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(std::move(added.error()));
        }
    }
    return Result<std::shared_ptr<SingleThreadedExecutor>>::success(std::move(exec));
}

}  // namespace

Result<void> spin(const std::shared_ptr<Node>& node) {
    auto exec = get_or_create_app_executor(node);
    if (!exec) return Result<void>::failure(std::move(exec.error()));
    return exec.value()->spin();
}

Result<bool> spin_once(const std::shared_ptr<Node>& node, WaitTimeout timeout) {
    auto exec = get_or_create_app_executor(node);
    if (!exec) return Result<bool>::failure(std::move(exec.error()));
    return exec.value()->spin_once(timeout);
}

Result<void> shutdown(WaitTimeout timeout) {
    std::shared_ptr<Context> ctx;
    std::shared_ptr<SingleThreadedExecutor> exec;
    {
        auto& s = app_state();
        std::lock_guard<std::mutex> lock(s.mutex);
        ctx = s.context;
        exec = s.executor;
    }
    if (!ctx) return Result<void>::success();
    if (exec) (void)exec->shutdown(timeout);
    auto r = ctx->shutdown(timeout);
    if (r) {
        auto& s = app_state();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.context == ctx) {
            s.executor.reset();
            s.context.reset();
        }
    }
    return r;
}

namespace api_private {

Result<bool> app_spin_until_future_complete_erased(
    const std::shared_ptr<Node>& node,
    const std::shared_ptr<FutureStateBase>& state,
    WaitTimeout timeout) {
    auto exec = get_or_create_app_executor(node);
    if (!exec) return Result<bool>::failure(std::move(exec.error()));
    return spin_until_future_complete_erased(*exec.value(), state, timeout);
}

}  // namespace api_private

}  // namespace dclcpp
