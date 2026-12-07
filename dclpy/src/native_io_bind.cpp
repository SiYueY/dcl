#include "action_io.hpp"
#include "module.hpp"
#include "native_io.hpp"
#include "service_io.hpp"
#include <pybind11/stl.h>
namespace py = pybind11;

namespace dclpy {
void bind_native_io(py::module_ &module) {
  py::class_<ResponseStorage::Loan, std::shared_ptr<ResponseStorage::Loan>>(module, "_ResponseLoan");
  py::class_<ResponseStorage, std::shared_ptr<ResponseStorage>>(module, "_ResponseStorage")
      .def("try_loan", &ResponseStorage::try_loan, py::call_guard<py::gil_scoped_release>());
  py::class_<OperationDeadline>(module, "_OperationDeadline")
      .def(py::init<std::optional<double>>(), py::arg("timeout") = py::none())
      .def("expired", &OperationDeadline::expired)
      .def("remaining", &OperationDeadline::remaining);
  py::enum_<NativeJobKind>(module, "_JobKind")
      .value("PUBLISH", NativeJobKind::Publish)
      .value("SERVICE_REQUEST", NativeJobKind::ServiceRequest)
      .value("SERVICE_RESPONSE", NativeJobKind::ServiceResponse)
      .value("DISCARD_REQUEST", NativeJobKind::DiscardRequest)
      .value("GOAL_REQUEST", NativeJobKind::GoalRequest)
      .value("CANCEL_REQUEST", NativeJobKind::CancelRequest)
      .value("RESULT_REQUEST", NativeJobKind::ResultRequest)
      .value("GOAL_RESPONSE", NativeJobKind::GoalResponse)
      .value("CANCEL_RESPONSE", NativeJobKind::CancelResponse)
      .value("RESULT_RESPONSE", NativeJobKind::ResultResponse)
      .value("FEEDBACK", NativeJobKind::Feedback)
      .value("STATUS", NativeJobKind::Status);
  py::class_<CompletionRecord>(module, "_Completion")
      .def(py::init<>())
      .def_readwrite("attachment_generation",
                     &CompletionRecord::attachment_generation)
      .def_readwrite("operation_id", &CompletionRecord::operation_id)
      .def_readwrite("entity_id", &CompletionRecord::entity_id)
      .def_readwrite("kind", &CompletionRecord::kind)
      .def_readonly("cleanup_failed", &CompletionRecord::cleanup_failed)
      .def_readonly("skipped", &CompletionRecord::skipped)
      .def_readonly("request_id", &CompletionRecord::request_id)
      .def_readonly("executor_id", &CompletionRecord::executor_id)
      .def("check", [](const CompletionRecord &self) {
        if (self.failed)
          throw MiddlewareFailure(dmw::Error(self.error_code, self.diagnostic));
      });
  py::class_<ServiceRequestWork, std::shared_ptr<ServiceRequestWork>>(
      module, "_ServiceRequestWork")
      .def(py::init<std::shared_ptr<NativeIoDispatcher>,
                    std::shared_ptr<CompletionPort>, CompletionRecord,
                    NativeService &>(),
           py::call_guard<py::gil_scoped_release>())
      .def_property_readonly("ticket", &ServiceRequestWork::ticket)
      .def("respond", &ServiceRequestWork::respond,
           py::call_guard<py::gil_scoped_release>())
      .def("discard", &ServiceRequestWork::discard,
           py::call_guard<py::gil_scoped_release>())
      .def("release", &ServiceRequestWork::finish_task,
           py::call_guard<py::gil_scoped_release>())
      .def("receive",
           [](ServiceRequestWork &work, NativeService &service,
              const std::shared_ptr<DispatchPin> &pin) -> py::object {
             work.validate_take(service);
             auto typed =
                 std::dynamic_pointer_cast<TypedDispatchPin<dmw::Server>>(pin);
             if (!typed || !typed->lease.belongs_to(service.backing().get()))
               throw MiddlewareFailure(
                   dmw::Error(dmw::ErrorCode::TypeMismatch,
                              "Foreign service dispatch pin"));
             if (!typed->lease)
               throw EntityClosed();
             const auto *binding = service.type()->request->binding;
             auto *instance = binding->create_instance();
             if (!instance)
               throw py::error_already_set();
             auto object = py::reinterpret_steal<py::object>(instance);
             auto *sample = binding->sample_ptr(object.ptr());
             if (!sample) {
               if (PyErr_Occurred())
                 throw py::error_already_set();
               throw py::type_error("Invalid private request instance");
             }
             dmw::RequestId request_id;
             if (!unwrap(typed->lease->read_request(sample, request_id)))
               return py::none();
             work.accepted(request_id);
             if (!work.received_size(OwnedSample::measure_python(service.type()->request, object)))
               return py::none();  // The same accepted work sends explicit discard.
             return object;
           });
  py::class_<ClientRequestWork, std::shared_ptr<ClientRequestWork>>(
      module, "_ClientRequestWork")
      .def(py::init<NativeClient &, const OwnedSample &, OperationDeadline>(),
           py::arg("client"), py::arg("sample"), py::arg("deadline") = OperationDeadline{},
           py::call_guard<py::gil_scoped_release>())
      .def("cancel", &ClientRequestWork::cancel,
           py::call_guard<py::gil_scoped_release>())
      .def_property_readonly("send_started", &ClientRequestWork::send_started)
      .def_property_readonly("response_storage", &ClientRequestWork::response_storage);
  py::enum_<ActionRequestKind>(module, "_ActionRequestKind")
      .value("GOAL", ActionRequestKind::Goal)
      .value("CANCEL", ActionRequestKind::Cancel)
      .value("RESULT", ActionRequestKind::Result);
  py::enum_<ActionServerRequestKind>(module, "_ActionServerRequestKind")
      .value("GOAL", ActionServerRequestKind::Goal)
      .value("CANCEL", ActionServerRequestKind::Cancel)
      .value("RESULT", ActionServerRequestKind::Result);
  py::class_<ActionResultPayload, std::shared_ptr<ActionResultPayload>>(
      module, "_ActionResultPayload")
      .def(py::init([](NativeActionServer &server, py::handle response) {
        return std::make_shared<ActionResultPayload>(server, response);
      }));
  py::class_<ActionGoalStorage>(module, "_ActionGoalStorage")
      .def(py::init<NativeActionServer &, py::handle, dmw::GoalId, std::size_t>())
      .def("prepare", &ActionGoalStorage::prepare)
      .def("commit", &ActionGoalStorage::commit, py::call_guard<py::gil_scoped_release>())
      .def_property_readonly("committed", &ActionGoalStorage::committed)
      .def_property_readonly("bytes", &ActionGoalStorage::bytes)
      .def_property_readonly("state", &ActionGoalStorage::state)
      .def("rollback", &ActionGoalStorage::rollback, py::call_guard<py::gil_scoped_release>())
      .def("finish", &ActionGoalStorage::finish, py::call_guard<py::gil_scoped_release>());
  py::class_<CancelResponseSlot>(module, "_CancelResponseSlot")
      .def(py::init<std::shared_ptr<NativeIoDispatcher>, std::shared_ptr<CompletionPort>,
                    CompletionRecord, NativeActionServer &>(), py::call_guard<py::gil_scoped_release>())
      .def_property_readonly("idle", &CancelResponseSlot::idle, py::call_guard<py::gil_scoped_release>())
      .def("release", &CancelResponseSlot::release, py::call_guard<py::gil_scoped_release>());
  py::class_<ActionServerRequestWork, std::shared_ptr<ActionServerRequestWork>>(
      module, "_ActionServerRequestWork")
      .def(py::init<std::shared_ptr<NativeIoDispatcher>, std::shared_ptr<CompletionPort>,
                    CompletionRecord, NativeActionServer &, ActionServerRequestKind, CancelResponseSlot *>(),
           py::call_guard<py::gil_scoped_release>())
      .def("cleanup_pin", &ActionServerRequestWork::cleanup_pin,
           py::call_guard<py::gil_scoped_release>())
      .def_property_readonly("ticket", &ActionServerRequestWork::ticket)
      .def_property_readonly("was_taken", &ActionServerRequestWork::was_taken)
      .def_property_readonly("request_id", &ActionServerRequestWork::request_id,
                             py::return_value_policy::copy)
      .def("receive", [](ActionServerRequestWork &work, NativeActionServer &server,
                          const std::shared_ptr<DispatchPin> &pin) -> py::object {
        work.validate_take(server);
        auto typed = std::dynamic_pointer_cast<TypedDispatchPin<dmw::ActionServer>>(pin);
        if (!typed || !typed->lease.belongs_to(server.backing().get()))
          throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch,
                                             "Foreign ActionServer dispatch pin"));
        if (!typed->lease) throw EntityClosed();
        const auto type = work.kind() == ActionServerRequestKind::Goal
                                  ? server.type()->send_goal->request
                              : work.kind() == ActionServerRequestKind::Cancel
                                  ? server.type()->cancel_goal->request
                                  : server.type()->get_result->request;
        const auto* binding = type->binding;
        auto *instance = binding->create_instance();
        if (!instance) throw py::error_already_set();
        auto object = py::reinterpret_steal<py::object>(instance);
        // Cancel/GetResult contain only fixed canonical UUID/time fields.
        // Their preallocated exclusive slot/ticket provides bounded admission
        // without competing for ordinary bytes needed by other sub-channels.
        if (work.kind() != ActionServerRequestKind::Goal)
          work.fixed_receive_bound(OwnedSample::measure_python(type, object));
        auto *sample = binding->sample_ptr(object.ptr());
        if (!sample) {
          if (PyErr_Occurred()) throw py::error_already_set();
          throw py::type_error("Action provider created an invalid request instance");
        }
        dmw::RequestId request_id;
        const auto taken = work.kind() == ActionServerRequestKind::Goal
                               ? typed->lease->read_goal_request(sample, request_id)
                           : work.kind() == ActionServerRequestKind::Cancel
                               ? typed->lease->read_cancel_request(sample, request_id)
                               : typed->lease->read_result_request(sample, request_id);
        if (!unwrap(taken)) return py::none();
        work.accepted(request_id);
        if (!work.received_size(OwnedSample::measure_python(type, object))) return py::none();
        return object;
      })
      .def("respond", [](ActionServerRequestWork &work, NativeActionServer &server,
                          py::handle response) {
        const auto type = work.kind() == ActionServerRequestKind::Goal
                              ? server.type()->send_goal->response
                          : work.kind() == ActionServerRequestKind::Cancel
                              ? server.type()->cancel_goal->response
                              : server.type()->get_result->response;
        const auto kind = work.kind() == ActionServerRequestKind::Goal ? PayloadClass::GoalControl :
                          work.kind() == ActionServerRequestKind::Cancel ? PayloadClass::CancelControl :
                                                                          PayloadClass::Ordinary;
        work.respond(OwnedSample::freeze(type, response, kind, work.prepaid()));
      })
      .def("prepare_response", [](ActionServerRequestWork &work, NativeActionServer &server,
                                   py::handle response) {
        if (work.kind() != ActionServerRequestKind::Cancel)
          throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                             "Only Cancel response uses explicit preparation"));
        work.prepare_response(OwnedSample::freeze(server.type()->cancel_goal->response, response,
                                                  PayloadClass::CancelControl, work.prepaid()));
      })
      .def("commit_cancel_prepared", &ActionServerRequestWork::commit_cancel_prepared,
           py::call_guard<py::gil_scoped_release>())
      .def("send_prepared_response", &ActionServerRequestWork::send_prepared_response,
           py::call_guard<py::gil_scoped_release>())
      .def("respond_payload", &ActionServerRequestWork::respond_payload)
      .def("accept", [](ActionServerRequestWork &work, NativeActionServer &server,
                         py::handle response, const dmw::GoalInfo &info, bool execute) {
        work.accept(OwnedSample::freeze(server.type()->send_goal->response, response, PayloadClass::GoalControl), info,
                    execute ? dmw::GoalAcceptMode::Execute : dmw::GoalAcceptMode::Defer);
      })
      .def("discard", &ActionServerRequestWork::discard,
           py::call_guard<py::gil_scoped_release>())
      .def("release", &ActionServerRequestWork::finish_task,
           py::call_guard<py::gil_scoped_release>());
  py::class_<ActionRequestWork, std::shared_ptr<ActionRequestWork>>(
      module, "_ActionRequestWork")
      .def(py::init<NativeActionClient &, const OwnedSample &,
                    ActionRequestKind, OperationDeadline>(),
           py::arg("client"), py::arg("sample"), py::arg("kind"),
           py::arg("deadline") = OperationDeadline{},
           py::call_guard<py::gil_scoped_release>())
      .def("cancel", &ActionRequestWork::cancel,
           py::call_guard<py::gil_scoped_release>())
      .def_property_readonly("send_started", &ActionRequestWork::send_started)
      .def_property_readonly("response_storage", &ActionRequestWork::response_storage);
  py::class_<CompletionPort, std::shared_ptr<CompletionPort>>(module,
                                                              "_CompletionPort")
      .def_property_readonly("executor_id", &CompletionPort::id);
  py::class_<NativeIoDispatcher, std::shared_ptr<NativeIoDispatcher>>(
      module, "_NativeIoDispatcher")
      .def(py::init([](std::shared_ptr<NativeContext> context, std::size_t total,
                       std::size_t control, std::size_t cancel) {
        auto dispatcher = std::make_shared<NativeIoDispatcher>(context, total, control, cancel);
        dispatcher->connect_budget_wake();
        return dispatcher;
      }),
           py::arg("context"), py::arg("total") = 256, py::arg("control") = 32, py::arg("cancel") = 8,
           py::call_guard<py::gil_scoped_release>())
      .def("operation_reservation", &NativeIoDispatcher::operation_reservation,
           py::call_guard<py::gil_scoped_release>())
      .def("wake_routes", &NativeIoDispatcher::wake_routes,
           py::call_guard<py::gil_scoped_release>())
      .def("available", &NativeIoDispatcher::available,
           py::call_guard<py::gil_scoped_release>())
      .def("service_receive_available", [](NativeIoDispatcher& self,
            const std::shared_ptr<CompletionPort>& port, CompletionRecord record, NativeService& service) {
        auto admission = service.backing()->operation();
        record.kind = NativeJobKind::ServiceResponse;
        return self.available(port, record, false) &&
               service.type()->request->budget->available(service.type()->request->budget->max_sample());
      }, py::call_guard<py::gil_scoped_release>())
      .def("action_receive_available", [](NativeIoDispatcher& self,
            const std::shared_ptr<CompletionPort>& port, CompletionRecord record, NativeActionServer& server) {
        auto admission = server.backing()->operation();
        const bool goal = record.kind == NativeJobKind::GoalResponse;
        if (!goal && record.kind != NativeJobKind::ResultResponse)
          throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidArgument, "Invalid Action receive channel"));
        return self.available(port, record, goal) && (!goal || server.goal_storage_budget()->available(
            server.entity_id(), server.type()->send_goal->request->budget->max_sample()));
      }, py::call_guard<py::gil_scoped_release>())
      .def("snapshot", &NativeIoDispatcher::snapshot,
           py::call_guard<py::gil_scoped_release>())
      .def("open_route", &NativeIoDispatcher::open_route,
           py::call_guard<py::gil_scoped_release>())
      .def("cancel_protocol", &NativeIoDispatcher::cancel_protocol,
           py::call_guard<py::gil_scoped_release>())
      .def("stop_route", &NativeIoDispatcher::stop_route,
           py::call_guard<py::gil_scoped_release>())
      .def("retire_route", &NativeIoDispatcher::retire_route,
           py::call_guard<py::gil_scoped_release>())
      .def("outstanding", &NativeIoDispatcher::outstanding,
           py::call_guard<py::gil_scoped_release>())
      .def("peek", &NativeIoDispatcher::peek,
           py::call_guard<py::gil_scoped_release>())
      .def("acknowledge", &NativeIoDispatcher::acknowledge,
           py::call_guard<py::gil_scoped_release>())
      .def("reserve", &NativeIoDispatcher::reserve,
           py::call_guard<py::gil_scoped_release>())
      .def("abandon", &NativeIoDispatcher::abandon,
           py::call_guard<py::gil_scoped_release>())
      .def("shutdown", &NativeIoDispatcher::shutdown,
           py::call_guard<py::gil_scoped_release>())
      .def(
          "send_request",
          [](std::shared_ptr<NativeIoDispatcher> self,
             const std::shared_ptr<CompletionPort> &port,
             CompletionRecord record,
             const std::shared_ptr<ClientRequestWork> &work) {
            record.kind = NativeJobKind::ServiceRequest;
            const auto ticket = self->reserve(port, record, false);
            try {
              auto job = std::make_unique<ServiceSendJob>(work);
              work->set_ticket(self, ticket);
              self->enqueue(ticket, std::move(job));
            } catch (...) {
              self->abandon(ticket);
              throw;
            }
            return ticket;
          },
          py::call_guard<py::gil_scoped_release>())
      .def(
          "send_action_request",
          [](std::shared_ptr<NativeIoDispatcher> self,
             const std::shared_ptr<CompletionPort> &port,
             CompletionRecord record,
             const std::shared_ptr<ActionRequestWork> &work,
             ActionRequestKind kind) {
            record.kind = kind == ActionRequestKind::Goal
                              ? NativeJobKind::GoalRequest
                          : kind == ActionRequestKind::Cancel
                              ? NativeJobKind::CancelRequest
                              : NativeJobKind::ResultRequest;
            const auto ticket = self->reserve(port, record, false);
            try {
              work->set_ticket(self, ticket);
              self->enqueue(ticket, std::make_shared<ActionSendJob>(work));
            } catch (...) {
              self->abandon(ticket);
              throw;
            }
            return ticket;
          },
          py::call_guard<py::gil_scoped_release>())
      .def(
          "publish",
          [](NativeIoDispatcher &self,
             const std::shared_ptr<CompletionPort> &port,
             CompletionRecord record, NativePublisher &publisher,
             const OwnedSample &sample) {
            auto lease = publisher.backing()->work();
            if (sample.binding()->binding != publisher.type()->binding)
              throw MiddlewareFailure(
                  dmw::Error(dmw::ErrorCode::TypeMismatch,
                             "Publisher sample has a foreign descriptor"));
            record.kind = NativeJobKind::Publish;
            const auto ticket = self.reserve(port, record, false);
            try {
              auto job = std::make_unique<PublishJob>(std::move(lease),
                                                      sample.clone());
              self.enqueue(ticket, std::move(job));
            } catch (...) {
              self.abandon(ticket);
              throw;
            }
            return ticket;
          },
          py::call_guard<py::gil_scoped_release>())
      .def(
          "publish_status",
          [](NativeIoDispatcher &self, const std::shared_ptr<CompletionPort> &port,
             CompletionRecord record, NativeActionServer &server, py::handle message,
             const std::shared_ptr<WorkPin> &pin) {
            auto lease = server.cleanup_work(pin);
            const auto type = server.type()->status_message;
            auto sample = OwnedSample::freeze(type, message);
            record.kind = NativeJobKind::Status;
            const auto ticket = self.reserve(port, record, false);
            try {
              self.enqueue(ticket, std::make_shared<ActionPublishJob>(
                  std::move(lease), type, std::move(sample), false));
            } catch (...) {
              self.abandon(ticket);
              throw;
            }
            return ticket;
          })
      .def(
          "publish_feedback",
          [](NativeIoDispatcher &self, const std::shared_ptr<CompletionPort> &port,
             CompletionRecord record, NativeActionServer &server, py::handle message) {
            const auto type = server.type()->feedback_message;
            auto sample = OwnedSample::freeze(type, message);
            record.kind = NativeJobKind::Feedback;
            const auto ticket = self.reserve(port, record, false);
            try {
              self.enqueue(ticket, std::make_shared<ActionPublishJob>(
                  server.backing()->work(), type, std::move(sample), true));
            } catch (...) {
              self.abandon(ticket);
              throw;
            }
            return ticket;
          });
}
} // namespace dclpy
