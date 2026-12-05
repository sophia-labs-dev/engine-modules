#pragma once

#include <cheryl/tools/console/model.h>

#include <memory>
#include <string>

namespace CE::Runtime {
    class Context;
    class GameRuntime;
}

namespace CE::Tools::Console::Runtime {
    struct ServiceOptions {
        Rights read_rights = 1;
        Rights write_rights = 2;
        std::string scope = "Engine";
    };

    // One serialized console owner; applications retain their own registrations.
    // Runtime attachment retains safe endpoints and starts no engine or UI work.
    class CE_TYPE_API Service final {
        struct State;
        struct Client;
        std::shared_ptr<State> state_;

    public:
        CE_CONSOLE_API explicit Service(ServiceOptions options = {});
        CE_CONSOLE_API Service(CE::Runtime::GameRuntime&, CE::Runtime::Context&, ServiceOptions options = {});
        CE_CONSOLE_API ~Service();
        Service(const Service&) = delete;
        Service& operator=(const Service&) = delete;

        // Attach once to the matching runtime/context before retaining requests.
        // Failed registration leaves existing commands intact and permits retry.
        CE_CONSOLE_API void attach(CE::Runtime::GameRuntime&, CE::Runtime::Context&);
        CE_CONSOLE_API Registry& registry() noexcept;
        CE_CONSOLE_API Checked<Handle> mint(std::string domain);
        CE_CONSOLE_API Checked<void> alias(std::string name, Handle);
        // Each client owns a Session. Closing it preserves this service and the
        // other clients; closing the service closes every client Session.
        [[nodiscard]] CE_CONSOLE_API std::shared_ptr<Presentation::Connection> connect();
        CE_CONSOLE_API void close() noexcept;
    };
}
