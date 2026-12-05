#pragma once

#include <cheryl/tools/console/runtime/service.h>

#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace CE::Tools::Console::Runtime {
    // Opt-in scenario/suite hosting against the current live service. This does
    // not replace isolated Commands/Job or reset any application state. All
    // registration, progression and lifecycle calls use the serialized console
    // owner. Owned sessions retain the invoking Context exactly, including its
    // rights, scope and aliases; the host never obtains broader service authority.
    class CE_TYPE_API LiveScripts final {
        struct State;
        class ScriptWork;
        class ReturnWork;
        std::shared_ptr<State> state_;
        std::vector<Registration> registrations_;

    public:
        struct Config {
            std::filesystem::path script_root;
            std::string fixture = "live-v1";
            std::string run_command = "test.live.run", call_command = "test.live.call";
            std::string return_command = "test.live.return", last_command = "test.live.last";
            std::string result_command = "test.live.result";
            Rights run_rights = 2, query_rights = 1;
            std::vector<std::string> blocked_commands;
        };
        // Host-approved root and fixture are mandatory policy. Empty Reader uses
        // Runtime::read_source synchronously on the first work step. An alternate
        // Reader must enforce equivalent confinement and return a future whose
        // destruction never blocks (for example, a worker-pool promise future).
        using Reader = std::function<std::future<std::string>(std::filesystem::path, std::string)>;
        // Bounded newline-free owner callback. Throwing disconnects it. A callback
        // may request close; it must not otherwise reenter or destroy this host.
        using Output = std::function<void(std::string_view, bool)>;

        CE_CONSOLE_API LiveScripts(std::shared_ptr<Service> service, Config config, Reader reader = {}, Output output = {});
        CE_CONSOLE_API ~LiveScripts();
        LiveScripts(const LiveScripts&) = delete;
        LiveScripts& operator=(const LiveScripts&) = delete;
        // Stops admission and closes only owned run/envelope Sessions. Never waits
        // for pending physical I/O or rolls back entered application effects.
        // Retained requests/reports remain readable through their owning Sessions.
        CE_CONSOLE_API void close() noexcept;
    };
}
