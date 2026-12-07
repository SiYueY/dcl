#ifndef DCLPY_ACTION_IO_HPP_
#define DCLPY_ACTION_IO_HPP_

#include <pybind11/pybind11.h>
#include <cstring>

#include "action.hpp"
#include "native_io.hpp"
#include "response_storage.hpp"

namespace dclpy {

enum class ActionRequestKind { Goal, Cancel, Result };

class ActionRequestWork {
public:
  ActionRequestWork(NativeActionClient &client, const OwnedSample &sample,
                    ActionRequestKind kind, OperationDeadline deadline = OperationDeadline{})
      : lease_(client.backing()->work()), response_(make_response(client, kind)),
        sample_(sample.clone()), kind_(kind), deadline_(std::move(deadline)) {
    const auto &expected = kind == ActionRequestKind::Goal
                               ? client.type()->send_goal->request
                           : kind == ActionRequestKind::Cancel
                               ? client.type()->cancel_goal->request
                               : client.type()->get_result->request;
    if (sample.binding()->binding != expected->binding)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch,
                                         "Foreign Action request descriptor"));
  }
  void set_ticket(const std::shared_ptr<NativeIoDispatcher> &dispatcher,
                  std::size_t ticket) {
    std::lock_guard lock(mutex_);
    dispatcher_ = dispatcher;
    ticket_ = ticket;
  }
  void cancel() {
    cancel_requested_.store(true, std::memory_order_release);
    std::lock_guard lock(mutex_);
    if (const auto dispatcher = dispatcher_.lock(); dispatcher && ticket_)
      (void)dispatcher->cancel_queued(ticket_);
  }
  const std::shared_ptr<ResponseStorage>& response_storage() const noexcept { return response_; }
  bool send_started() const noexcept {
    return send_started_.load(std::memory_order_acquire);
  }
  void send(CompletionRecord &completion) {
    if (cancel_requested_.load(std::memory_order_acquire)) {
      completion.skipped = true;
      return;
    }
    deadline_.check_send();
    send_started_.store(true, std::memory_order_release);
    switch (kind_) {
    case ActionRequestKind::Goal:
      completion.request_id = unwrap(lease_->write_goal_request(sample_.get()));
      break;
    case ActionRequestKind::Cancel:
      completion.request_id =
          unwrap(lease_->write_cancel_request(sample_.get()));
      break;
    case ActionRequestKind::Result:
      completion.request_id =
          unwrap(lease_->write_result_request(sample_.get()));
      break;
    }
  }

private:
  static std::shared_ptr<ResponseStorage> make_response(NativeActionClient& client, ActionRequestKind kind) {
    const auto& type = kind == ActionRequestKind::Goal ? client.type()->send_goal->response :
                       kind == ActionRequestKind::Cancel ? client.type()->cancel_goal->response :
                                                          client.type()->get_result->response;
    return std::make_shared<ResponseStorage>(type->binding, type->budget, client.entity_id());
  }
  WorkLease<dmw::ActionClient> lease_;
  std::shared_ptr<ResponseStorage> response_;
  OwnedSample sample_;
  ActionRequestKind kind_;
  const OperationDeadline deadline_;
  std::atomic<bool> send_started_{false}, cancel_requested_{false};
  std::mutex mutex_;
  std::weak_ptr<NativeIoDispatcher> dispatcher_;
  std::size_t ticket_{0};
};

class ActionSendJob final : public NativeJob {
public:
  explicit ActionSendJob(std::shared_ptr<ActionRequestWork> work)
      : work_(std::move(work)) {}
  void run(CompletionRecord &record) override { work_->send(record); }

private:
  std::shared_ptr<ActionRequestWork> work_;
};

enum class ActionServerRequestKind { Goal, Cancel, Result };

class ActionResultPayload {
public:
  ActionResultPayload(NativeActionServer &server, pybind11::handle response)
      : backing_(server.backing()),
        sample_(OwnedSample::freeze_goal(server.type()->get_result->response, response,
                                        server.goal_storage_budget(), server.entity_id())) {}
  const OwnedSample &sample() const noexcept { return sample_; }
  bool belongs_to(const WorkLease<dmw::ActionServer>& lease) const noexcept {
    const auto backing = backing_.lock();
    return backing && lease.belongs_to(backing.get());
  }
private:
  std::weak_ptr<EntityBacking<dmw::ActionServer>> backing_;
  OwnedSample sample_;
};

