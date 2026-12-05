#include <cheryl/tools/console/runtime/deferred-work.h>

#include <atomic>
#include <chrono>
#include <utility>

namespace CE::Tools::Console::Runtime {
    namespace { struct Cancelled {}; }
    struct DeferredWork::Gate {
        std::atomic_bool cancelled{false};
        std::function<bool()> accepting;
        std::function<void()> admit;
        void check() const {
            if (cancelled.load() || (accepting && !accepting())) throw Cancelled{};
            if (admit) admit();
        }
    };

    DeferredWork::DeferredWork(DeferredWorkOptions options)
        : gate_(std::make_shared<Gate>()), validate_(std::move(options.validate)),
          map_failure_(std::move(options.map_failure)) {
        gate_->accepting = std::move(options.accepting);
        gate_->admit = std::move(options.admit);
        result.value = std::move(options.initial);
    }
    DeferredWork::DeferredWork(Operation operation, DeferredWorkOptions options)
        : DeferredWork(std::move(options)) { direct_ = std::move(operation); }
    DeferredWork::DeferredWork(std::optional<CE::Runtime::SimulationDispatcher::Submission> submission,
                               Operation operation, DeferredWorkOptions options)
        : DeferredWork(std::move(options)) {
        if (!submission) { direct_ = std::move(operation); return; }
        submit_ = [submission = std::move(*submission), gate = gate_, operation = std::move(operation)] {
            return submission.submit([gate, operation] {
                gate->check();
                return operation();
            });
        };
    }
    DeferredWork::DeferredWork(CE::Runtime::PlatformDispatcher::Submission submission,
                               PlatformOperation operation, DeferredWorkOptions options)
        : DeferredWork(std::move(options)) {
        submit_ = [submission = std::move(submission), gate = gate_, operation = std::move(operation)] {
            return submission.submit([gate, operation](CE::Runtime::Context& engine) {
                gate->check();
                return operation(engine);
            });
        };
    }
    DeferredWork::~DeferredWork() { close(); }

    void DeferredWork::step() noexcept {
        if (terminal(result.stage)) return;
        try {
            gate_->check();
            if (!completion_.valid()) {
                if (validate_) validate_();
                validate_ = {};
                if (direct_) {
                    result.value = direct_();
                    direct_ = {};
                    result.stage = Stage::Succeeded;
                    gate_->cancelled.store(true);
                    return;
                }
                completion_ = submit_();
                submit_ = {};
            }
            if (completion_.wait_for(std::chrono::seconds{0}) != std::future_status::ready) {
                result.stage = Stage::Pending;
                return;
            }
            result.value = completion_.get();
            result.stage = Stage::Succeeded;
        } catch (const Cancelled&) {
            close();
        } catch (...) {
            DeferredFailure mapped;
            if (map_failure_) {
                try { mapped = map_failure_(std::current_exception()); }
                catch (...) { mapped = {}; }
            }
            if (!terminal(mapped.stage) || mapped.stage == Stage::Succeeded) mapped = {};
            result.stage = mapped.stage;
            result.failure = mapped.failure;
        }
        if (terminal(result.stage)) {
            // A console-side admission failure can precede queued owner entry.
            // Retained terminal Works must not leave that callback admissible.
            gate_->cancelled.store(true);
            direct_ = {};
            submit_ = {};
            validate_ = {};
        }
    }
    void DeferredWork::close() noexcept {
        gate_->cancelled.store(true);
        direct_ = {};
        submit_ = {};
        validate_ = {};
        if (terminal(result.stage)) return;
        result.stage = Stage::Cancelled;
        result.failure = {Code::Cancelled};
    }
}
