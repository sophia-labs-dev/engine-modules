#include "console-output.h"

#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/Elements/ElementFormControlTextArea.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace CE::Tools::Console::Presentation {
    namespace {
        constexpr std::array tones = {OutputTone::Normal,  OutputTone::Command, OutputTone::Error,
                                      OutputTone::Warning, OutputTone::Muted,   OutputTone::Success};

        bool same_lines(const Rml::ElementText::LineList& first, const Rml::ElementText::LineList& second) {
            return first.size() == second.size() &&
                   std::equal(first.begin(), first.end(), second.begin(), [](const auto& left, const auto& right) {
                       return left.position == right.position && left.text == right.text;
                   });
        }

        class ConsoleOutput final : public Rml::ElementFormControlTextArea {
            Rml::ElementText* native_text_ = nullptr;
            std::array<Rml::ElementText*, tones.size()> layers_{};
            Rml::ElementText::LineList cached_lines_;
            Rml::String cached_source_;
            int cached_selection_start_ = -1, cached_selection_end_ = -1;
            bool cached_ = false;

        public:
            explicit ConsoleOutput(const Rml::String& tag)
            : Rml::ElementFormControlTextArea(tag) {
                Rml::ElementText* selected_text = nullptr;
                for (int index = 0; index < GetNumChildren(true); ++index) {
                    if (auto* text = dynamic_cast<Rml::ElementText*>(GetChild(index))) {
                        if (!native_text_)
                            native_text_ = text;
                        else {
                            selected_text = text;
                            break;
                        }
                    }
                }
                if (!native_text_ || !selected_text)
                    throw std::runtime_error("Console output requires native text area text layers");

                for (std::size_t index = 0; index < tones.size(); ++index) {
                    auto child = Rml::Factory::InstanceElement(this, "#text", "#text", {});
                    auto* text = dynamic_cast<Rml::ElementText*>(child.get());
                    if (!text)
                        throw std::runtime_error("Cannot create console output text layer");
                    text->SuppressAutoLayout();
                    text->SetProperty("color", tone_color(tones[index]));
                    text->SetProperty("pointer-events", "none");
                    text->SetProperty("focus", "none");
                    layers_[index] = text;
                    InsertBefore(std::move(child), selected_text);
                }
                native_text_->SetProperty("visibility", "hidden");
            }

        protected:
            void OnAttributeChange(const Rml::ElementAttributes& changed_attributes) override {
                Rml::ElementFormControlTextArea::OnAttributeChange(changed_attributes);
                // Format new text before the view measures its scroll height, rather than waiting for rendering.
                if (changed_attributes.find("value") != changed_attributes.end())
                    DirtyLayout();
            }

            void OnRender() override {
                Rml::ElementFormControlTextArea::OnRender();

                const auto offset = native_text_->GetRelativeOffset(Rml::BoxArea::Border);
                for (auto* layer : layers_)
                    layer->SetOffset(offset, this);

                const auto& source = native_text_->GetText();
                const auto& lines = native_text_->GetLines();
                int selection_start = 0, selection_end = 0;
                GetSelection(&selection_start, &selection_end, nullptr);
                if (cached_ && cached_source_ == source && cached_selection_start_ == selection_start &&
                    cached_selection_end_ == selection_end && same_lines(cached_lines_, lines))
                    return;

                for (auto* layer : layers_)
                    layer->ClearLines();

                const auto selected_begin =
                    static_cast<std::size_t>(Rml::StringUtilities::ConvertCharacterOffsetToByteOffset(source, selection_start));
                const auto selected_end =
                    static_cast<std::size_t>(Rml::StringUtilities::ConvertCharacterOffsetToByteOffset(source, selection_end));
                std::size_t cursor = 0;
                for (const auto& line : lines) {
                    auto position = source.find(line.text, cursor);
                    // Native selected fragments are rendered separately; skip their source bytes even when text repeats.
                    if (position != Rml::String::npos && selected_begin < selected_end && position < selected_end &&
                        position + line.text.size() > selected_begin)
                        position = source.find(line.text, selected_end);

                    auto tone = OutputTone::Normal;
                    if (position != Rml::String::npos) {
                        const auto preceding = position ? source.rfind('\n', position - 1) : Rml::String::npos;
                        const auto begin = preceding == Rml::String::npos ? 0 : preceding + 1;
                        const auto end = source.find('\n', position);
                        tone = line_tone(std::string_view{source}.substr(begin, end == Rml::String::npos ? end : end - begin));
                        cursor = position + line.text.size();
                    }
                    layers_[static_cast<std::size_t>(tone)]->AddLine(line.position, line.text);
                }

                cached_source_ = source;
                cached_lines_ = lines;
                cached_selection_start_ = selection_start;
                cached_selection_end_ = selection_end;
                cached_ = true;
            }
        };
    }

    OutputTone line_tone(std::string_view line) noexcept {
        if (line.starts_with("] "))
            return OutputTone::Command;
        if (line.starts_with("Error:") || line.starts_with("[failed]") || line.starts_with("[error]") || line.starts_with("[critical]"))
            return OutputTone::Error;
        if (line.starts_with("[warn]") || line.starts_with("[pending]") || line.starts_with("[queued]") || line.starts_with("[refused]") ||
            line.starts_with("[cancelled]") || line.starts_with("refused") || line.starts_with("cancelled"))
            return OutputTone::Warning;
        if (line.starts_with("[trace]") || line.starts_with("[debug]") || line.starts_with("[output truncated") ||
            line.starts_with("[history truncated") || line.starts_with("[value truncated") || line.starts_with("[help truncated") ||
            line.starts_with("[engine log:") || line.starts_with("Type namespaces to list") || line.starts_with("Use find <namespace>."))
            return OutputTone::Muted;
        if (line.starts_with("[succeeded]"))
            return OutputTone::Success;
        return OutputTone::Normal;
    }

    const char* tone_class(OutputTone tone) noexcept {
        switch (tone) {
            case OutputTone::Normal:
                return "console-text";
            case OutputTone::Command:
                return "console-command-line";
            case OutputTone::Error:
                return "console-error";
            case OutputTone::Warning:
                return "console-warning";
            case OutputTone::Muted:
                return "console-muted";
            case OutputTone::Success:
                return "console-success";
        }
        return "console-text";
    }

    const char* tone_color(OutputTone tone) noexcept {
        switch (tone) {
            case OutputTone::Normal:
                return "#dce3eb";
            case OutputTone::Command:
                return "#7dcfff";
            case OutputTone::Error:
                return "#ff8b8b";
            case OutputTone::Warning:
                return "#f2cf83";
            case OutputTone::Muted:
                return "#98a7bb";
            case OutputTone::Success:
                return "#9fe3b4";
        }
        return "#dce3eb";
    }

    void register_console_output() {
        static Rml::ElementInstancerGeneric<ConsoleOutput> instancer;
        Rml::Factory::RegisterElementInstancer("console-output", &instancer);
    }
}