class ActionServerDeliveryJob final : public NativeJob {
public:
  ActionServerDeliveryJob(WorkLease<dmw::ActionServer> lease,
                          std::shared_ptr<const ActionBindingHandle> type,
                          ActionServerRequestKind kind)
      : lease_(std::move(lease)), type_(std::move(type)), kind_(kind) {}

  void activate(WorkLease<dmw::ActionServer> lease) {
    if (lease_) throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::Busy, "Cancel job is still active"));
    lease_ = std::move(lease);
  }
  void set_prepaid(std::shared_ptr<const OwnedSampleBudget::Lease> value) noexcept { prepaid_ = std::move(value); }
  const std::shared_ptr<const OwnedSampleBudget::Lease>& prepaid() const noexcept { return prepaid_; }
  void retire_for_reuse() noexcept override {
    response_.reset();
    result_payload_.reset();
    accepted_goal_.reset();
    failure_.reset();
    request_id_ = {};
    discard_ = true;
    cleanup_pending_ = canceled_before_start_ = cancel_committed_ = protocol_fault_ = false;
    lease_.reset();
  }
  bool belongs_to(const EntityBacking<dmw::ActionServer> *backing) const noexcept {
    return lease_.belongs_to(backing);
  }
  std::shared_ptr<WorkPin> cleanup_pin() {
    return std::make_shared<TypedWorkPin<dmw::ActionServer>>(lease_.derive_cleanup());
  }
  void set_request(dmw::RequestId value) noexcept { request_id_ = value; }
  const dmw::RequestId &request_id() const noexcept { return request_id_; }
  void response(OwnedSample sample) {
    const auto &expected = kind_ == ActionServerRequestKind::Goal
                               ? type_->send_goal->response
                           : kind_ == ActionServerRequestKind::Cancel
                               ? type_->cancel_goal->response
                               : type_->get_result->response;
    if (sample.binding()->binding != expected->binding)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch,
                                         "Foreign Action response descriptor"));
    response_.emplace(std::move(sample));
    accepted_goal_.reset();
    discard_ = false;
  }
  void result_response(std::shared_ptr<const ActionResultPayload> payload) {
    if (kind_ != ActionServerRequestKind::Result || !payload ||
        !payload->belongs_to(lease_) ||
        payload->sample().binding()->binding != type_->get_result->response->binding)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch, "Foreign cached Action result"));
    result_payload_ = std::move(payload);
    response_.reset();
    discard_ = false;
  }
  void clear_result_response() noexcept {
    result_payload_.reset();
    discard_ = true;
  }
  void accept(OwnedSample sample, dmw::GoalInfo info, dmw::GoalAcceptMode mode) {
    if (kind_ != ActionServerRequestKind::Goal)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Only Goal requests may be accepted"));
    if (sample.binding()->binding != type_->send_goal->response->binding)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch,
                                         "Foreign Action Goal response descriptor"));
    response_.emplace(std::move(sample));
    accepted_goal_.emplace(std::move(info), mode);
    discard_ = false;
  }
  bool commit_cancel(const std::vector<dmw::GoalId> &ids) {
    if (kind_ != ActionServerRequestKind::Cancel || cancel_committed_ || !response_ready())
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Cancel response is not ready for commit"));
    auto committed = unwrap(lease_->commit_cancel_goals(ids));
    cancel_committed_ = true;
    protocol_fault_ = committed.size() != ids.size();
    return !protocol_fault_;
  }
  bool response_ready() const noexcept { return (response_.has_value() || result_payload_) && !accepted_goal_; }
  bool cancel_before_start() noexcept override {
    if (!accepted_goal_) return false;
    discard_ = canceled_before_start_ = true;
    return true;
  }
  void discard() noexcept { discard_ = true; }
  void run(CompletionRecord &record) override {
    cleanup_pending_ = false;
    if (protocol_fault_) {
      record.failed = true;
      record.error_code = dmw::ErrorCode::ProtocolFault;
      constexpr char message[] = "Cancel candidates changed at commit";
      std::memcpy(record.diagnostic, message, sizeof(message));
      return;
    }
    if (discard_) {
      record.skipped = canceled_before_start_;
      discard_request(record);
      if (failure_) record = *failure_;
      return;
    }
    if (!response_ && !result_payload_)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Action request has no response payload"));
    if (accepted_goal_) {
      unwrap(lease_->accept_goal(request_id_, accepted_goal_->first,
                                 accepted_goal_->second, response_->get()));
      return;
    }
    switch (kind_) {
    case ActionServerRequestKind::Goal:
      unwrap(lease_->write_goal_response(request_id_, response_->get()));
      break;
    case ActionServerRequestKind::Cancel:
      unwrap(lease_->write_cancel_response(request_id_, response_->get()));
      break;
    case ActionServerRequestKind::Result:
      unwrap(lease_->write_result_response(request_id_, result_payload_ ?
                                          result_payload_->sample().get() : response_->get()));
      break;
    }
  }
  unsigned max_attempts() const noexcept override { return 3; }
  bool retryable(const CompletionRecord &record) const noexcept override {
    return discard_ ? cleanup_pending_ :
        (record.error_code == dmw::ErrorCode::DDSError || record.error_code == dmw::ErrorCode::Busy);
  }
  bool cleanup_pending() const noexcept override { return cleanup_pending_; }
  void after_failed_delivery(CompletionRecord &record) override {
    if (!discard_) failure_ = record;
    discard_ = true;
    discard_request(record);
  }

