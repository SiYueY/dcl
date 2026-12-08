#include "internal.hpp"

#include <algorithm>
#include <utility>

namespace dclcpp {

struct ParameterCallbackHandle::Backing {
    std::weak_ptr<NodeBacking> node;
    std::uint64_t id{0};
    bool is_post{false};
    std::atomic<bool> closed{false};

    void unregister() noexcept {
        if (closed.exchange(true, std::memory_order_acq_rel)) return;
        if (auto nb = node.lock()) {
            std::lock_guard<std::mutex> lock(nb->mutex);
            auto& vec = is_post ? nb->post_set_callbacks : nb->on_set_callbacks;
            vec.erase(
                std::remove_if(vec.begin(), vec.end(),
                               [this](const NodeBacking::ParamCbEntry& e) { return e.id == id; }),
                vec.end());
        }
    }
};

ParameterCallbackHandle::~ParameterCallbackHandle() noexcept {
    if (backing_) backing_->unregister();
}

Result<void> ParameterCallbackHandle::close() {
    if (backing_) backing_->unregister();
    return Result<void>::success();
}

void NodeBacking::register_waitable(const std::shared_ptr<WaitableBinding>& binding) {
    std::shared_ptr<ExecutorBacking> exec;
    {
        std::lock_guard<std::mutex> lock(mutex);
        waitables.push_back(binding);
        exec = attached_executor.lock();
    }
    if (exec) {
        exec->attach_waitable_from_node(shared_from_this(), binding);
    }
}

void NodeBacking::unregister_waitable(std::uint64_t binding_id) {
    std::shared_ptr<ExecutorBacking> exec;
    {
        std::lock_guard<std::mutex> lock(mutex);
        waitables.erase(
            std::remove_if(waitables.begin(), waitables.end(),
                           [binding_id](const std::shared_ptr<WaitableBinding>& wb) {
                               return wb && wb->binding_id == binding_id;
                           }),
            waitables.end());
        exec = attached_executor.lock();
    }
    if (exec) {
        exec->detach_waitable(binding_id);
    }
}

void NodeBacking::register_child(const std::shared_ptr<EntityBacking>& child) {
    std::lock_guard<std::mutex> lock(mutex);
    child_entities.push_back(child);
}

static std::shared_ptr<Clock> wrap_dmw_clock(
    const std::shared_ptr<ContextBacking>& ctx, std::unique_ptr<dmw::Clock> dmw_clock) {
    auto cb = std::make_shared<ClockPayload>();
    cb->context = ctx;
    cb->dmw_clock = std::move(dmw_clock);
    auto eb = std::make_shared<EntityBacking>();
    eb->context = ctx;
    eb->payload = cb;
    eb->on_close = [cb]() { cb->dmw_clock.reset(); };
    ctx->register_entity(eb);
    return ClockAccess::make(std::move(eb));
}

Result<std::shared_ptr<Clock>> Context::create_clock(dmw::ClockType type) {
    if (!backing_ || !backing_->dmw_context || backing_->is_shutdown()) {
        return Result<std::shared_ptr<Clock>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto clk = backing_->dmw_context->create_clock(type);
    if (!clk) return Result<std::shared_ptr<Clock>>::failure(std::move(clk.error()));
    return Result<std::shared_ptr<Clock>>::success(
        wrap_dmw_clock(backing_, std::move(clk.value())));
}

namespace {

class ParameterMutationGuard {
public:
    ParameterMutationGuard() = default;
    ~ParameterMutationGuard() noexcept { release(); }
    ParameterMutationGuard(const ParameterMutationGuard&) = delete;
    ParameterMutationGuard& operator=(const ParameterMutationGuard&) = delete;

    Result<void> acquire(const std::shared_ptr<NodeBacking>& nb) {
        std::lock_guard<std::mutex> lock(nb->mutex);
        const auto self = std::this_thread::get_id();
        if (nb->parameter_mutation_active) {
            if (nb->parameter_mutation_owner == self) {
                return Result<void>::failure(Error(
                    ErrorCode::InvalidState,
                    "Recursive parameter mutation inside a parameter callback is forbidden"));
            }
            return Result<void>::failure(Error(
                ErrorCode::Busy,
                "Concurrent parameter mutation is already in progress on this Node"));
        }
        nb->parameter_mutation_active = true;
        nb->parameter_mutation_owner = self;
        nb_ = nb;
        return Result<void>::success();
    }

    void release() noexcept {
        if (!nb_) return;
        std::lock_guard<std::mutex> lock(nb_->mutex);
        nb_->parameter_mutation_active = false;
        nb_->parameter_mutation_owner = {};
        nb_.reset();
    }

private:
    std::shared_ptr<NodeBacking> nb_;
};

void dispatch_parameter_change(
    const std::shared_ptr<NodeBacking>& nb, const dmw::ParameterChangeSet& changes) {
    std::vector<ParameterEventCallback> post_cbs;
    std::function<void(const dmw::ParameterChangeSet&)> event_pub;
    {
        std::lock_guard<std::mutex> lock(nb->mutex);
        for (const auto& e : nb->post_set_callbacks) post_cbs.push_back(e.post_set);
        event_pub = nb->parameter_event_publish_fn;
    }
    if (event_pub && (!changes.new_parameters.empty() || !changes.changed_parameters.empty() ||
                      !changes.deleted_parameters.empty())) {
        try {
            event_pub(changes);
        } catch (...) {
        }
    }
    for (const auto& cb : post_cbs) {
        if (cb) {
            try {
                cb(changes);
            } catch (...) {
            }
        }
    }
}

Result<SetParameterResult> set_parameters_atomically_guarded(
    const std::shared_ptr<NodeBacking>& nb, const std::vector<Parameter>& parameters) {
    auto validated = nb->dmw_node->validate_parameters(parameters);
    if (!validated) {
        return Result<SetParameterResult>::success(
            SetParameterResult{false, std::string(validated.error().message())});
    }
    std::vector<ParameterCallback> on_cbs;
    {
        std::lock_guard<std::mutex> lock(nb->mutex);
        for (const auto& e : nb->on_set_callbacks) on_cbs.push_back(e.on_set);
    }
    for (const auto& cb : on_cbs) {
        if (!cb) continue;
        try {
            const auto r = cb(parameters);
            if (!r.successful) {
                return Result<SetParameterResult>::success(r);
            }
        } catch (const std::exception& e) {
            return Result<SetParameterResult>::success(
                SetParameterResult{false, std::string("Parameter callback exception: ") + e.what()});
        } catch (...) {
            return Result<SetParameterResult>::success(
                SetParameterResult{false, "Unknown parameter callback exception"});
        }
    }
    auto committed = nb->dmw_node->set_parameters_atomically(parameters);
    if (!committed) {
        return Result<SetParameterResult>::success(
            SetParameterResult{false, std::string(committed.error().message())});
    }
    dispatch_parameter_change(nb, committed.value());
    return Result<SetParameterResult>::success(SetParameterResult{true, ""});
}

}  // namespace

Result<std::shared_ptr<Node>> Context::create_node(const NodeOptions& options) {
    if (!backing_ || !backing_->dmw_context || backing_->is_shutdown()) {
        return Result<std::shared_ptr<Node>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto dmw_node = backing_->dmw_context->create_node(options.runtime);
    if (!dmw_node) return Result<std::shared_ptr<Node>>::failure(std::move(dmw_node.error()));

    auto ros_clk = dmw_node.value()->ros_clock();
    if (!ros_clk) return Result<std::shared_ptr<Node>>::failure(std::move(ros_clk.error()));

    auto nb = std::make_shared<NodeBacking>();
    nb->context = backing_;
    nb->options = options;
    nb->name = std::string(dmw_node.value()->name());
    nb->node_namespace = std::string(dmw_node.value()->node_namespace());
    nb->fqn = std::string(dmw_node.value()->fully_qualified_name());
    nb->dmw_node = std::move(dmw_node.value());
    nb->default_clock = wrap_dmw_clock(backing_, std::move(ros_clk.value()));

    auto eb = std::make_shared<EntityBacking>();
    eb->context = backing_;
    eb->payload = nb;
    nb->node_id = backing_->register_entity(eb);

    eb->on_close = [nb]() {
        std::shared_ptr<ExecutorBacking> exec;
        std::vector<std::shared_ptr<EntityBacking>> children;
        std::vector<std::shared_ptr<Entity>> owned_ext;
        {
            std::lock_guard<std::mutex> lock(nb->mutex);
            exec = nb->attached_executor.lock();
            for (auto& w : nb->child_entities) {
                if (auto c = w.lock()) children.push_back(std::move(c));
            }
            nb->child_entities.clear();
            nb->waitables.clear();
            nb->on_set_callbacks.clear();
            nb->post_set_callbacks.clear();
            nb->parameter_event_publish_fn = nullptr;
            owned_ext.swap(nb->owned_extension_entities);
        }
        for (auto it = owned_ext.rbegin(); it != owned_ext.rend(); ++it) {
            if (*it) (void)(*it)->close();
        }
        owned_ext.clear();
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            (void)(*it)->close();
        }
        if (exec) (void)exec->remove_node(nb, true);
        if (nb->default_clock) (void)nb->default_clock->close();
        nb->dmw_node.reset();
    };

    auto node = NodeAccess::make(std::move(eb));
    if (backing_->options.runtime.runtime_mode == RuntimeMode::ROS2 &&
        (options.enable_parameter_services || options.enable_parameter_events)) {
        auto wired = wire_node_parameter_extensions(node);
        if (!wired) {
            (void)node->close();
            return Result<std::shared_ptr<Node>>::failure(std::move(wired.error()));
        }
    }
    return Result<std::shared_ptr<Node>>::success(std::move(node));
}

std::string_view Node::name() const noexcept {
    auto nb = NodeAccess::backing(*this);
    return nb ? std::string_view(nb->name) : std::string_view{};
}

std::string_view Node::node_namespace() const noexcept {
    auto nb = NodeAccess::backing(*this);
    return nb ? std::string_view(nb->node_namespace) : std::string_view{};
}

std::string_view Node::fully_qualified_name() const noexcept {
    auto nb = NodeAccess::backing(*this);
    return nb ? std::string_view(nb->fqn) : std::string_view{};
}

Result<std::shared_ptr<Clock>> Node::get_clock() const {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->default_clock) {
        return Result<std::shared_ptr<Clock>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    return Result<std::shared_ptr<Clock>>::success(nb->default_clock);
}

Result<Parameter> Node::declare_parameter(
    const Parameter& parameter, const ParameterDescriptor& descriptor, bool ignore_override) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<Parameter>::failure(Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    ParameterMutationGuard guard;
    if (auto g = guard.acquire(nb); !g) {
        return Result<Parameter>::failure(std::move(g.error()));
    }
    dmw::ParameterChangeSet changes;
    auto res = nb->dmw_node->declare_parameter(parameter, descriptor, ignore_override, changes);
    if (!res) return res;

    dispatch_parameter_change(nb, changes);
    return res;
}

Result<void> Node::undeclare_parameter(std::string_view name) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    ParameterMutationGuard guard;
    if (auto g = guard.acquire(nb); !g) {
        return Result<void>::failure(std::move(g.error()));
    }
    dmw::ParameterChangeSet changes;
    auto res = nb->dmw_node->undeclare_parameter(std::string(name), changes);
    if (!res) return res;
    dispatch_parameter_change(nb, changes);
    return Result<void>::success();
}

Result<Parameter> Node::get_parameter(std::string_view name) const {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<Parameter>::failure(Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    return nb->dmw_node->get_parameter(std::string(name));
}

Result<std::vector<Parameter>> Node::get_parameters(const std::vector<std::string>& names) const {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<std::vector<Parameter>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    return nb->dmw_node->get_parameters(names);
}

Result<std::vector<ParameterDescriptor>> Node::describe_parameters(
    const std::vector<std::string>& names) const {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<std::vector<ParameterDescriptor>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    return nb->dmw_node->describe_parameters(names);
}

Result<dmw::ParameterListResult> Node::list_parameters(
    const std::vector<std::string>& prefixes, std::uint64_t depth) const {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<dmw::ParameterListResult>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    return nb->dmw_node->list_parameters(prefixes, depth);
}

Result<SetParameterResult> Node::set_parameters_atomically(
    const std::vector<Parameter>& parameters) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<SetParameterResult>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    ParameterMutationGuard guard;
    if (auto g = guard.acquire(nb); !g) {
        return Result<SetParameterResult>::failure(std::move(g.error()));
    }
    return set_parameters_atomically_guarded(nb, parameters);
}

Result<std::vector<SetParameterResult>> Node::set_parameters(
    const std::vector<Parameter>& parameters) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<std::vector<SetParameterResult>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    ParameterMutationGuard guard;
    if (auto g = guard.acquire(nb); !g) {
        return Result<std::vector<SetParameterResult>>::failure(std::move(g.error()));
    }
    std::vector<SetParameterResult> results;
    results.reserve(parameters.size());
    for (const auto& p : parameters) {
        auto r = set_parameters_atomically_guarded(nb, {p});
        if (!r) return Result<std::vector<SetParameterResult>>::failure(std::move(r.error()));
        results.push_back(std::move(r.value()));
    }
    return Result<std::vector<SetParameterResult>>::success(std::move(results));
}

