#pragma once

#include <cheryl/tools/console/types.h>
#include <cheryl/core/controls/input-record.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CE::Tools::Console::Presentation {
    struct KeyBinding {
        std::string key, command;
    };

    struct BindingEvent {
        std::uint64_t source;
        std::string command;
        bool released = false;
    };

    class CE_TYPE_API Bindings {
        struct State;
        std::unique_ptr<State> state_;

    public:
        CE_CONSOLE_API Bindings();
        CE_CONSOLE_API ~Bindings();
        Bindings(const Bindings&) = delete;
        Bindings& operator=(const Bindings&) = delete;
        static CE_CONSOLE_API Checked<std::string> canonical_key(std::string_view key);
        static CE_CONSOLE_API std::string key_name(CE::Input::KeyboardKey key);
        CE_CONSOLE_API Checked<void> bind(std::string_view key, std::string_view command);
        CE_CONSOLE_API Checked<void> unbind(std::string_view key);
        CE_CONSOLE_API void clear();
        CE_CONSOLE_API std::optional<std::string> lookup(std::string_view key) const;
        CE_CONSOLE_API std::vector<KeyBinding> definitions() const;
        CE_CONSOLE_API std::vector<std::string> keys() const;
        CE_CONSOLE_API std::vector<BindingEvent> handle(std::span<const CE::Input::Events::Record> records, bool admitted);
        CE_CONSOLE_API std::vector<BindingEvent> release();
        CE_CONSOLE_API std::vector<BindingEvent> take_releases();
        CE_CONSOLE_API std::string export_bindings() const;
    };
}
