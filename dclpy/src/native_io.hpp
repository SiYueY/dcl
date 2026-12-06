#ifndef DCLPY_NATIVE_IO_HPP_
#define DCLPY_NATIVE_IO_HPP_

#include <array>
#include <condition_variable>
#include <deque>
#include <thread>
#include <unordered_map>
#include <vector>

#include "topic.hpp"
#include "wait_set.hpp"

namespace dclpy {

// A single native steady deadline is captured at public operation entry,
// before snapshots/admission. Copies preserve it across both language layers.
class OperationDeadline {
public:
    explicit OperationDeadline(std::optional<double> timeout = std::nullopt)
        : value_(deadline_from_timeout(timeout)) {}
    bool expired() const noexcept {
        return value_ && std::chrono::steady_clock::now() >= *value_;
    }
    std::optional<double> remaining() const noexcept {
        if (!value_) return std::nullopt;
        return std::max(0.0, std::chrono::duration<double>(
            *value_ - std::chrono::steady_clock::now()).count());
    }
    void check_send() const {
        if (expired()) throw MiddlewareFailure(dmw::Error(
            dmw::ErrorCode::Timeout, "Operation deadline expired before native send"));
    }
private:
    Deadline value_;
};

enum class NativeJobKind {
  Publish,
  ServiceRequest,
  ServiceResponse,
  DiscardRequest,
  GoalRequest,
  CancelRequest,
  ResultRequest,
  GoalResponse,
  CancelResponse,
  ResultResponse,
  Feedback,
  Status
};

struct CompletionRecord {
  std::uint64_t executor_id{0};
  std::uint64_t attachment_generation{0};
  std::uint64_t operation_id{0};
  std::uint64_t entity_id{0};
  NativeJobKind kind{NativeJobKind::Publish};
  bool failed{false};
  bool skipped{false};
  bool cleanup_failed{false};
  dmw::ErrorCode error_code{dmw::ErrorCode::DDSError};
  char diagnostic[256]{};
  std::optional<dmw::RequestId> request_id;
};

// Jobs own only C++ values and leases. Their completion storage is reserved in
// the admission slot before a reader can consume inbound protocol work.
class NativeJob {
public:
  virtual ~NativeJob() = default;
  void retain_operation(std::shared_ptr<OperationBudget::Lease> operation) noexcept {
    operation_ = std::move(operation);
  }
  virtual void run(CompletionRecord &) = 0;
  virtual void retire_for_reuse() noexcept {}
  // Called only while the dispatcher owns a queued/not-running job. Protocol
  // work keeps its ticket and performs RequestId cleanup on the worker.
  virtual bool cancel_before_start() noexcept { return false; }
  virtual unsigned max_attempts() const noexcept { return 1; }
  virtual bool retryable(const CompletionRecord &) const noexcept {
    return false;
  }
  virtual bool cleanup_pending() const noexcept { return false; }
  virtual void after_failed_delivery(CompletionRecord &) {}
private:
  // Base members retire after all derived payloads and WorkLeases.
  std::shared_ptr<OperationBudget::Lease> operation_;
};

class PublishJob final : public NativeJob {
public:
  PublishJob(WorkLease<dmw::Publisher> lease, OwnedSample sample)
      : lease_(std::move(lease)), sample_(std::move(sample)) {}
  void run(CompletionRecord &) override {
    unwrap(lease_->write(sample_.get()));
  }

private:
  WorkLease<dmw::Publisher> lease_;
  OwnedSample sample_;
};

class CompletionPort {
public:
  CompletionPort(std::uint64_t id, WorkLease<dmw::GuardCondition> wake, std::size_t capacity)
      : id_(id), wake_(std::move(wake)), completions_(capacity) {}
  std::uint64_t id() const noexcept { return id_; }
  void notify() noexcept;

private:
  friend class NativeIoDispatcher;
  const std::uint64_t id_;
  WorkLease<dmw::GuardCondition> wake_;
  std::mutex mutex_;
  std::vector<std::size_t> completions_;
  std::size_t head_{0}, count_{0};
  std::size_t outstanding_{0}; // Protected by dispatcher admission mutex.
  bool accepting_{true};
};

class NativeIoDispatcher {
public:
  void connect_budget_wake();
  explicit NativeIoDispatcher(std::shared_ptr<NativeContext>, std::size_t total = 256,
                              std::size_t control = 32, std::size_t cancel = 8);
  ~NativeIoDispatcher() noexcept;
  NativeIoDispatcher(const NativeIoDispatcher &) = delete;
  NativeIoDispatcher &operator=(const NativeIoDispatcher &) = delete;

