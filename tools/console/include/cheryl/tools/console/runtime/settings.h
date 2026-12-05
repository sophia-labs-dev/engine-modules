#pragma once

#include <cheryl/tools/console/registry.h>
#include <cheryl/core/engine/platform-dispatcher.h>
#include <cheryl/core/game-framework/runtime-settings.h>

#include <atomic>

namespace CE::Tools::Console::Runtime {
    // Register and retire on the Registry/Session owner. Timing reads report the
    // requested policy; the runtime adopts changes between batches/render passes.
    // Window work progresses through the platform queue and returns observed sizes.
    // Retained work owns safe endpoints; retirement cancels unexecuted effects.
    class CE_TYPE_API EngineSettings final {
        std::shared_ptr<std::atomic_bool> active_ = std::make_shared<std::atomic_bool>(true);
        std::vector<Registration> registrations_;

    public:
        CE_CONSOLE_API EngineSettings(
            Registry&,
            CE::Runtime::RuntimeSettings,
            CE::Runtime::PlatformDispatcher::Submission,
            Rights read_rights,
            Rights write_rights
        );
        CE_CONSOLE_API ~EngineSettings();
        EngineSettings(const EngineSettings&) = delete;
        EngineSettings& operator=(const EngineSettings&) = delete;
    };
}