Result<std::shared_ptr<ParameterCallbackHandle>> Node::add_on_set_parameters_callback(
    ParameterCallback callback) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed()) {
        return Result<std::shared_ptr<ParameterCallbackHandle>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    if (!callback) {
        return Result<std::shared_ptr<ParameterCallbackHandle>>::failure(
            Error(ErrorCode::InvalidArgument, "Parameter callback must not be empty"));
    }
    auto hb = std::make_shared<ParameterCallbackHandle::Backing>();
    hb->node = nb;
    hb->is_post = false;
    {
        std::lock_guard<std::mutex> lock(nb->mutex);
        hb->id = nb->next_cb_id++;
        nb->on_set_callbacks.push_back(NodeBacking::ParamCbEntry{hb->id, std::move(callback), {}});
    }
    auto handle = std::shared_ptr<ParameterCallbackHandle>(new ParameterCallbackHandle());
    handle->backing_ = std::move(hb);
    return Result<std::shared_ptr<ParameterCallbackHandle>>::success(std::move(handle));
}

Result<std::shared_ptr<ParameterCallbackHandle>> Node::add_post_set_parameters_callback(
    ParameterEventCallback callback) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed()) {
        return Result<std::shared_ptr<ParameterCallbackHandle>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    if (!callback) {
        return Result<std::shared_ptr<ParameterCallbackHandle>>::failure(
            Error(ErrorCode::InvalidArgument, "Parameter event callback must not be empty"));
    }
    auto hb = std::make_shared<ParameterCallbackHandle::Backing>();
    hb->node = nb;
    hb->is_post = true;
    {
        std::lock_guard<std::mutex> lock(nb->mutex);
        hb->id = nb->next_cb_id++;
        nb->post_set_callbacks.push_back(
            NodeBacking::ParamCbEntry{hb->id, {}, std::move(callback)});
    }
    auto handle = std::shared_ptr<ParameterCallbackHandle>(new ParameterCallbackHandle());
    handle->backing_ = std::move(hb);
    return Result<std::shared_ptr<ParameterCallbackHandle>>::success(std::move(handle));
}

