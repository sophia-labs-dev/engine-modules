#include <cheryl/tools/console/bindings.h>
#include <cheryl/tools/console/parser.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace CE::Tools::Console {
    namespace {
        namespace Input = CE::Input;
        namespace Events = Input::Events;
        using K = Input::KeyboardKey;
        using Presentation::BindingEvent;
        using Presentation::Bindings;
        constexpr auto press = Events::ButtonPhase::Press, up = Events::ButtonPhase::Release;

        Events::Record key(K value, Events::ButtonPhase phase = press, Input::DeviceId device = 19) {
            return {
                0,
                {},
                device,
                Input::DeviceKind::Keyboard,
                Events::Button{Input::control_id(value), phase, Input::Modifiers::None, -1, -1, value}
            };
        }

        Events::Record mouse(Input::MouseButton value, Events::ButtonPhase phase = press) {
            return {
                0,
                {},
                42,
                Input::DeviceKind::Mouse,
                Events::Button{Input::control_id(value), phase, Input::Modifiers::None, -1, -1, K::Unknown, value}
            };
        }

        Events::Record wheel(double y, double x = 0) {
            return {0, {}, 42, Input::DeviceKind::Mouse, Events::Scroll{x, y}};
        }

        std::vector<BindingEvent> send(Bindings& bindings, std::initializer_list<Events::Record> records, bool admitted = true) {
            return bindings.handle(std::span{records.begin(), records.size()}, admitted);
        }

        void event(const BindingEvent& actual, std::string_view command, bool released = false) {
            EXPECT_EQ(actual.command, command);
            EXPECT_EQ(actual.released, released);
            EXPECT_NE(actual.source, 0u);
        }

        void failure(Checked<void> result, Code expected) {
            ASSERT_FALSE(result);
            EXPECT_EQ(result.error().code, expected);
        }
    }

    TEST(ConsoleBindings, NamesAndLimits) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("control + leftshift + k", "+first"));
        EXPECT_EQ(bindings.lookup("LSHIFT+CTRL+K"), "+first");
        ASSERT_TRUE(bindings.bind("CTRL++", "echo plus"));
        EXPECT_EQ(bindings.lookup("CTRL+PLUS"), "echo plus");
        for (const auto* name : {"A",   "9",      "'",      ",",       "-",        ".",      "/",      ";",     "=",         "[",
                                 "\\",  "]",      "`",      "!",       "SPACE",    "ESCAPE", "ENTER",  "TAB",   "BACKSPACE", "UPARROW",
                                 "F25", "MOUSE8", "KP_INS", "KP_PLUS", "MWHEELUP", "RALT",   "LSUPER", "PAD_A", "PAD_GUIDE"}) {
            ASSERT_TRUE(bindings.bind(name, "echo supported")) << name;
            EXPECT_EQ(bindings.lookup(name), "echo supported") << name;
        }
        failure(bindings.bind("A+A", "echo invalid"), Code::Arguments);
        failure(bindings.bind("CTRL+LCTRL+K", "echo invalid"), Code::Arguments);
        failure(bindings.bind("SHIFT+RSHIFT+K", "echo invalid"), Code::Arguments);
        failure(bindings.bind("F26", "echo invalid"), Code::Arguments);
        failure(bindings.bind("A+B+C+D+E+F+G+H+I", "echo invalid"), Code::Limit);
        failure(bindings.bind("A", std::string(max_line + 1, 'a')), Code::Limit);
        failure(bindings.bind("A", "\x01"), Code::Arguments);
        const auto canonical = Bindings::canonical_key("rightcontrol + k");
        ASSERT_TRUE(canonical);
        EXPECT_EQ(*canonical, "RCTRL+K");
        EXPECT_FALSE(Bindings::canonical_key("unknown"));
        EXPECT_EQ(Bindings::key_name(K::GraveAccent), "`");
        EXPECT_EQ(Bindings::key_name(K::LeftControl), "LCTRL");
        EXPECT_TRUE(Bindings::key_name(K::Unknown).empty());
        EXPECT_FALSE(bindings.lookup("not-a-key"));
        EXPECT_FALSE(bindings.unbind("not-a-key"));
        Bindings full;
        const auto names = full.keys();
        ASSERT_GE(names.size(), 129u);
        for (std::size_t index = 0; index < 128; ++index)
            ASSERT_TRUE(full.bind(names[index], "echo full"));
        failure(full.bind(names[128], "echo overflow"), Code::Limit);
        EXPECT_TRUE(full.bind(names[0], "echo replacement"));
        EXPECT_EQ(full.definitions().size(), 128u);
    }

    TEST(ConsoleBindings, ChordSpecificityAndEitherSide) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("K", "+plain"));
        ASSERT_TRUE(bindings.bind("CTRL+K", "+control"));
        ASSERT_TRUE(bindings.bind("LCTRL+K", "+left"));
        EXPECT_TRUE(send(bindings, {key(K::RightControl)}).empty());
        auto events = send(bindings, {key(K::K)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "+control");
        events = send(bindings, {key(K::RightControl, up)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-control", true);
        EXPECT_TRUE(send(bindings, {key(K::K, Events::ButtonPhase::Repeat)}).empty());
        EXPECT_TRUE(send(bindings, {key(K::K, up)}).empty());
        events = send(bindings, {key(K::LeftControl), key(K::LeftShift), key(K::K)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "+left");
        events = send(bindings, {key(K::K, up)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-left", true);
    }

    TEST(ConsoleBindings, ChordsCompleteInEitherOrderAndUpgrade) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("K", "+plain"));
        ASSERT_TRUE(bindings.bind("CTRL+K", "+modified"));
        auto events = send(bindings, {key(K::K), key(K::LeftControl)});
        ASSERT_EQ(events.size(), 3u);
        event(events[0], "+plain");
        event(events[1], "-plain", true);
        event(events[2], "+modified");
        events = send(bindings, {key(K::LeftControl, up)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-modified", true);
        EXPECT_TRUE(send(bindings, {key(K::A)}).empty());
        EXPECT_TRUE(send(bindings, {key(K::K, up)}).empty());
        ASSERT_TRUE(bindings.bind("W+A", "+diagonal"));
        events = send(bindings, {key(K::A, up), key(K::A), key(K::W)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "+diagonal");
    }

    TEST(ConsoleBindings, OrderedTapsAndRepeat) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("A", "+first; echo held"));
        ASSERT_TRUE(bindings.bind("B", "second"));
        auto events = send(
            bindings, {key(K::A), key(K::A, Events::ButtonPhase::Repeat), key(K::B), key(K::A, up), key(K::B, up), key(K::A), key(K::A, up)}
        );
        ASSERT_EQ(events.size(), 6u);
        event(events[0], "+first; echo held");
        event(events[1], "second");
        event(events[2], "-first; echo held", true);
        event(events[3], "second", true);
        event(events[4], "+first; echo held");
        event(events[5], "-first; echo held", true);
        EXPECT_EQ(events[0].source, events[2].source);
        EXPECT_EQ(events[0].source, events[4].source);
        EXPECT_TRUE(send(bindings, {key(K::B, Events::ButtonPhase::Repeat)}).empty());
        EXPECT_TRUE(send(bindings, {key(K::B)}).empty());
        EXPECT_TRUE(send(bindings, {key(K::B, up)}).empty());
        events = send(bindings, {key(K::B)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "second");
    }

    TEST(ConsoleBindings, AlternativePhysicalSourcesStayHeld) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("W", "+forward"));
        auto events = send(bindings, {key(K::W, press, 19), key(K::W, press, 83)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "+forward");
        const auto source = events[0].source;
        EXPECT_TRUE(send(bindings, {key(K::W, up, 19)}).empty());
        events = send(bindings, {key(K::W, up, 83)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-forward", true);
        EXPECT_EQ(events[0].source, source);
        ASSERT_TRUE(bindings.bind("UPARROW", "+forward"));
        events = send(bindings, {key(K::W), key(K::Up)});
        ASSERT_EQ(events.size(), 2u);
        EXPECT_NE(events[0].source, events[1].source);
    }

    TEST(ConsoleBindings, RebindUnbindAndClearReleaseOldPlan) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("A", "+old"));
        auto events = send(bindings, {key(K::A)});
        ASSERT_EQ(events.size(), 1u);
        const auto old_source = events[0].source;
        ASSERT_TRUE(bindings.bind("A", "+new"));
        events = bindings.take_releases();
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-old", true);
        EXPECT_EQ(events[0].source, old_source);
        EXPECT_TRUE(bindings.take_releases().empty());
        EXPECT_TRUE(send(bindings, {key(K::B), key(K::A, Events::ButtonPhase::Repeat), key(K::A, up)}).empty());
        events = send(bindings, {key(K::A)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "+new");
        EXPECT_NE(events[0].source, old_source);
        ASSERT_TRUE(bindings.unbind("A"));
        events = bindings.take_releases();
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-new", true);
        ASSERT_TRUE(bindings.bind("B", "alias_body"));
        EXPECT_TRUE(send(bindings, {key(K::B, up)}).empty());
        events = send(bindings, {key(K::B)});
        ASSERT_EQ(events.size(), 1u);
        bindings.clear();
        events = bindings.take_releases();
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "alias_body", true);
        EXPECT_TRUE(bindings.definitions().empty());
    }

    TEST(ConsoleBindings, TrimmedBodyAndEmptyUnbind) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("W", " \t +forward \t "));
        EXPECT_EQ(bindings.lookup("W"), "+forward");
        auto events = send(bindings, {key(K::W)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "+forward");
        events = send(bindings, {key(K::W, up)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-forward", true);
        ASSERT_TRUE(bindings.bind("W", "+again"));
        events = send(bindings, {key(K::W)});
        ASSERT_EQ(events.size(), 1u);
        ASSERT_TRUE(bindings.bind("W", ""));
        EXPECT_FALSE(bindings.lookup("W"));
        events = bindings.take_releases();
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-again", true);
        ASSERT_TRUE(bindings.bind("A", "echo text"));
        ASSERT_TRUE(bindings.bind("A", " \t\r\n"));
        EXPECT_FALSE(bindings.lookup("A"));
    }

    TEST(ConsoleBindings, FocusLossQuarantinesUntilFreshTrigger) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("CTRL+K", "+hold"));
        auto events = send(bindings, {key(K::LeftControl), key(K::K)});
        ASSERT_EQ(events.size(), 1u);
        events = send(bindings, {}, false);
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-hold", true);
        EXPECT_TRUE(send(bindings, {key(K::K, Events::ButtonPhase::Repeat), key(K::LeftControl, up), key(K::LeftControl)}).empty());
        EXPECT_TRUE(send(bindings, {key(K::K, up)}).empty());
        events = send(bindings, {key(K::K)});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "+hold");
        auto blocked = key(K::B);
        blocked.ui_consumed = true;
        events = send(bindings, {blocked});
        ASSERT_EQ(events.size(), 1u);
        event(events[0], "-hold", true);
        EXPECT_TRUE(bindings.release().empty());
        EXPECT_TRUE(send(bindings, {key(K::K, up)}, false).empty());
        events = send(bindings, {key(K::K)});
        ASSERT_EQ(events.size(), 1u);
        events = bindings.release();
        ASSERT_EQ(events.size(), 1u);
        EXPECT_TRUE(bindings.release().empty());
    }

    TEST(ConsoleBindings, MouseModifiersAndWheelFractions) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("LCTRL+MOUSE1", "+attack"));
        auto events = send(bindings, {key(K::LeftControl), mouse(Input::MouseButton::Left), mouse(Input::MouseButton::Left, up)});
        ASSERT_EQ(events.size(), 2u);
        event(events[0], "+attack");
        event(events[1], "-attack", true);
        ASSERT_TRUE(bindings.bind("MWHEELUP", "+jump"));
        ASSERT_TRUE(bindings.bind("MWHEELLEFT", "left"));
        EXPECT_TRUE(send(bindings, {wheel(0.25), wheel(0.5)}).empty());
        events = send(bindings, {wheel(0.25)});
        ASSERT_EQ(events.size(), 2u);
        event(events[0], "+jump");
        event(events[1], "-jump", true);
        EXPECT_EQ(events[0].source, events[1].source);
        events = send(bindings, {wheel(2, -1)});
        ASSERT_EQ(events.size(), 6u);
        event(events[4], "left");
        event(events[5], "left", true);
        EXPECT_TRUE(send(bindings, {wheel(0.75)}, false).empty());
        EXPECT_TRUE(send(bindings, {wheel(0.25)}).empty());
        EXPECT_TRUE(send(bindings, {wheel(std::numeric_limits<double>::infinity())}).empty());
        EXPECT_THROW(static_cast<void>(send(bindings, {wheel(1025)})), std::length_error);
    }

    TEST(ConsoleBindings, ExportRoundTrip) {
        Bindings bindings;
        ASSERT_TRUE(bindings.bind("semicolon", "echo \"first; second\"; echo C:\\path"));
        ASSERT_TRUE(bindings.bind("RCTRL+F25", "+alias"));
        ASSERT_TRUE(bindings.bind("\\", "echo backslash"));
        Bindings restored;
        auto text = bindings.export_bindings();
        while (!text.empty()) {
            const auto newline = text.find('\n');
            const auto parsed = parse(text.substr(0, newline));
            ASSERT_TRUE(parsed);
            ASSERT_EQ(parsed->tokens.size(), 3u);
            EXPECT_EQ(parsed->tokens[0].text, "bind");
            ASSERT_TRUE(restored.bind(parsed->tokens[1].text, parsed->tokens[2].text));
            text.erase(0, newline + 1);
        }
        const auto expected = bindings.definitions(), actual = restored.definitions();
        ASSERT_EQ(actual.size(), expected.size());
        for (std::size_t index = 0; index < actual.size(); ++index) {
            EXPECT_EQ(actual[index].key, expected[index].key);
            EXPECT_EQ(actual[index].command, expected[index].command);
        }
        EXPECT_EQ(restored.export_bindings(), bindings.export_bindings());
    }
}