private:
  void discard_request(CompletionRecord &record) {
    dmw::Result<void> result = [&] {
      switch (kind_) {
      case ActionServerRequestKind::Goal: return lease_->discard_goal_request(request_id_);
      case ActionServerRequestKind::Cancel: return lease_->discard_cancel_request(request_id_);
      case ActionServerRequestKind::Result: return lease_->discard_result_request(request_id_);
      }
      std::terminate();
    }();
    if (result || result.error().code() == dmw::ErrorCode::NotFound) return;
    cleanup_pending_ = result.error().code() == dmw::ErrorCode::Busy;
    record.cleanup_failed = !cleanup_pending_;
    unwrap(std::move(result));
  }
  WorkLease<dmw::ActionServer> lease_;
  std::shared_ptr<const ActionBindingHandle> type_;
  ActionServerRequestKind kind_;
  dmw::RequestId request_id_;
  std::optional<OwnedSample> response_;
  std::shared_ptr<const ActionResultPayload> result_payload_;
  std::optional<std::pair<dmw::GoalInfo, dmw::GoalAcceptMode>> accepted_goal_;
  std::optional<CompletionRecord> failure_;
  bool discard_{true}, cleanup_pending_{false}, canceled_before_start_{false};
  bool cancel_committed_{false}, protocol_fault_{false};
  std::shared_ptr<const OwnedSampleBudget::Lease> prepaid_;
};

class CancelResponseSlot {
public:
  CancelResponseSlot(std::shared_ptr<NativeIoDispatcher> dispatcher,
                     std::shared_ptr<CompletionPort> port, CompletionRecord record,
                     NativeActionServer &server)
      : dispatcher_(std::move(dispatcher)), backing_(server.backing()),
        owner_(std::make_shared<unsigned char>(0)) {
    auto admission = server.backing()->operation();
    if (record.entity_id != server.entity_id() ||
        server.type()->cancel_goal->response->budget != dispatcher_->sample_budget())
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch, "Foreign Cancel attachment Context"));
    job_ = std::make_shared<ActionServerDeliveryJob>(WorkLease<dmw::ActionServer>{},
                                                    server.type(), ActionServerRequestKind::Cancel);
    record.kind = NativeJobKind::CancelResponse;
    auto reservation = dispatcher_->reserve_cancel_slot(port, record, owner_, job_);
    token_ = reservation.token;
    job_->set_prepaid(std::move(reservation.payload));
  }
  ~CancelResponseSlot() noexcept {
    if (token_) dispatcher_->disown_cancel_slot(token_);
  }
  bool idle() const {
    std::lock_guard lock(mutex_);
    return !token_ || dispatcher_->cancel_slot_idle(token_);
  }
  void release() {
    std::lock_guard lock(mutex_);
    if (!token_) return;
    dispatcher_->release_cancel_slot(token_);
    token_ = 0;
    job_.reset();
    owner_.reset();
    backing_.reset();
    dispatcher_.reset();
  }
  std::pair<std::size_t, std::shared_ptr<ActionServerDeliveryJob>> borrow(
      NativeActionServer &server, CompletionRecord record) {
    std::lock_guard lock(mutex_);
    if (!token_) throw EntityClosed();
    if (backing_.lock() != server.backing())
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch, "Foreign Cancel attachment slot"));
    auto lease = server.backing()->work();
    const auto ticket = dispatcher_->activate_cancel_slot(token_, record);
    job_->activate(std::move(lease));
    return {ticket, job_};
  }
