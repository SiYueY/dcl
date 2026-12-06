#include <cassert>
#include <cstdlib>
#include <string>

#include "dmw/context.hpp"
#include "impl/context.hpp"

extern "C" unsigned dmw_test_contained_calls() noexcept;
extern "C" unsigned dmw_test_participant_calls() noexcept;
extern "C" unsigned dmw_test_detach_calls() noexcept;
extern "C" void dmw_test_fault_mode(unsigned mode) noexcept;

namespace dmw::impl {

class ProcessLifetimeTestAccess {
public:
    static Context *retained_backing() {
        auto &owner = ProcessLifetime::instance();
        assert(owner.participants_ != nullptr);
        return owner.participants_->backing;
    }
};

} // namespace dmw::impl

int main(int argc, char **argv) {
    const unsigned mode = argc == 2 ? static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)) : 1;
    if ((mode < 1 || mode > 6) && (mode < 19 || mode > 24))
        return EXIT_FAILURE;
    dmw::ContextOptions options;
    options.domain_id = 141;
    if (mode >= 19) {
        // Fail a container creation after the real participant exists, then
        // exercise the creation guard's fixed-owner/delete safety branches.
        dmw_test_fault_mode(mode);
        auto failed = dmw::Context::create(options);
        assert(!failed && failed.error().code() == dmw::ErrorCode::DDSError);
        const auto cleanup_mode = mode - 18;
        const unsigned contained = 1;
        if (cleanup_mode == 2) {
            // Native delete may detach internally; its confirmed result owns release.
            assert(dmw_test_detach_calls() == 1);
            assert(dmw_test_contained_calls() == 1);
            assert(dmw_test_participant_calls() == 1);
            assert(dmw::impl::ProcessLifetime::instance().quarantined_participant_count() == 0);
            dmw_test_fault_mode(0);
            auto next = dmw::Context::create(options);
            assert(next);
            assert(next.value()->shutdown());
            assert(next.value()->finalize());
            return EXIT_SUCCESS;
        }
        const unsigned participant =
            cleanup_mode == 3 || cleanup_mode == 4 || cleanup_mode == 6 ? 1 : 0;
        assert(dmw_test_detach_calls() == (cleanup_mode == 4 ? 1U : 0U));
        assert(dmw_test_contained_calls() == contained);
        assert(dmw_test_participant_calls() == participant);
        assert(dmw::impl::ProcessLifetime::instance().quarantined_participant_count() == 1);
        auto blocked = dmw::Context::create(options);
        assert(!blocked && blocked.error().code() == dmw::ErrorCode::ProtocolFault);
        assert(dmw_test_detach_calls() == (cleanup_mode == 4 ? 1U : 0U));
        assert(dmw_test_contained_calls() == contained);
        assert(dmw_test_participant_calls() == participant);
        std::_Exit(EXIT_SUCCESS);
    }
    auto context = dmw::Context::create(options);
    assert(context);
    dmw_test_fault_mode(mode);
    const unsigned contained_count = 1;
    if (mode == 2) {
        assert(context.value()->shutdown());
        assert(context.value()->finalize());
        assert(context.value()->shutdown_info().state == dmw::ShutdownState::Destroyed);
        assert(dmw_test_detach_calls() == 1);
        assert(dmw_test_contained_calls() == 1);
        assert(dmw_test_participant_calls() == 1);
        return EXIT_SUCCESS;
    }
    const unsigned participant_count = mode == 3 || mode == 4 || mode == 6 ? 1 : 0;
    auto stopped = context.value()->shutdown();
    assert(stopped);
    auto finalized = context.value()->finalize();
    assert(!finalized);
    auto outcome = context.value()->shutdown_info();
    assert(outcome.state == dmw::ShutdownState::FaultRetained);
    assert(outcome.first_error);
    assert(outcome.first_error->code() == dmw::ErrorCode::DDSError);
    assert(outcome.retained_native_roots == 1);
    assert(dmw_test_detach_calls() == (mode == 4 ? 1U : 0U));
    assert(dmw_test_contained_calls() == contained_count);
    assert(dmw_test_participant_calls() == participant_count);
    const std::string first_message(outcome.first_error->message());
    auto repeated = context.value()->finalize();
    auto repeated_shutdown = context.value()->shutdown();
    assert(!repeated);
    assert(!repeated_shutdown);
    assert(repeated.error().message() == first_message);
    assert(repeated_shutdown.error().message() == first_message);
    assert(dmw_test_contained_calls() == contained_count);
    context.value().reset();

    // Inspect the retained private backing after the public facade and its
    // shared owner have gone. Its mutexes, graph and outcome must remain alive.
    auto *backing = dmw::impl::ProcessLifetimeTestAccess::retained_backing();
    assert(backing != nullptr);
    assert(backing->domain_id() == options.domain_id);
    assert(backing->discovery_graph());
    assert(backing->shutdown_info().state == dmw::ShutdownState::FaultRetained);
    auto rejected = dmw::Context::create(options);
    assert(!rejected);
    assert(rejected.error().code() == dmw::ErrorCode::ProtocolFault);
    assert(dmw_test_detach_calls() == (mode == 4 ? 1U : 0U));
    assert(dmw_test_contained_calls() == contained_count);
    assert(dmw_test_participant_calls() == participant_count);

    // Fault retention has no in-process recovery. End this isolated process
    // without asking native static destructors to retry the injected failure.
    std::_Exit(EXIT_SUCCESS);
}
