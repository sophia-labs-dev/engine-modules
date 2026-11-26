#pragma once

#include <string_view>

namespace CE::Tools::Console::Presentation {
    enum class OutputTone { Normal, Command, Error, Warning, Muted, Success };

    OutputTone line_tone(std::string_view line) noexcept;
    const char* tone_class(OutputTone tone) noexcept;
    const char* tone_color(OutputTone tone) noexcept;
    void register_console_output();
}