private:
  // The private bindings release the GIL; owner detach may inspect this slot
  // while another thread is entering a native take.
  mutable std::mutex mutex_;
  std::shared_ptr<NativeIoDispatcher> dispatcher_;
  std::weak_ptr<EntityBacking<dmw::ActionServer>> backing_;
  std::shared_ptr<void> owner_;
  std::shared_ptr<ActionServerDeliveryJob> job_;
  std::size_t token_{0};
};

class ActionServerRequestWork {
public:
  ActionServerRequestWork(std::shared_ptr<NativeIoDispatcher> dispatcher,
                          std::shared_ptr<CompletionPort> port,
                          CompletionRecord record, NativeActionServer &server,
                          ActionServerRequestKind kind, CancelResponseSlot *cancel_slot)
      : dispatcher_(std::move(dispatcher)), kind_(kind) {
    if (kind == ActionServerRequestKind::Cancel) {
      if (!cancel_slot)
        throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                           "Cancel take requires its dedicated attachment slot"));
      auto borrowed = cancel_slot->borrow(server, record);
      ticket_ = borrowed.first;
      job_ = std::move(borrowed.second);
      sample_budget_ = server.type()->cancel_goal->request->budget;
      return;
    }
    job_ = make_job(server, kind);
    sample_budget_ = server.type()->send_goal->request->budget;
    if (kind == ActionServerRequestKind::Goal)
      receive_ = GoalStorageBudget::reserve(server.goal_storage_budget(), server.entity_id(),
                                            sample_budget_->max_sample());
    record.kind = kind == ActionServerRequestKind::Goal ? NativeJobKind::GoalResponse : NativeJobKind::ResultResponse;
    ticket_ = dispatcher_->reserve(port, record, kind == ActionServerRequestKind::Goal);
    try { dispatcher_->install(ticket_, job_); }
    catch (...) { dispatcher_->abandon(ticket_); throw; }
  }
  ~ActionServerRequestWork() noexcept {
    try { finish_task(); } catch (...) {}
  }
  std::size_t ticket() const noexcept { return ticket_; }
  ActionServerRequestKind kind() const noexcept { return kind_; }
  bool was_taken() const noexcept { return accepted_; }
  void fixed_receive_bound(std::size_t bytes) {
    if (kind_ == ActionServerRequestKind::Goal) return;
    if (!bytes || bytes > sample_budget_->max_sample())
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted, "Fixed Action request exceeds sample limit"));
    fixed_receive_bound_ = bytes;
  }
  bool received_size(std::size_t bytes) {
    if (kind_ == ActionServerRequestKind::Goal) {
      if (bytes > receive_.bytes()) {
        receive_.owner()->record_drop();
        return false;
      }
      receive_.shrink(bytes);
    } else if (bytes > fixed_receive_bound_) {
      sample_budget_->record_drop();
      return false;
    }
    return true;
  }
  const dmw::RequestId &request_id() const {
    if (!accepted_ || !job_)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Action request has not been taken or is retired"));
    return job_->request_id();
  }
  void validate_take(NativeActionServer &server) {
    std::lock_guard lock(mutex_);
    if (accepted_ || submitted_ || !job_)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Action request work was already consumed"));
    if (!job_->belongs_to(server.backing().get()))
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch,
                                         "Action request work belongs to another server"));
  }
  std::shared_ptr<WorkPin> cleanup_pin() {
    std::lock_guard lock(mutex_);
    require_accepted();
    return job_->cleanup_pin();
  }
  void accepted(dmw::RequestId id) noexcept { job_->set_request(id); accepted_ = true; }
  void respond(OwnedSample sample) {
    std::lock_guard lock(mutex_);
    require_accepted();
    job_->response(std::move(sample));
    dispatcher_->enqueue_prepared(ticket_);
    submitted_ = true;
  }
  std::shared_ptr<const OwnedSampleBudget::Lease> prepaid() const {
    return job_ ? job_->prepaid() : nullptr;
  }
  void prepare_response(OwnedSample sample) {
    std::lock_guard lock(mutex_);
    require_accepted();
    job_->response(std::move(sample));
  }
  void commit_cancel_prepared(const std::vector<dmw::GoalId> &ids) {
    std::lock_guard lock(mutex_);
    require_accepted();
    if (!job_->commit_cancel(ids)) {
      // Publish the same already-reserved job as a durable fault; finish_task
      // must not turn this post-commit outcome into an ordinary discard.
      dispatcher_->enqueue_prepared(ticket_);
      submitted_ = true;
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ProtocolFault,
                                         "Cancel candidates changed at commit"));
    }
  }
  void send_prepared_response() {
    std::lock_guard lock(mutex_);
    require_accepted();
    if (!job_->response_ready())
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Action response was not prepared"));
    dispatcher_->enqueue_prepared(ticket_);
    submitted_ = true;
  }
  void respond_payload(std::shared_ptr<const ActionResultPayload> payload) {
    std::lock_guard lock(mutex_);
    require_accepted();
    if (kind_ != ActionServerRequestKind::Result)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Only GetResult accepts a ResultPayload"));
    job_->result_response(std::move(payload));
    dispatcher_->enqueue_prepared(ticket_);
    submitted_ = true;
  }
  void prepare_result_payload(std::shared_ptr<const ActionResultPayload> payload) {
    std::lock_guard lock(mutex_);
    require_accepted();
    job_->result_response(std::move(payload));
  }
  void clear_prepared_result() {
    std::lock_guard lock(mutex_);
    require_accepted();
    job_->clear_result_response();
  }
  void accept(OwnedSample sample, dmw::GoalInfo info, dmw::GoalAcceptMode mode) {
    std::lock_guard lock(mutex_);
    require_accepted();
    job_->accept(std::move(sample), std::move(info), mode);
    dispatcher_->enqueue_prepared(ticket_);
    submitted_ = true;
  }
  void discard() {
    std::lock_guard lock(mutex_);
    submit_discard();
  }
  void finish_task() {
    std::shared_ptr<ActionServerDeliveryJob> retired;
    {
      std::lock_guard lock(mutex_);
      if (!job_) return;
      if (!accepted_) dispatcher_->abandon(ticket_);
      else submit_discard();
      retired = std::move(job_);
    }
    retired.reset();
    dispatcher_->wake_routes();
  }

