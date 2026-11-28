#pragma once

#include <cheryl/tools/console/types.h>
#include <cheryl/core/engine/platform-dispatcher.h>
#include <cheryl/core/engine/simulation-dispatcher.h>

#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <optional>

namespace CE::Tools::Console::Runtime {
    struct DeferredFailure {
        Stage stage = Stage::Failed;
        Failure failure{Code::Owner};
    };
    struct DeferredWorkOptions {
        Value initial;
        // Pure, thread-safe gate checked on the console owner and immediately
        // before execution. False cancels without invoking the operation.
        std::function<bool()> accepting;
        // Optional throwing admission check on both owners. Its exceptions use
        // map_failure; unlike accepting=false they need not mean cancellation.
        std::function<void()> admit;
        // Console-owner validation before submission, called at most once.
        std::function<void()> validate;
        // Runs on the console owner. Must return a terminal failure stage;
        // throwing/invalid mappings fall back to Failed/Owner.
        std::function<DeferredFailure(std::exception_ptr)> map_failure;
    };

    // A polling console Work using an existing execution owner, with no scheduler
    // of its own. Each operation executes at most once. Only step/close/destruction
    // on the serialized console owner mutate the public result. Captured objects
    // must remain safe until the queued operation is executed or discarded; close
    // never waits and cannot undo an already-entered operation. Destroying the Work
    // cancels any operation that has not passed its execution gate.
    class CE_TYPE_API DeferredWork : public Work {
        struct Gate;
        std::shared_ptr<Gate> gate_;
        std::function<Value()> direct_;
        std::function<std::future<Value>()> submit_;
        std::future<Value> completion_;
        std::function<void()> validate_;
        std::function<DeferredFailure(std::exception_ptr)> map_failure_;
        CE_CONSOLE_API explicit DeferredWork(DeferredWorkOptions options);
    public:
        using Operation = std::function<Value()>;
        using PlatformOperation = std::function<Value(CE::Runtime::Context&)>;

        // Inline operation, useful for urgent controls that must not queue behind
        // simulation work. An empty optional simulation endpoint selects this path.
        CE_CONSOLE_API DeferredWork(Operation operation, DeferredWorkOptions options = {});
        CE_CONSOLE_API DeferredWork(std::optional<CE::Runtime::SimulationDispatcher::Submission> submission,
                                    Operation operation, DeferredWorkOptions options = {});
        CE_CONSOLE_API DeferredWork(CE::Runtime::PlatformDispatcher::Submission submission,
                                    PlatformOperation operation, DeferredWorkOptions options = {});
        CE_CONSOLE_API ~DeferredWork() override;
        DeferredWork(const DeferredWork&) = delete;
        DeferredWork& operator=(const DeferredWork&) = delete;
        CE_CONSOLE_API void step() noexcept override;
        CE_CONSOLE_API void close() noexcept override;
    };
}