Result<dmw::GraphSnapshot> Node::graph_snapshot() const {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->context || !nb->context->dmw_context) {
        return Result<dmw::GraphSnapshot>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    return nb->context->dmw_context->graph_snapshot();
}

Result<std::vector<std::pair<std::string, std::string>>>
Node::get_node_names_and_namespaces() const {
    auto snap = graph_snapshot();
    if (!snap) {
        return Result<std::vector<std::pair<std::string, std::string>>>::failure(
            std::move(snap.error()));
    }
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(snap.value().nodes.size());
    for (const auto& n : snap.value().nodes) {
        out.emplace_back(n.node_name, n.node_namespace);
    }
    return Result<std::vector<std::pair<std::string, std::string>>>::success(std::move(out));
}

Result<std::vector<dmw::TopicGraphInfo>> Node::get_topics() const {
    auto snap = graph_snapshot();
    if (!snap) return Result<std::vector<dmw::TopicGraphInfo>>::failure(std::move(snap.error()));
    return Result<std::vector<dmw::TopicGraphInfo>>::success(std::move(snap.value().topics));
}

Result<std::vector<dmw::ServiceGraphInfo>> Node::get_services() const {
    auto snap = graph_snapshot();
    if (!snap) return Result<std::vector<dmw::ServiceGraphInfo>>::failure(std::move(snap.error()));
    return Result<std::vector<dmw::ServiceGraphInfo>>::success(std::move(snap.value().services));
}