  std::shared_ptr<CompletionPort>
  open_route(const std::shared_ptr<NativeWaitSet> &);
  void stop_route(const std::shared_ptr<CompletionPort> &);
  void retire_route(const std::shared_ptr<CompletionPort> &);
  std::size_t reserve(const std::shared_ptr<CompletionPort> &, CompletionRecord,
                      bool control);
  struct CancelReservation {
    std::size_t token;
    std::shared_ptr<const OwnedSampleBudget::Lease> payload;
  };
  CancelReservation reserve_cancel_slot(const std::shared_ptr<CompletionPort>&, CompletionRecord,
                                       const std::shared_ptr<void>&, std::shared_ptr<NativeJob>);
  std::size_t activate_cancel_slot(std::size_t, CompletionRecord);
  bool cancel_slot_idle(std::size_t);
  void release_cancel_slot(std::size_t);
  void disown_cancel_slot(std::size_t) noexcept;
  bool available(const std::shared_ptr<CompletionPort>&, CompletionRecord, bool);
  void install(std::size_t, std::shared_ptr<NativeJob>);
  void enqueue_prepared(std::size_t);
  void enqueue(std::size_t, std::shared_ptr<NativeJob>);
  bool cancel_queued(std::size_t);
  bool cancel_protocol(std::size_t);
  void abandon(std::size_t);
  std::optional<std::pair<std::size_t, CompletionRecord>>
  peek(const std::shared_ptr<CompletionPort> &);
  void acknowledge(const std::shared_ptr<CompletionPort> &, std::size_t);
  std::size_t outstanding(const std::shared_ptr<CompletionPort> &);
  void shutdown();
  std::array<std::size_t, 4> snapshot();
  const std::shared_ptr<OwnedSampleBudget>& sample_budget() const noexcept { return context_->sample_budget(); }
  std::shared_ptr<OperationBudget::Lease> operation_reservation(std::size_t ticket);
  void wake_routes();

private:
  struct ResourceWakeState {
    explicit ResourceWakeState(NativeIoDispatcher* value) : owner(value) {}
    void notify() noexcept;
    void disconnect() noexcept;
    std::mutex mutex;
    NativeIoDispatcher* owner;
  };
  std::shared_ptr<ResourceWakeState> resource_wake_;
  enum class SlotState {
    Free,
    PinnedIdle,
    PinnedRetiring,
    Reserved,
    Queued,
    Running,
    RetryWaiting,
    Completed
  };
  struct Slot {
    std::size_t ticket{0};
    SlotState state{SlotState::Free};
    bool control{false};
    bool cancel{false};
    bool priority{false};
    unsigned retries{0};
    std::chrono::steady_clock::time_point retry_due;
    std::size_t next{0};
    CompletionRecord completion;
    std::shared_ptr<CompletionPort> port;
    std::shared_ptr<NativeJob> job;
    std::shared_ptr<OperationBudget::Lease> operation;
    std::size_t reservation{0};
    std::weak_ptr<void> reservation_owner;
    std::shared_ptr<NativeJob> cached_job;
  };
  struct Queue {
    std::size_t head, tail;
  };
  void push(Queue &, std::size_t) noexcept;
  std::size_t pop(Queue &) noexcept;
  void worker() noexcept;
  std::size_t locate(std::size_t);
  void validate_route(const std::shared_ptr<CompletionPort> &);
  std::shared_ptr<NativeJob> release_slot(std::size_t);
  void retire_job(std::size_t, std::shared_ptr<NativeJob>, bool);
  std::size_t locate_reservation(std::size_t);
  std::shared_ptr<NativeContext> context_;
  std::mutex shutdown_mutex_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<Slot> slots_;
  const std::size_t control_reserve_, cancel_reserve_;
  Queue control_queue_, user_queue_;
  std::unordered_map<std::uint64_t, std::shared_ptr<CompletionPort>> routes_;
  std::size_t used_{0}, ordinary_used_{0}, cancel_used_{0}, cancel_reservations_{0};
  std::size_t high_watermark_{0}, rejects_{0};
  std::size_t next_ticket_{1};
  std::uint64_t next_owner_{1};
  bool stopping_{false};
  std::thread worker_;
};

} // namespace dclpy
#endif // DCLPY_NATIVE_IO_HPP_
