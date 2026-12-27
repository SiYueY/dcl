#pragma once

#include <dclcpp/dds.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace dds {

class Client;

class ResponseFutureState {
public:
    ResponseFutureState(
        std::weak_ptr<Client> client, std::string client_name, uint64_t pending_id,
        std::chrono::steady_clock::time_point deadline);

    bool try_terminalize(
        dclcpp::RequestState state, std::shared_ptr<void> response, dclcpp::ErrorCode code,
        std::string message);
    dclcpp::RequestState state() const noexcept;
    bool done() const noexcept;
    const void* get();
    bool wait_for(dclcpp::Duration wait);
    bool cancel();

    uint64_t pending_id() const noexcept { return pending_id_; }
    std::chrono::steady_clock::time_point deadline() const noexcept { return deadline_; }

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    dclcpp::RequestState state_ = dclcpp::RequestState::Pending;
    std::shared_ptr<void> response_;
    dclcpp::ErrorCode error_code_ = dclcpp::ErrorCode::Error;
    std::string operation_ = "Client::async_send_request";
    std::string client_name_;
    std::string message_;
    std::weak_ptr<Client> client_;
    uint64_t pending_id_ = 0;
    std::chrono::steady_clock::time_point deadline_;
};

}  // namespace dds
