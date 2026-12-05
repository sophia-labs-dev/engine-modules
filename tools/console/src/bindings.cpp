#include <cheryl/tools/console/bindings.h>
#include <cheryl/core/controls/input-bindings.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace CE::Tools::Console::Presentation {
    namespace {
        namespace Input = CE::Input;
        namespace Actions = Input::Actions;
        namespace Events = Input::Events;
        constexpr Input::DeviceId keyboard = 1, mouse = 2, gamepad = 3;
        constexpr Input::ControlId wheel_up = 0x02000101, wheel_down = 0x02000102;
        constexpr Input::ControlId wheel_left = 0x02000103, wheel_right = 0x02000104;
        constexpr std::size_t binding_limit = 128, chord_limit = 8;

        struct Key {
            std::string name;
            std::vector<Input::Control> alternatives;
            std::vector<std::string> aliases;
        };

        const std::vector<Key>& catalogue() {
            static const auto values = [] {
                using K = Input::KeyboardKey;
                std::vector<Key> result;
                const auto key = [&](std::string name, K value, std::vector<std::string> aliases = {}) {
                    result.push_back({std::move(name), {{keyboard, value}}, std::move(aliases)});
                };
                for (unsigned index = 0; index < 26; ++index)
                    key(std::string(1, static_cast<char>('A' + index)), static_cast<K>(static_cast<unsigned>(K::A) + index));
                const char* digit_aliases[] = {")", "!", "@", "#", "$", "%", "^", "&", "*", "("};
                for (unsigned index = 0; index < 10; ++index)
                    key(std::string(1, static_cast<char>('0' + index)), static_cast<K>(static_cast<unsigned>(K::Digit0) + index),
                        {digit_aliases[index]});
                key("SPACE", K::Space, {"SPACEBAR"});
                key("'", K::Apostrophe, {"APOSTROPHE", "QUOTE", "\""});
                key(",", K::Comma, {"COMMA", "<"});
                key("-", K::Minus, {"MINUS", "_"});
                key(".", K::Period, {"PERIOD", ">"});
                key("/", K::Slash, {"SLASH", "?"});
                key(";", K::Semicolon, {"SEMICOLON", ":"});
                key("=", K::Equal, {"EQUAL", "EQUALS", "PLUS", "+"});
                key("[", K::LeftBracket, {"LBRACKET", "LEFTBRACKET", "{"});
                key("\\", K::Backslash, {"BACKSLASH", "|"});
                key("]", K::RightBracket, {"RBRACKET", "RIGHTBRACKET", "}"});
                key("`", K::GraveAccent, {"BACKQUOTE", "GRAVE", "GRAVEACCENT", "TILDE", "~"});
                key("ESCAPE", K::Escape, {"ESC"});
                key("ENTER", K::Enter, {"RETURN"});
                key("TAB", K::Tab);
                key("BACKSPACE", K::Backspace, {"BS"});
                key("INS", K::Insert, {"INSERT"});
                key("DEL", K::Delete, {"DELETE"});
                key("RIGHTARROW", K::Right, {"RIGHT"});
                key("LEFTARROW", K::Left, {"LEFT"});
                key("DOWNARROW", K::Down, {"DOWN"});
                key("UPARROW", K::Up, {"UP"});
                key("PGUP", K::PageUp, {"PAGEUP"});
                key("PGDN", K::PageDown, {"PAGEDOWN", "PAGEDN"});
                key("HOME", K::Home);
                key("END", K::End);
                key("CAPSLOCK", K::CapsLock);
                key("SCROLLLOCK", K::ScrollLock);
                key("NUMLOCK", K::NumLock);
                key("PRINTSCREEN", K::PrintScreen, {"PRTSC", "SYSRQ"});
                key("PAUSE", K::Pause, {"BREAK"});
                for (unsigned index = 0; index < 25; ++index)
                    key("F" + std::to_string(index + 1), static_cast<K>(static_cast<unsigned>(K::F1) + index));
                const char* keypad_aliases[] = {"KP_INS", "KP_END",        "KP_DOWNARROW", "KP_PGDN",    "KP_LEFTARROW",
                                                "KP_5",   "KP_RIGHTARROW", "KP_HOME",      "KP_UPARROW", "KP_PGUP"};
                for (unsigned index = 0; index < 10; ++index)
                    key("KP_" + std::to_string(index), static_cast<K>(static_cast<unsigned>(K::Keypad0) + index),
                        {keypad_aliases[index], "KP" + std::to_string(index)});
                key("KP_DECIMAL", K::KeypadDecimal, {"KP_DEL", "KP_PERIOD"});
                key("KP_DIVIDE", K::KeypadDivide, {"KP_SLASH"});
                key("KP_MULTIPLY", K::KeypadMultiply, {"KP_MUL"});
                key("KP_MINUS", K::KeypadSubtract, {"KP_SUBTRACT"});
                key("KP_PLUS", K::KeypadAdd, {"KP_ADD"});
                key("KP_ENTER", K::KeypadEnter);
                key("KP_EQUALS", K::KeypadEqual, {"KP_EQUAL"});
                key("LSHIFT", K::LeftShift, {"LEFTSHIFT", "SHIFT_L"});
                key("RSHIFT", K::RightShift, {"RIGHTSHIFT", "SHIFT_R"});
                key("LCTRL", K::LeftControl, {"LEFTCTRL", "LCONTROL", "LEFTCONTROL", "CTRL_L"});
                key("RCTRL", K::RightControl, {"RIGHTCTRL", "RCONTROL", "RIGHTCONTROL", "CTRL_R"});
                key("LALT", K::LeftAlt, {"LEFTALT", "ALT_L"});
                key("RALT", K::RightAlt, {"RIGHTALT", "ALT_R"});
                key("LSUPER", K::LeftSuper, {"LEFTSUPER", "LWIN", "LEFTWIN", "LMETA", "LCMD", "SUPER_L"});
                key("RSUPER", K::RightSuper, {"RIGHTSUPER", "RWIN", "RIGHTWIN", "RMETA", "RCMD", "SUPER_R"});
                key("MENU", K::Menu, {"APP"});
                result.push_back({"SHIFT", {{keyboard, K::LeftShift}, {keyboard, K::RightShift}}, {}});
                result.push_back({"CTRL", {{keyboard, K::LeftControl}, {keyboard, K::RightControl}}, {"CONTROL"}});
                result.push_back({"ALT", {{keyboard, K::LeftAlt}, {keyboard, K::RightAlt}}, {}});
                result.push_back({"SUPER", {{keyboard, K::LeftSuper}, {keyboard, K::RightSuper}}, {"WIN", "META", "CMD"}});
                for (unsigned index = 0; index < 8; ++index)
                    result.push_back(
                        {"MOUSE" + std::to_string(index + 1),
                         {{mouse, static_cast<Input::MouseButton>(static_cast<unsigned>(Input::MouseButton::Left) + index)}},
                         {}}
                    );
                result.push_back({"MWHEELUP", {{mouse, wheel_up}}, {"WHEELUP"}});
                result.push_back({"MWHEELDOWN", {{mouse, wheel_down}}, {"WHEELDOWN"}});
                result.push_back({"MWHEELLEFT", {{mouse, wheel_left}}, {"WHEELLEFT"}});
                result.push_back({"MWHEELRIGHT", {{mouse, wheel_right}}, {"WHEELRIGHT"}});
                using G = Input::GamepadControl;
                const auto pad = [&](std::string name, G value) { result.push_back({std::move(name), {{gamepad, value}}, {}}); };
                pad("PAD_START", G::Start);
                pad("PAD_BACK", G::Back);
                pad("PAD_LEFT", G::DPadLeft);
                pad("PAD_RIGHT", G::DPadRight);
                pad("PAD_UP", G::DPadUp);
                pad("PAD_DOWN", G::DPadDown);
                pad("PAD_A", G::A);
                pad("PAD_B", G::B);
                pad("PAD_X", G::X);
                pad("PAD_Y", G::Y);
                pad("PAD_LB", G::LeftShoulder);
                pad("PAD_RB", G::RightShoulder);
                pad("PAD_LT", G::LeftTriggerButton);
                pad("PAD_RT", G::RightTriggerButton);
                pad("PAD_LSTICK", G::LeftStick);
                pad("PAD_RSTICK", G::RightStick);
                pad("PAD_GUIDE", G::Guide);
                for (unsigned index = 17; index <= 31; ++index)
                    pad("PAD_BUTTON" + std::to_string(index), static_cast<G>(static_cast<unsigned>(G::Button17) + index - 17));
                return result;
            }();
            return values;
        }

        std::string_view trim(std::string_view text) {
            const auto first = text.find_first_not_of(" \t");
            if (first == std::string_view::npos)
                return {};
            return text.substr(first, text.find_last_not_of(" \t") - first + 1);
        }

        const Key* find_key(std::string_view text) {
            std::string name{trim(text)};
            for (auto& character : name)
                if (character >= 'a' && character <= 'z')
                    character -= 'a' - 'A';
            for (const auto& key : catalogue())
                if (key.name == name || std::ranges::find(key.aliases, name) != key.aliases.end())
                    return &key;
            return nullptr;
        }

        struct ParsedKey {
            std::string name;
            std::vector<const Key*> members;
        };

        Checked<ParsedKey> parse_key(std::string_view text) {
            ParsedKey result;
            text = trim(text);
            if (text.empty())
                return std::unexpected(Failure{Code::Arguments});
            for (std::size_t offset = 0;;) {
                if (result.members.size() == chord_limit)
                    return std::unexpected(Failure{Code::Limit, offset, text.size() - offset});
                const bool plus = text.substr(offset) == "+";
                const auto end = plus ? std::string_view::npos : text.find('+', offset);
                const auto token = text.substr(offset, end == std::string_view::npos ? text.size() - offset : end - offset);
                const auto* key = find_key(token);
                if (!key || std::ranges::any_of(result.members, [&](const Key* previous) {
                        return std::ranges::any_of(previous->alternatives, [&](const auto control) {
                            return std::ranges::find(key->alternatives, control) != key->alternatives.end();
                        });
                    }))
                    return std::unexpected(Failure{Code::Arguments, offset, token.size()});
                result.members.push_back(key);
                if (end == std::string_view::npos)
                    break;
                offset = end + 1;
            }
            std::sort(result.members.begin(), result.members.end() - 1, [](const Key* left, const Key* right) {
                return left->name < right->name;
            });
            for (const auto* member : result.members) {
                if (!result.name.empty())
                    result.name += '+';
                result.name += member->name;
            }
            return result;
        }

        std::vector<Actions::Chord> chords(const ParsedKey& parsed) {
            std::vector<Actions::Chord> result(1);
            for (const auto* member : parsed.members) {
                std::vector<Actions::Chord> expanded;
                for (const auto& previous : result)
                    for (const auto control : member->alternatives) {
                        auto next = previous;
                        if (std::ranges::find(next.required, control) == next.required.end())
                            next.required.push_back(control);
                        expanded.push_back(std::move(next));
                    }
                result = std::move(expanded);
            }
            return result;
        }

        std::string quote_binding(std::string_view value) {
            std::string result = "\"";
            for (const auto character : value) {
                if (character == '\\' || character == '"')
                    result += '\\';
                result += character;
            }
            return result + '"';
        }

        std::optional<Input::Control> normalized(const Events::Record& record, const Events::Button& button) {
            Input::Control result{0, Input::invalid_control};
            if (record.device_kind == Input::DeviceKind::Keyboard) {
                result = {keyboard, button.key == Input::KeyboardKey::Unknown ? button.button : Input::control_id(button.key)};
            } else if (record.device_kind == Input::DeviceKind::Mouse) {
                result = {
                    mouse, button.mouse_button == Input::MouseButton::Unknown ? button.button : Input::control_id(button.mouse_button)
                };
            } else if (record.device_kind == Input::DeviceKind::Gamepad) {
                result = {gamepad, button.button};
            }
            if (result.control == Input::invalid_control)
                return {};
            const auto known = std::ranges::any_of(catalogue(), [&](const Key& key) {
                return std::ranges::find(key.alternatives, result) != key.alternatives.end();
            });
            return known ? std::optional{result} : std::nullopt;
        }
    }

    struct Bindings::State {
        struct Definition {
            KeyBinding text;
            ParsedKey key;
            std::vector<Actions::BindingId> registrations;
            std::uint64_t source;
            bool active = false, quarantined = false;
        };
        using Physical = std::tuple<Input::DeviceId, Input::DeviceKind, Input::ControlId>;
        Actions::Bindings mapper;
        std::vector<Definition> definitions;
        std::set<Physical> physical;
        std::map<std::pair<Input::DeviceId, Input::ControlId>, std::size_t> held;
        std::map<Input::DeviceId, std::pair<double, double>> wheel;
        std::vector<BindingEvent> releases;
        std::uint64_t next_source = 1;

        State() { definitions.reserve(binding_limit); }

        bool down(Input::Control control) const {
            const auto found = held.find({control.device, control.control});
            return found != held.end() && found->second != 0;
        }

        bool trigger_down(const Definition& definition) const {
            return std::ranges::any_of(definition.key.members.back()->alternatives, [&](const auto control) { return down(control); });
        }

        static BindingEvent up(const Definition& definition) {
            auto command = definition.text.command;
            if (command.starts_with('+'))
                command[0] = '-';
            return {definition.source, std::move(command), true};
        }

        void retire(Definition& definition, std::vector<BindingEvent>& output) {
            if (definition.active) {
                output.push_back(up(definition));
                definition.active = false;
            }
        }

        void release_all(std::vector<BindingEvent>& output) {
            for (auto& definition : definitions) {
                retire(definition, output);
                definition.quarantined = trigger_down(definition);
            }
        }

        bool physical_button(const Events::Record& record, Input::Control control, bool pressed) {
            const Physical identity{record.device, record.device_kind, control.control};
            auto& count = held[{control.device, control.control}];
            if (pressed) {
                if (!physical.insert(identity).second)
                    return false;
                if (++count == 1)
                    mapper.on_button(control, true);
            } else {
                if (!physical.erase(identity))
                    return false;
                if (--count == 0)
                    mapper.on_button(control, false);
            }
            return true;
        }

        void evaluate(bool admit_press, bool blocked, std::vector<BindingEvent>& output) {
            const auto sample = mapper.publish_actions();
            std::map<std::pair<Input::DeviceId, Input::ControlId>, std::size_t> winners;
            const auto rank = [](const Definition& definition) {
                const auto precise = std::count_if(definition.key.members.begin(), definition.key.members.end(), [](const Key* key) {
                    return key->alternatives.size() == 1;
                });
                return std::tuple{definition.key.members.size(), precise, definition.source};
            };
            for (std::size_t index = 0; index < definitions.size(); ++index) {
                const auto& definition = definitions[index];
                if (!sample->button(Actions::Id{static_cast<std::uint32_t>(definition.source)}).held())
                    continue;
                for (const auto trigger : definition.key.members.back()->alternatives)
                    if (down(trigger)) {
                        const auto key = std::pair{trigger.device, trigger.control};
                        const auto previous = winners.find(key);
                        if (previous == winners.end() || rank(definition) > rank(definitions[previous->second]))
                            winners[key] = index;
                    }
            }
            std::vector<bool> selected(definitions.size(), false);
            for (const auto& [trigger, index] : winners)
                selected[index] = true;
            for (std::size_t index = 0; index < definitions.size(); ++index) {
                auto& definition = definitions[index];
                if (!selected[index])
                    retire(definition, output);
                if (!trigger_down(definition))
                    definition.quarantined = false;
            }
            for (std::size_t index = 0; index < definitions.size(); ++index) {
                auto& definition = definitions[index];
                const auto state = sample->button(Actions::Id{static_cast<std::uint32_t>(definition.source)});
                if (blocked && trigger_down(definition))
                    definition.quarantined = true;
                if (selected[index] && state.pressed() && admit_press && !definition.active && !definition.quarantined) {
                    output.push_back({definition.source, definition.text.command, false});
                    definition.active = true;
                }
            }
        }

        void notch(Input::ControlId direction, bool admitted, std::vector<BindingEvent>& output) {
            const Input::Control control{mouse, direction};
            held[{mouse, direction}] = 1;
            mapper.on_button(control, true);
            evaluate(admitted, !admitted, output);
            held[{mouse, direction}] = 0;
            mapper.on_button(control, false);
            evaluate(false, false, output);
        }
    };

    Bindings::Bindings()
    : state_(std::make_unique<State>()) {}
    Bindings::~Bindings() = default;

    Checked<std::string> Bindings::canonical_key(std::string_view key) {
        auto parsed = parse_key(key);
        if (!parsed)
            return std::unexpected(parsed.error());
        return std::move(parsed->name);
    }

    std::string Bindings::key_name(CE::Input::KeyboardKey key) {
        const Input::Control control{keyboard, key};
        for (const auto& entry : catalogue())
            if (entry.alternatives.size() == 1 && entry.alternatives.front() == control)
                return entry.name;
        return {};
    }

    Checked<void> Bindings::bind(std::string_view key, std::string_view command) {
        auto parsed = parse_key(key);
        if (!parsed)
            return std::unexpected(parsed.error());
        if (command.size() > max_line)
            return std::unexpected(Failure{Code::Limit, max_line, command.size() - max_line});
        if (std::ranges::all_of(command, [](unsigned char byte) { return byte == ' ' || (byte >= '\t' && byte <= '\r'); }))
            return unbind(parsed->name);
        command = trim(command);
        if (!valid_utf8(command) || std::ranges::any_of(command, [](unsigned char byte) { return byte < 32 && byte != '\t'; }))
            return std::unexpected(Failure{Code::Arguments});
        auto& state = *state_;
        auto existing =
            std::ranges::find_if(state.definitions, [&](const auto& definition) { return definition.text.key == parsed->name; });
        if ((existing == state.definitions.end() && state.definitions.size() == binding_limit) ||
            state.next_source > std::numeric_limits<std::uint32_t>::max())
            return std::unexpected(Failure{Code::Limit});
        State::Definition definition{{parsed->name, std::string{command}}, std::move(*parsed), {}, state.next_source};
        definition.quarantined = state.trigger_down(definition);
        auto expanded = chords(definition.key);
        definition.registrations.reserve(expanded.size());
        auto old_release = existing != state.definitions.end() && existing->active ? std::optional{State::up(*existing)} : std::nullopt;
        if (old_release)
            state.releases.reserve(state.releases.size() + 1);
        try {
            for (auto& chord : expanded)
                definition.registrations.push_back(
                    state.mapper.bind_button(std::move(chord), Actions::Id{static_cast<std::uint32_t>(definition.source)})
                );
        } catch (...) {
            for (const auto registration : definition.registrations)
                static_cast<void>(state.mapper.unbind(registration));
            throw;
        }
        if (existing != state.definitions.end()) {
            if (old_release)
                state.releases.push_back(std::move(*old_release));
            for (const auto registration : existing->registrations)
                static_cast<void>(state.mapper.unbind(registration));
            *existing = std::move(definition);
        } else
            state.definitions.push_back(std::move(definition));
        ++state.next_source;
        return {};
    }

    Checked<void> Bindings::unbind(std::string_view key) {
        const auto parsed = parse_key(key);
        if (!parsed)
            return std::unexpected(parsed.error());
        auto& state = *state_;
        const auto found =
            std::ranges::find_if(state.definitions, [&](const auto& definition) { return definition.text.key == parsed->name; });
        if (found != state.definitions.end()) {
            state.retire(*found, state.releases);
            for (const auto registration : found->registrations)
                static_cast<void>(state.mapper.unbind(registration));
            state.definitions.erase(found);
        }
        return {};
    }

    void Bindings::clear() {
        for (auto& definition : state_->definitions) {
            state_->retire(definition, state_->releases);
            for (const auto registration : definition.registrations)
                static_cast<void>(state_->mapper.unbind(registration));
        }
        state_->definitions.clear();
    }

    std::optional<std::string> Bindings::lookup(std::string_view key) const {
        const auto parsed = parse_key(key);
        if (!parsed)
            return {};
        const auto found =
            std::ranges::find_if(state_->definitions, [&](const auto& definition) { return definition.text.key == parsed->name; });
        return found == state_->definitions.end() ? std::nullopt : std::optional{found->text.command};
    }

    std::vector<KeyBinding> Bindings::definitions() const {
        std::vector<KeyBinding> result;
        for (const auto& definition : state_->definitions)
            result.push_back(definition.text);
        std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) { return left.key < right.key; });
        return result;
    }

    std::vector<std::string> Bindings::keys() const {
        std::vector<std::string> result;
        for (const auto& key : catalogue())
            result.push_back(key.name);
        std::sort(result.begin(), result.end());
        return result;
    }

    std::vector<BindingEvent> Bindings::handle(std::span<const Events::Record> records, bool admitted) {
        auto& state = *state_;
        std::vector<BindingEvent> result;
        if (!admitted) {
            state.release_all(result);
            state.wheel.clear();
        }
        for (const auto& record : records) {
            const bool selected = admitted && record.to_gameplay && !record.ui_consumed;
            if (const auto* button = std::get_if<Events::Button>(&record.data)) {
                const auto control = normalized(record, *button);
                if (!control)
                    continue;
                if (!selected)
                    state.release_all(result);
                const auto changed = state.physical_button(record, *control, button->phase != Events::ButtonPhase::Release);
                state.evaluate(
                    selected && button->phase == Events::ButtonPhase::Press,
                    !selected || (changed && button->phase == Events::ButtonPhase::Repeat), result
                );
            } else if (
                const auto* scroll = std::get_if<Events::Scroll>(&record.data); scroll && record.device_kind == Input::DeviceKind::Mouse
            ) {
                if (!selected || !std::isfinite(scroll->x) || !std::isfinite(scroll->y)) {
                    if (!selected)
                        state.release_all(result);
                    state.wheel.erase(record.device);
                    continue;
                }
                auto& [x, y] = state.wheel[record.device];
                x += scroll->x;
                y += scroll->y;
                if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > 1024 || std::abs(y) > 1024) {
                    state.wheel.erase(record.device);
                    throw std::length_error("Console wheel input exceeds 1024 notches per record");
                }
                const auto axis = [&](double& value, Input::ControlId positive, Input::ControlId negative) {
                    while (value >= 1 || value <= -1) {
                        const bool forwards = value >= 1;
                        state.notch(forwards ? positive : negative, selected, result);
                        value += forwards ? -1 : 1;
                    }
                };
                axis(y, wheel_up, wheel_down);
                axis(x, wheel_right, wheel_left);
            }
        }
        return result;
    }

    std::vector<BindingEvent> Bindings::release() {
        std::vector<BindingEvent> result;
        state_->release_all(result);
        state_->wheel.clear();
        return result;
    }

    std::vector<BindingEvent> Bindings::take_releases() {
        return std::exchange(state_->releases, {});
    }

    std::string Bindings::export_bindings() const {
        std::string result;
        for (const auto& definition : definitions())
            result += "bind " + quote_binding(definition.key) + " " + quote_binding(definition.command) + '\n';
        return result;
    }
}