private:
  static std::shared_ptr<ActionServerDeliveryJob> make_job(NativeActionServer& server,
                                                         ActionServerRequestKind kind) {
    auto lease = server.backing()->work();
    return std::make_shared<ActionServerDeliveryJob>(std::move(lease), server.type(), kind);
  }
  void require_accepted() const {
    if (submitted_ || !accepted_)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Action request is not awaiting a response"));
  }
  void submit_discard() {
    if (submitted_) return;
    if (!accepted_)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                         "Action request has not been taken"));
    job_->discard();
    dispatcher_->enqueue_prepared(ticket_);
    submitted_ = true;
  }
  std::shared_ptr<NativeIoDispatcher> dispatcher_;
  ActionServerRequestKind kind_;
  std::shared_ptr<ActionServerDeliveryJob> job_;
  std::shared_ptr<OwnedSampleBudget> sample_budget_;
  GoalStorageBudget::Lease receive_;
  std::size_t fixed_receive_bound_{0};
  std::size_t ticket_{0};
  std::mutex mutex_;
  bool accepted_{false}, submitted_{false};
};

// One Goal's retained request accounting and terminal transfer storage. The
// scratch vector is allocated/billed before accept, never after the FSM commit.
class ActionGoalStorage {
public:
  ActionGoalStorage(NativeActionServer &server, pybind11::handle goal,
                    dmw::GoalId id, std::size_t capacity)
      : backing_(server.backing()), id_(std::move(id)) {
    const auto sample = OwnedSample::measure_python(server.type()->goal, goal);
    if (!capacity || capacity > (std::numeric_limits<std::size_t>::max() - sizeof(*this)) /
                                   sizeof(std::shared_ptr<ActionServerRequestWork>))
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidArgument, "Goal scratch size overflow"));
    const auto fixed = sizeof(*this) + capacity * sizeof(std::shared_ptr<ActionServerRequestWork>);
    if (sample > server.type()->goal->budget->max_sample() ||
        sample > std::numeric_limits<std::size_t>::max() - fixed)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted, "Goal record size exceeds limit"));
    bytes_ = fixed + sample;
    lease_ = GoalStorageBudget::reserve(server.goal_storage_budget(), server.entity_id(), bytes_);
    deliveries_.reserve(capacity);
  }

  void prepare(std::shared_ptr<const ActionResultPayload> payload,
               const pybind11::list& deliveries) {
    if (committed_ || fault_)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState, "Goal terminal already committed"));
    if (deliveries.size() > deliveries_.capacity())
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted, "Goal delivery scratch exhausted"));
    deliveries_.clear();
    payload_ = std::move(payload);
    try {
      for (std::size_t index = 0; index < deliveries.size(); ++index) {
        // Read existing list holders into the admission-time vector; pybind's
        // STL conversion would allocate a second unreserved native vector.
        auto work = deliveries[index].cast<std::shared_ptr<ActionServerRequestWork>>();
        if (!work)
          throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidArgument, "Missing pending Result work"));
        work->prepare_result_payload(payload_);
        deliveries_.push_back(work);
      }
    } catch (...) {
      rollback();
      throw;
    }
  }

  void commit(NativeActionServer &server, const std::shared_ptr<WorkPin>& pin, dmw::GoalEvent event) {
    if (!payload_ || committed_ || fault_ || backing_.lock() != server.backing())
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState, "Goal terminal was not prepared"));
    auto operation = pin ? OperationLease<dmw::ActionServer>{} : server.backing()->operation();
    auto cleanup = pin ? server.cleanup_work(pin) : WorkLease<dmw::ActionServer>{};
    auto& native = pin ? *cleanup.get() : *operation.get();
    state_ = unwrap(native.update_goal_state(id_, event)).current;
    committed_ = true;
    try {
      // DMW swaps its already-owned vector. No Python list/RequestId wrappers
      // or new response owners are constructed after the terminal transition.
      const auto requests = unwrap(native.take_pending_result_requests(id_));
      if (requests.size() != deliveries_.size())
        throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ProtocolFault, "Pending Result owners changed at terminal"));
      for (const auto& request : requests) {
        std::size_t matches = 0;
        for (const auto& work : deliveries_) if (work->request_id() == request) ++matches;
        if (matches != 1)
          throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ProtocolFault, "Pending Result identity changed at terminal"));
      }
      for (const auto& work : deliveries_) work->send_prepared_response();
    } catch (...) {
      fault_ = true;  // Keep payload/work/quota until an existing owner proves cleanup.
      throw;
    }
  }

  bool committed() const noexcept { return committed_; }
  std::size_t bytes() const noexcept { return bytes_; }
  dmw::GoalState state() const noexcept { return state_; }
  void rollback() {
    if (committed_ || fault_)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ProtocolFault, "Committed Goal storage cannot roll back"));
    for (const auto& work : deliveries_) work->clear_prepared_result();
    finish();
  }
  void finish() {
    if (fault_)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ProtocolFault, "Faulted terminal storage must retain its owners"));
    deliveries_.clear();
    payload_.reset();
  }