Result<std::vector<dmw::ActionGraphInfo>> Node::get_actions() const {
    auto snap = graph_snapshot();
    if (!snap) return Result<std::vector<dmw::ActionGraphInfo>>::failure(std::move(snap.error()));
    return Result<std::vector<dmw::ActionGraphInfo>>::success(std::move(snap.value().actions));
}

Result<std::size_t> Node::count_publishers(std::string_view topic) const {
    auto info = get_publishers_info_by_topic(topic);
    if (!info) return Result<std::size_t>::failure(std::move(info.error()));
    return Result<std::size_t>::success(info.value().size());
}

Result<std::size_t> Node::count_subscribers(std::string_view topic) const {
    auto info = get_subscriptions_info_by_topic(topic);
    if (!info) return Result<std::size_t>::failure(std::move(info.error()));
    return Result<std::size_t>::success(info.value().size());
}

Result<std::vector<dmw::TopicEndpointInfo>> Node::get_publishers_info_by_topic(
    std::string_view topic) const {
    auto snap = graph_snapshot();
    if (!snap) {
        return Result<std::vector<dmw::TopicEndpointInfo>>::failure(std::move(snap.error()));
    }
    std::vector<dmw::TopicEndpointInfo> out;
    for (const auto& t : snap.value().topics) {
        if (t.topic_name != topic) continue;
        for (const auto& ep : t.endpoints) {
            if (ep.kind == dmw::EndpointKind::Publisher) out.push_back(ep);
        }
    }
    return Result<std::vector<dmw::TopicEndpointInfo>>::success(std::move(out));
}

Result<std::vector<dmw::TopicEndpointInfo>> Node::get_subscriptions_info_by_topic(
    std::string_view topic) const {
    auto snap = graph_snapshot();
    if (!snap) {
        return Result<std::vector<dmw::TopicEndpointInfo>>::failure(std::move(snap.error()));
    }
    std::vector<dmw::TopicEndpointInfo> out;
    for (const auto& t : snap.value().topics) {
        if (t.topic_name != topic) continue;
        for (const auto& ep : t.endpoints) {
            if (ep.kind == dmw::EndpointKind::Subscriber) out.push_back(ep);
        }
    }
    return Result<std::vector<dmw::TopicEndpointInfo>>::success(std::move(out));
}

}  // namespace dclcpp
