#pragma once

#include <cheryl/tools/console/types.h>

#include <functional>
#include <span>

namespace CE::Tools::Console {
    struct CommandSlice {
        std::string text;
        std::size_t offset = 0;
        bool comment = false;
    };

    struct Alias {
        std::string name, body;
    };

    CE_CONSOLE_API Checked<std::vector<CommandSlice>> split_commands(std::string_view text, bool partial = false);
    CE_CONSOLE_API Checked<std::vector<std::string>> command_tokens(std::string_view text, bool partial = false);

    class CE_TYPE_API CommandBuffer {
        std::vector<Alias> aliases_;
        std::size_t alias_bytes_ = 0;
        bool running_ = false;

    public:
        using Execute = std::function<Checked<void>(std::string_view)>;
        using Reserved = std::function<bool(std::string_view)>;
        using Print = std::function<void(std::string_view)>;
        static constexpr std::size_t alias_count = 128, alias_name = 63, alias_body = 4096, alias_bytes = 65536;
        static constexpr std::size_t expansion_depth = 32, expansion_commands = 1024, expansion_bytes = 65536;

        CE_CONSOLE_API Checked<void>
        run(std::string_view text, const Execute& execute, const Reserved& reserved = {}, const Print& print = {});
        CE_CONSOLE_API Checked<std::vector<std::string>> expand(std::string_view text, const Reserved& reserved = {}) const;
        std::span<const Alias> aliases() const noexcept { return aliases_; }
        CE_CONSOLE_API std::string export_aliases() const;
    };
}