private:
  std::weak_ptr<EntityBacking<dmw::ActionServer>> backing_;
  dmw::GoalId id_;
  GoalStorageBudget::Lease lease_;
  std::vector<std::shared_ptr<ActionServerRequestWork>> deliveries_;
  std::shared_ptr<const ActionResultPayload> payload_;
  dmw::GoalState state_{dmw::GoalState::Unknown};
  bool committed_{false}, fault_{false};
  std::size_t bytes_{0};
};

class ActionPublishJob final : public NativeJob {
public:
  ActionPublishJob(WorkLease<dmw::ActionServer> lease,
                   std::shared_ptr<const MessageBindingHandle> type,
                   OwnedSample sample, bool feedback)
      : lease_(std::move(lease)), type_(std::move(type)), sample_(std::move(sample)),
        feedback_(feedback) {
    if (sample_.binding()->binding != type_->binding)
      throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch,
                                         "Foreign Action publication descriptor"));
  }
  void run(CompletionRecord &) override {
    if (feedback_) unwrap(lease_->write_feedback(sample_.get()));
    else unwrap(lease_->write_status(sample_.get()));
  }
  unsigned max_attempts() const noexcept override { return 3; }
  bool retryable(const CompletionRecord &record) const noexcept override {
    return record.error_code == dmw::ErrorCode::DDSError ||
           record.error_code == dmw::ErrorCode::Busy;
  }
private:
  WorkLease<dmw::ActionServer> lease_;
  std::shared_ptr<const MessageBindingHandle> type_;
  OwnedSample sample_;
  bool feedback_;
};

} // namespace dclpy

#endif // DCLPY_ACTION_IO_HPP_
