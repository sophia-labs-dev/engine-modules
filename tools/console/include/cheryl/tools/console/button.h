#pragma once

#include <cheryl/tools/console/registry.h>

namespace CE::Tools::Console {
    namespace Detail {
        struct ButtonState;
    }

    // Callbacks run on the serialized Session owner and retain their captures.
    // A refused transition must preserve the owner's previous held state.
    class CE_TYPE_API ButtonCommands {
        std::shared_ptr<Detail::ButtonState> state_;
        Registration press_, release_;
    public:
        static constexpr std::size_t source_count = 1024;
        CE_CONSOLE_API ButtonCommands(Registry&, std::string name, std::function<bool(bool)> apply, Rights rights = 0);
        ButtonCommands(const ButtonCommands&) = delete;
        ButtonCommands& operator=(const ButtonCommands&) = delete;
        CE_CONSOLE_API ~ButtonCommands();
        CE_CONSOLE_API bool held() const noexcept;
        CE_CONSOLE_API void close() noexcept;
    };
}
