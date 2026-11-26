#include <cheryl/tools/console/input.h>
#include <cheryl/tools/console/model.h>
#include <cheryl/tools/console/view.h>
#include <text/font-service.h>
#include <ui/rmlui/session.h>
#include <internals/exceptions.h>

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Elements/ElementFormControlTextArea.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <exception>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace CE::Tools::Console {
    namespace {
        using namespace CE::Input;
        namespace Events = CE::Input::Events;
        constexpr auto press = Events::ButtonPhase::Press;
        constexpr auto release = Events::ButtonPhase::Release;

        class Source final : public CE::Input::System {
            Actions::Bindings bindings_;
        public:
            void initialize(CE::Platform::Window&) override {}
            void poll() override {}
            void deinitialize() override {}
            Actions::Bindings& bindings() override { return bindings_; }
            DeviceId keyboard_id() const override { return 1; }
            DeviceId mouse_id() const override { return 2; }
            DeviceId gamepad_id() const override { return 3; }
            bool supports(Capture::Channel) const override { return true; }
            bool supports_focus() const override { return true; }
            auto emit(std::initializer_list<Events::Payload> payloads) {
                begin_input_poll();
                for (const auto& payload : payloads) {
                    const auto* button = std::get_if<Events::Button>(&payload);
                    const bool mouse = std::holds_alternative<Events::Pointer>(payload) || std::holds_alternative<Events::Scroll>(payload) ||
                        (button && button->mouse_button != MouseButton::Unknown);
                    capture_buffer().record(mouse ? mouse_id() : keyboard_id(),
                        mouse ? DeviceKind::Mouse : DeviceKind::Keyboard, payload);
                }
                return publish_input();
            }
        };

        Events::Button key(KeyboardKey identity, Events::ButtonPhase phase = press,
                           Modifiers modifiers = Modifiers::None) {
            return {control_id(identity), phase, modifiers, -1, -1, identity};
        }

        Events::Button mouse(Events::Pointer position, Events::ButtonPhase phase = press) {
            return {control_id(MouseButton::Left), phase, Modifiers::None,
                -1, -1, KeyboardKey::Unknown, MouseButton::Left, position};
        }

        template<class Control>
        std::string selection(const Control& control) {
            Rml::String text;
            control.GetSelection(nullptr, nullptr, &text);
            return text;
        }

        struct Clipboard {
            std::string text;
            unsigned reads = 0, writes = 0;

            CE::UI::RmlUi::SessionOptions options() {
                CE::UI::RmlUi::SessionOptions result;
                result.clipboard = {
                    [this] { ++reads; return text; },
                    [this](const std::string& value) { ++writes; text = value; }
                };
                return result;
            }
        };

        class Connection final : public Presentation::Connection {
            Authority authority_;
            Registry registry_;
            Context context_ = authority_.issue(0);
            CE::Tools::Console::Session session_{context_};
        public:
            Registry& registry() noexcept override { return registry_; }
            Context context() const noexcept override { return context_; }
            CE::Tools::Console::Session& session() noexcept override { return session_; }
            std::string scope() const override { return "input regression"; }
            void close() noexcept override { session_.close(); }
        };

        struct Fixture {
            Source source;
            CE::Text::FontService fonts;
            CE::UI::RmlUi::Session session{source, fonts, 7};
            Presentation::Model model{std::make_shared<Connection>()};
            Presentation::View view{session, model};
            Presentation::Input input;

            explicit Fixture(Presentation::InputOptions options = {}, Presentation::ViewOptions view_options = {},
                             CE::UI::RmlUi::SessionOptions session_options = {})
                : session(source, fonts, 7, std::move(session_options)),
                  view(session, model, std::move(view_options)), input(session, view, options) {
                session.set_view({1000, 800}, {1000, 800});
            }
            ~Fixture() { input.retire(); }
            bool send(std::initializer_list<Events::Payload> payloads) {
                return input.handle_input(source.emit(payloads)->records);
            }
            auto& field() {
                return dynamic_cast<Rml::ElementFormControlInput&>(
                    *session.context().GetDocument(0)->GetElementById("console-command"));
            }
            auto& output() {
                return dynamic_cast<Rml::ElementFormControlTextArea&>(
                    *session.context().GetDocument(0)->GetElementById("console-output"));
            }
            bool shortcut(KeyboardKey identity, Modifiers modifiers = Modifiers::Control) {
                return send({key(identity, press, modifiers), key(identity, release)});
            }
        };

        std::vector<Rml::ElementText*> text_layers(Rml::Element& output) {
            std::vector<Rml::ElementText*> result;
            for (int index = 0; index < output.GetNumChildren(true); ++index)
                if (auto* text = dynamic_cast<Rml::ElementText*>(output.GetChild(index)))
                    result.push_back(text);
            return result;
        }

        void expect_native_positions(const std::vector<Rml::ElementText*>& layers) {
            ASSERT_EQ(layers.size(), 8u);
            const auto& native = layers.front()->GetLines();
            std::size_t copied = 0;
            for (std::size_t index = 1; index + 1 < layers.size(); ++index) {
                EXPECT_EQ(layers[index]->GetRelativeOffset(Rml::BoxArea::Border), layers.front()->GetRelativeOffset(Rml::BoxArea::Border));
                for (const auto& line : layers[index]->GetLines()) {
                    EXPECT_EQ(
                        std::count_if(
                            native.begin(), native.end(),
                            [&](const auto& original) { return original.text == line.text && original.position == line.position; }
                        ),
                        1
                    );
                    ++copied;
                }
            }
            EXPECT_EQ(copied, native.size());
        }
    }

    TEST(ConsoleInput, ViewRejectsClosedSession) {
        Source source;
        CE::Text::FontService fonts;
        CE::UI::RmlUi::Session session(source, fonts, 7);
        Presentation::Model model{std::make_shared<Connection>()};
        session.close_after_quiescence();
        EXPECT_THROW(static_cast<void>(Presentation::View(session, model)), CE::Exceptions::failed_operation);
    }

    TEST(ConsoleInput, DefaultShiftRepeatReleaseAndUnrelatedText) {
        Fixture fixture;
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_TRUE(fixture.send({}));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent)}));
        EXPECT_TRUE(fixture.view.visible());
        EXPECT_TRUE(fixture.session.owns_keyboard_focus());
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent, Events::ButtonPhase::Repeat),
            Events::Text{U'~', KeyboardKey::GraveAccent}, key(KeyboardKey::GraveAccent, release)}));
        EXPECT_TRUE(fixture.view.visible());
        EXPECT_TRUE(fixture.field().GetValue().empty());
        EXPECT_FALSE(fixture.send({Events::Text{U'`'}, Events::Text{U'~'}, Events::Text{U'x'}}));
        EXPECT_EQ(fixture.field().GetValue(), "`~x");
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent, press, Modifiers::Shift),
            Events::Text{U'~', KeyboardKey::GraveAccent}, key(KeyboardKey::GraveAccent, release)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_FALSE(fixture.session.owns_keyboard_focus());
        EXPECT_TRUE(fixture.send({}));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent, press, Modifiers::Shift)}));
        EXPECT_TRUE(fixture.view.visible());
    }

    TEST(ConsoleInput, HiddenBindingsRunAfterArbitration) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind F8 \"echo binding-ran\""));
        ASSERT_TRUE(fixture.model.submit("clear"));
        EXPECT_TRUE(fixture.send({key(KeyboardKey::F8)}));
        fixture.model.pump();
        EXPECT_NE(fixture.model.text().find("binding-ran"), std::string::npos);
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_TRUE(fixture.send({key(KeyboardKey::F8, release)}));
    }

    TEST(ConsoleInput, ToggleBatchVetoesEarlierBindingPress) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind F8 \"echo binding-ran\""));
        ASSERT_TRUE(fixture.model.submit("clear"));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::F8), key(KeyboardKey::GraveAccent)}));
        fixture.model.pump();
        EXPECT_TRUE(fixture.view.visible());
        EXPECT_EQ(fixture.model.text().find("binding-ran"), std::string::npos);
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent, release), key(KeyboardKey::GraveAccent), key(KeyboardKey::F8, release)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_TRUE(fixture.send({}));
        EXPECT_TRUE(fixture.send({key(KeyboardKey::F8)}));
        fixture.model.pump();
        EXPECT_NE(fixture.model.text().find("binding-ran"), std::string::npos);
    }

    TEST(ConsoleInput, BoundToggleOpensAndClosesOnce) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind F8 toggleconsole"));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::F8)}));
        EXPECT_TRUE(fixture.view.visible());
        EXPECT_TRUE(fixture.session.owns_keyboard_focus());
        EXPECT_TRUE(fixture.input.transitioned());
        const auto activity = fixture.view.activity();
        fixture.view.update();
        EXPECT_EQ(fixture.view.activity(), activity);
        EXPECT_TRUE(fixture.view.visible());
        EXPECT_FALSE(fixture.send({key(KeyboardKey::F8, release)}));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::F8)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_FALSE(fixture.session.owns_keyboard_focus());
        EXPECT_TRUE(fixture.input.transitioned());
        EXPECT_FALSE(fixture.send({key(KeyboardKey::F8, release)}));
        EXPECT_TRUE(fixture.send({}));
        ASSERT_TRUE(fixture.model.submit("toggleconsole"));
        fixture.view.update();
        EXPECT_TRUE(fixture.view.visible());
        const auto typed_activity = fixture.view.activity();
        fixture.view.update();
        EXPECT_EQ(fixture.view.activity(), typed_activity);
    }

    TEST(ConsoleInput, FocusTakeoverReleasesBoundAlias) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("alias +hold \"echo held\"; alias -hold \"echo released\"; bind F8 +hold"));
        ASSERT_TRUE(fixture.model.submit("clear"));
        EXPECT_TRUE(fixture.send({key(KeyboardKey::F8)}));
        fixture.model.pump();
        EXPECT_NE(fixture.model.text().find("held"), std::string::npos);
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent)}));
        fixture.model.pump();
        EXPECT_TRUE(fixture.view.visible());
        EXPECT_NE(fixture.model.text().find("released"), std::string::npos);
    }

    TEST(ConsoleInput, UnboundGraveDoesNotToggle) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("unbind BACKQUOTE"));
        EXPECT_TRUE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_FALSE(fixture.session.owns_keyboard_focus());
        ASSERT_TRUE(fixture.model.submit("unbindall"));
        EXPECT_TRUE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        EXPECT_FALSE(fixture.view.visible());
    }

    TEST(ConsoleInput, ReboundGraveRunsItsCommand) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind BACKQUOTE \"echo rebound\""));
        ASSERT_TRUE(fixture.model.submit("clear"));
        EXPECT_TRUE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        fixture.model.pump();
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_NE(fixture.model.text().find("rebound"), std::string::npos);
    }

    TEST(ConsoleInput, BoundToggleVetoesEarlierConsoleEnter) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind F8 toggleconsole"));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        ASSERT_TRUE(fixture.view.visible());
        fixture.field().SetValue("echo should-not-run");
        const auto history = fixture.model.history().size();
        EXPECT_FALSE(fixture.send({key(KeyboardKey::Enter), key(KeyboardKey::F8)}));
        fixture.model.pump();
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_EQ(fixture.model.history().size(), history);
        EXPECT_EQ(fixture.model.text().find("should-not-run"), std::string::npos);
        EXPECT_EQ(fixture.field().GetValue(), "echo should-not-run");
    }

    TEST(ConsoleInput, WheelToggleUsesWholeRecordParity) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind MWHEELUP toggleconsole"));
        EXPECT_FALSE(fixture.send({Events::Scroll{0, 2}}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_FALSE(fixture.session.owns_keyboard_focus());
        EXPECT_TRUE(fixture.input.transitioned());
        EXPECT_FALSE(fixture.send({Events::Scroll{0, 1}}));
        EXPECT_TRUE(fixture.view.visible());
        EXPECT_FALSE(fixture.send({Events::Scroll{0, 1}}));
        EXPECT_FALSE(fixture.view.visible());
    }

    TEST(ConsoleInput, SuggestionsStayInOneScrollableColumn) {
        Fixture fixture;
        for (unsigned index = 0; index < 24; ++index)
            ASSERT_TRUE(fixture.model.submit("alias suggestion_" + std::to_string(index) + " \"echo selected\""));
        const auto matches = fixture.model.suggestions("sug");
        ASSERT_EQ(matches.size(), Presentation::Model::suggestion_count);
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        EXPECT_FALSE(fixture.send({Events::Text{U's'}, Events::Text{U'u'}, Events::Text{U'g'}}));
        auto* candidates = fixture.session.context().GetDocument(0)->GetElementById("console-suggestions");
        ASSERT_NE(candidates, nullptr);
        ASSERT_EQ(static_cast<std::size_t>(candidates->GetNumChildren()), matches.size());
        for (const auto size : {Rml::Vector2i{1000, 800}, Rml::Vector2i{480, 300}, Rml::Vector2i{480, 220}}) {
            fixture.session.set_view({size.x, size.y}, {size.x, size.y});
            ASSERT_TRUE(fixture.session.context().Update());
            fixture.view.update();
            ASSERT_TRUE(fixture.session.context().Update());
            EXPECT_LE(candidates->GetOffsetHeight(), 220);
            EXPECT_GT(candidates->GetScrollHeight(), candidates->GetClientHeight());
            EXPECT_LE(candidates->GetScrollWidth(), candidates->GetClientWidth());
            EXPECT_GE(candidates->GetAbsoluteOffset().y, 0);
            EXPECT_LE(candidates->GetAbsoluteOffset().y + candidates->GetOffsetHeight(), size.y);
            for (int index = 1; index < candidates->GetNumChildren(); ++index) {
                auto* previous = candidates->GetChild(index - 1);
                auto* current = candidates->GetChild(index);
                EXPECT_FLOAT_EQ(current->GetAbsoluteOffset().x, previous->GetAbsoluteOffset().x);
                EXPECT_GE(current->GetAbsoluteOffset().y, previous->GetAbsoluteOffset().y + previous->GetOffsetHeight());
            }
        }
        for (std::size_t index = 0; index < matches.size(); ++index) {
            EXPECT_FALSE(fixture.send({key(KeyboardKey::Down), key(KeyboardKey::Down, release)}));
            fixture.view.update();
        }
        EXPECT_GT(candidates->GetScrollTop(), 0);
        EXPECT_EQ(fixture.field().GetValue(), fixture.model.complete("sug", matches.back()));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::Escape), key(KeyboardKey::Escape, release)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_EQ(candidates->GetNumChildren(), 0);
    }

    TEST(ConsoleInput, CustomDocumentNeedsOnlyOutputPromptAndSuggestions) {
        Presentation::ViewOptions options;
        options.document = R"rml(<rml><head><style>
            body { width: 600px; height: 400px; }
            #console-output { height: 300px; }
            #console-command { width: 550px; height: 25px; }
            </style></head><body><div id="console-output"></div>
            <input id="console-command" type="text" /><div id="console-suggestions"></div>
            </body></rml>)rml";
        Fixture fixture({}, std::move(options));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent)}));
        ASSERT_TRUE(fixture.view.visible());
        EXPECT_TRUE(fixture.session.owns_keyboard_focus());
        EXPECT_TRUE(fixture.field().GetValue().empty());
        EXPECT_FALSE(fixture.send({Events::Text{U'e'}, Events::Text{U'c'}, Events::Text{U'h'}, Events::Text{U'o'}}));
        EXPECT_EQ(fixture.field().GetValue(), "echo");
        EXPECT_FALSE(fixture.send({key(KeyboardKey::Escape)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_FALSE(fixture.session.owns_keyboard_focus());
    }

    TEST(ConsoleInput, LogFillsAvailablePanelAndResizes) {
        Fixture fixture;
        fixture.view.open();
        for (const auto dimensions : {CE::Platform::Dimensions<int>{1000, 800}, CE::Platform::Dimensions<int>{700, 500}}) {
            fixture.session.set_view(dimensions, {dimensions.width, dimensions.height});
            static_cast<void>(fixture.session.record());
            auto* document = fixture.session.context().GetDocument(0);
            const auto panel_width = document->GetClientWidth();
            const auto panel_height = document->GetClientHeight();
            EXPECT_GT(fixture.output().GetOffsetWidth(), panel_width - 20);
            EXPECT_GT(fixture.output().GetOffsetHeight(), panel_height - 90);
            EXPECT_LT(fixture.output().GetOffsetWidth(), panel_width);
            EXPECT_LT(fixture.output().GetOffsetHeight(), panel_height);
        }
    }

    TEST(ConsoleInput, PromptClipboardUsesSelectionAndCaret) {
        Clipboard clipboard;
        Fixture fixture({}, {}, clipboard.options());
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        auto& field = fixture.field();
        const std::string original = "echo caf\xc3\xa9 tail";
        field.SetValue(original);
        ASSERT_TRUE(fixture.session.context().Update());
        const auto corner = field.GetAbsoluteOffset();
        const Events::Pointer start{corner.x + 5, corner.y + 12};
        const Events::Pointer finish{corner.x + 65, corner.y + 12};
        EXPECT_FALSE(fixture.send({mouse(start), finish, mouse(finish, release)}));
        EXPECT_EQ(fixture.session.context().GetFocusElement(), &field);
        const auto highlighted = selection(field);
        ASSERT_FALSE(highlighted.empty());
        EXPECT_NE(highlighted, original);
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::C));
        EXPECT_EQ(clipboard.text, highlighted);
        EXPECT_EQ(selection(field), highlighted);
        field.SetSelectionRange(5, 5);
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::End, Modifiers::Control | Modifiers::Shift));
        EXPECT_EQ(selection(field), "caf\xc3\xa9 tail");
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::C));
        EXPECT_EQ(clipboard.text, "caf\xc3\xa9 tail");
        EXPECT_EQ(field.GetValue(), original);

        EXPECT_FALSE(fixture.shortcut(KeyboardKey::A));
        EXPECT_EQ(selection(field), original);
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::C));
        EXPECT_EQ(clipboard.text, original);
        field.SetSelectionRange(5, 9);
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::X));
        EXPECT_EQ(clipboard.text, "caf\xc3\xa9");
        EXPECT_EQ(field.GetValue(), "echo  tail");
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::V));
        EXPECT_EQ(field.GetValue(), original);
        int begin = -1, end = -1;
        field.GetSelection(&begin, &end, nullptr);
        EXPECT_EQ(begin, 9);
        EXPECT_EQ(end, 9);

        field.SetSelectionRange(5, 9);
        clipboard.text = "route";
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::V));
        EXPECT_EQ(field.GetValue(), "echo route tail");
        field.GetSelection(&begin, &end, nullptr);
        EXPECT_EQ(begin, 10);
        EXPECT_EQ(end, 10);
        clipboard.text = "+";
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::Insert, Modifiers::Shift));
        EXPECT_EQ(field.GetValue(), "echo route+ tail");
        EXPECT_TRUE(fixture.model.history().empty());
    }

    TEST(ConsoleInput, MultilinePasteNeverExecutesCommands) {
        Clipboard clipboard;
        clipboard.text = "echo first\r\necho second\n";
        Fixture fixture({}, {}, clipboard.options());
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        const auto output = fixture.model.text();
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::V));
        EXPECT_EQ(fixture.field().GetValue(), "echo firstecho second");
        fixture.model.pump();
        EXPECT_TRUE(fixture.model.history().empty());
        EXPECT_EQ(fixture.model.text(), output);
        EXPECT_EQ(clipboard.reads, 1u);
    }

    TEST(ConsoleInput, PasteEnforcesUtf8ByteLimit) {
        Clipboard clipboard;
        Fixture fixture({}, {}, clipboard.options());
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        const std::string prefix(Presentation::Model::command_bytes - 1, 'a');
        clipboard.text = prefix + "\xc3\xa9" "Z";
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::V));
        EXPECT_EQ(fixture.field().GetValue(), prefix);

        EXPECT_FALSE(fixture.shortcut(KeyboardKey::A));
        const std::string exact = std::string(Presentation::Model::command_bytes - 2, 'b') + "\xc3\xa9";
        clipboard.text = exact + "Z";
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::V));
        EXPECT_EQ(fixture.field().GetValue(), exact);
        EXPECT_EQ(fixture.field().GetValue().size(), Presentation::Model::command_bytes);
        EXPECT_TRUE(fixture.model.history().empty());
    }

    TEST(ConsoleInput, LogColorsRenderOnFirstFrame) {
        Fixture fixture;
        fixture.view.open();
        auto& output = fixture.output();
        const std::string text =
            "] echo <literal> & output\nError: bad command\n[warn] delayed\n[debug] detail\n[succeeded]\nordinary output";
        output.SetValue(text);
        const auto scene = fixture.session.record();
        const auto layers = text_layers(output);
        ASSERT_EQ(layers.size(), 8u);
        EXPECT_EQ(layers.front()->GetText(), text);
        EXPECT_EQ(output.GetValue(), text);
        expect_native_positions(layers);

        const std::array cases = {
            std::pair{Rml::Colourb{125, 207, 255}, "] echo <literal> & output"},
            std::pair{Rml::Colourb{255, 139, 139}, "Error: bad command"},
            std::pair{Rml::Colourb{242, 207, 131}, "[warn] delayed"},
            std::pair{Rml::Colourb{152, 167, 187}, "[debug] detail"},
            std::pair{Rml::Colourb{159, 227, 180}, "[succeeded]"},
            std::pair{Rml::Colourb{220, 227, 235}, "ordinary output"}
        };
        for (const auto& [color, line] : cases) {
            const auto found = std::find_if(layers.begin() + 1, layers.end() - 1, [&](auto* layer) {
                return layer->template GetProperty<Rml::Colourb>("color") == color;
            });
            ASSERT_NE(found, layers.end() - 1);
            EXPECT_TRUE(std::any_of((*found)->GetLines().begin(), (*found)->GetLines().end(), [&](const auto& rendered) {
                return std::string_view{rendered.text}.starts_with(line);
            }));
            EXPECT_TRUE(std::any_of(scene.draws().begin(), scene.draws().end(), [&](const auto& draw) {
                return draw.texture && std::any_of(draw.vertices.begin(), draw.vertices.end(), [&](const auto& vertex) {
                           return vertex.r == color.red / 255.0f && vertex.g == color.green / 255.0f && vertex.b == color.blue / 255.0f;
                       });
            }));
        }
    }

    TEST(ConsoleInput, LogSelectionKeepsRepeatedTextColors) {
        Fixture fixture;
        fixture.view.open();
        auto& output = fixture.output();
        const std::string text = "Error: repeat\n[warn] repeat\n] repeat\nrepeat";
        output.SetValue(text);
        ASSERT_TRUE(output.Focus());
        output.SetSelectionRange(0, 21);
        static_cast<void>(fixture.session.record());
        const auto layers = text_layers(output);
        ASSERT_EQ(layers.size(), 8u);
        EXPECT_EQ(selection(output), "Error: repeat\n[warn] ");
        expect_native_positions(layers);
        const std::array cases = {
            std::pair{Rml::Colourb{242, 207, 131}, "repeat\n"}, std::pair{Rml::Colourb{125, 207, 255}, "] repeat\n"},
            std::pair{Rml::Colourb{220, 227, 235}, "repeat"}
        };
        for (const auto& [color, line] : cases) {
            const auto found = std::find_if(layers.begin() + 1, layers.end() - 1, [&](auto* layer) {
                return layer->template GetProperty<Rml::Colourb>("color") == color;
            });
            ASSERT_NE(found, layers.end() - 1);
            ASSERT_EQ((*found)->GetLines().size(), 1u);
            EXPECT_EQ((*found)->GetLines().front().text, line);
        }
    }

    TEST(ConsoleInput, LogWrappedColorsPreserveSelection) {
        Clipboard clipboard;
        Fixture fixture({}, {}, clipboard.options());
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        auto& output = fixture.output();
        output.SetProperty("width", "240px");
        std::string text = "Error: ";
        for (unsigned index = 0; index < 30; ++index)
            text += "repeat caf\xc3\xa9 ";
        output.SetValue(text);
        static_cast<void>(fixture.session.record());
        const auto layers = text_layers(output);
        ASSERT_EQ(layers.size(), 8u);
        ASSERT_GT(layers.front()->GetLines().size(), 3u);
        const auto red = std::find_if(layers.begin() + 1, layers.end() - 1, [](auto* layer) {
            return layer->template GetProperty<Rml::Colourb>("color") == Rml::Colourb{255, 139, 139};
        });
        ASSERT_NE(red, layers.end() - 1);
        EXPECT_EQ((*red)->GetLines().size(), layers.front()->GetLines().size());
        expect_native_positions(layers);

        ASSERT_TRUE(output.Focus());
        output.SetSelectionRange(9, 34);
        const auto selected = selection(output);
        ASSERT_FALSE(selected.empty());
        static_cast<void>(fixture.session.record());
        EXPECT_FALSE(layers.back()->GetLines().empty());
        EXPECT_EQ((*red)->GetLines().size(), layers.front()->GetLines().size());
        expect_native_positions(layers);
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::C));
        EXPECT_EQ(clipboard.text, selected);
        EXPECT_EQ(selection(output), selected);

        output.SetProperty("width", "360px");
        static_cast<void>(fixture.session.record());
        expect_native_positions(layers);
        EXPECT_EQ((*red)->GetLines().size(), layers.front()->GetLines().size());
        EXPECT_EQ(selection(output), selected);
        output.Select();
        static_cast<void>(fixture.session.record());
        EXPECT_TRUE(layers.front()->GetLines().empty());
        for (auto iterator = layers.begin() + 1; iterator != layers.end() - 1; ++iterator)
            EXPECT_TRUE((*iterator)->GetLines().empty());
        EXPECT_EQ(selection(output), text);
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::C));
        EXPECT_EQ(clipboard.text, text);
    }

    TEST(ConsoleInput, LogMouseSelectionRetainsFocusAndCopiesText) {
        Clipboard clipboard;
        Fixture fixture({}, {}, clipboard.options());
        ASSERT_TRUE(fixture.model.submit("echo alpha beta gamma"));
        for (unsigned index = 0; index < 35; ++index)
            ASSERT_TRUE(fixture.model.submit("echo retained line " + std::to_string(index)));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        fixture.view.update();
        ASSERT_TRUE(fixture.session.context().Update());
        auto& output = fixture.output();
        ASSERT_EQ(output.GetValue(), fixture.model.text());
        ASSERT_GT(output.GetScrollHeight(), output.GetClientHeight());
        output.SetScrollTop(0);
        const auto corner = output.GetAbsoluteOffset();
        const Events::Pointer start{corner.x + 8, corner.y + 10};
        const Events::Pointer end{corner.x + 120, corner.y + 10};
        EXPECT_FALSE(fixture.send({mouse(start), end, mouse(end, release)}));
        EXPECT_EQ(fixture.session.context().GetFocusElement(), &output);
        const auto selected = selection(output);
        ASSERT_FALSE(selected.empty());
        EXPECT_NE(selected, output.GetValue());
        EXPECT_NE(output.GetValue().find(selected), std::string::npos);
        EXPECT_FALSE(fixture.session.record().draws().empty());
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::C));
        EXPECT_EQ(clipboard.text, selected);
        EXPECT_EQ(selection(output), selected);
        EXPECT_EQ(fixture.session.context().GetFocusElement(), &output);

        const auto previous_scroll = output.GetScrollTop();
        ASSERT_TRUE(fixture.model.submit("echo output appended during selection"));
        fixture.view.update();
        ASSERT_TRUE(fixture.session.context().Update());
        EXPECT_EQ(selection(output), selected);
        EXPECT_FLOAT_EQ(output.GetScrollTop(), previous_scroll);
        EXPECT_EQ(fixture.session.context().GetFocusElement(), &output);
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::C));
        EXPECT_EQ(clipboard.text, selected);

        EXPECT_FALSE(fixture.shortcut(KeyboardKey::A));
        EXPECT_EQ(selection(output), fixture.model.text());
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::C));
        EXPECT_EQ(clipboard.text, fixture.model.text());
        EXPECT_EQ(fixture.session.context().GetFocusElement(), &output);
    }

    TEST(ConsoleInput, LogEditingNeverChangesOutputOrSubmitsPrompt) {
        Clipboard clipboard;
        Fixture fixture({}, {}, clipboard.options());
        ASSERT_TRUE(fixture.model.submit("echo retained output"));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        fixture.view.update();
        fixture.field().SetValue("echo must-not-run");
        auto& output = fixture.output();
        ASSERT_TRUE(output.Focus());
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::A));
        const auto text = fixture.model.text();
        const auto history = fixture.model.history().size();
        clipboard.text = "replacement";
        EXPECT_FALSE(fixture.send({Events::Text{U'x'}, key(KeyboardKey::Backspace), key(KeyboardKey::Backspace, release),
            key(KeyboardKey::Delete), key(KeyboardKey::Delete, release), key(KeyboardKey::Enter), key(KeyboardKey::Enter, release),
            key(KeyboardKey::KeypadEnter), key(KeyboardKey::KeypadEnter, release)}));
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::X));
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::V));
        EXPECT_FALSE(fixture.shortcut(KeyboardKey::Insert, Modifiers::Shift));
        fixture.model.pump();
        EXPECT_EQ(output.GetValue(), text);
        EXPECT_EQ(fixture.model.text(), text);
        EXPECT_EQ(fixture.model.history().size(), history);
        EXPECT_EQ(fixture.field().GetValue(), "echo must-not-run");
        EXPECT_EQ(clipboard.reads, 0u);
        EXPECT_EQ(fixture.session.context().GetFocusElement(), &output);
    }

    TEST(ConsoleInput, CopyLogButtonCopiesFullModelText) {
        Clipboard clipboard;
        Fixture fixture({}, {}, clipboard.options());
        ASSERT_TRUE(fixture.model.submit("echo <retained> & output"));
        ASSERT_FALSE(fixture.model.submit("unknown-command"));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        fixture.view.update();
        ASSERT_TRUE(fixture.session.context().Update());
        auto* button = fixture.session.context().GetDocument(0)->GetElementById("console-copy-log");
        ASSERT_NE(button, nullptr);
        const auto center = button->GetAbsoluteOffset() + button->GetBox().GetSize(Rml::BoxArea::Border) * 0.5f;
        const Events::Pointer position{center.x, center.y};
        EXPECT_FALSE(fixture.send({mouse(position), mouse(position, release)}));
        EXPECT_EQ(clipboard.writes, 1u);
        EXPECT_EQ(clipboard.text, fixture.model.text());
        EXPECT_NE(clipboard.text.find("<retained> & output"), std::string::npos);
        EXPECT_NE(clipboard.text.find("unknown-command"), std::string::npos);
        EXPECT_EQ(fixture.session.context().GetFocusElement(), &fixture.field());
    }

    TEST(ConsoleInput, HiddenAndPreemptedConsoleCannotUseClipboard) {
        Clipboard clipboard;
        clipboard.text = "outside";
        Fixture fixture({}, {}, clipboard.options());
        EXPECT_TRUE(fixture.shortcut(KeyboardKey::C));
        EXPECT_TRUE(fixture.shortcut(KeyboardKey::X));
        EXPECT_TRUE(fixture.shortcut(KeyboardKey::V));
        EXPECT_EQ(clipboard.reads, 0u);
        EXPECT_EQ(clipboard.writes, 0u);
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        fixture.field().SetValue("preserved");
        fixture.field().Select();
        auto successor = fixture.source.routing().focus(99);
        EXPECT_FALSE(fixture.send({key(KeyboardKey::C, press, Modifiers::Control), key(KeyboardKey::C, release),
            key(KeyboardKey::X, press, Modifiers::Control), key(KeyboardKey::X, release),
            key(KeyboardKey::V, press, Modifiers::Control), key(KeyboardKey::V, release)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_TRUE(successor.owns_focus());
        EXPECT_EQ(fixture.field().GetValue(), "preserved");
        EXPECT_EQ(clipboard.text, "outside");
        EXPECT_EQ(clipboard.reads, 0u);
        EXPECT_EQ(clipboard.writes, 0u);
        EXPECT_TRUE(fixture.model.history().empty());
    }

    TEST(ConsoleInput, ResizeCapturesPointerMovesOutsideConsole) {
        Fixture fixture;
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent)}));
        ASSERT_TRUE(fixture.session.context().Update());
        auto* document = fixture.session.context().GetDocument(0);
        auto* resize = document->GetElementById("console-resize");
        ASSERT_NE(resize, nullptr);
        const auto initial_width = document->GetBox().GetSize(Rml::BoxArea::Border).x;
        const auto corner = resize->GetAbsoluteOffset() + Rml::Vector2f{3, 3};
        const Events::Pointer start{corner.x, corner.y};
        const Events::Pointer outside{corner.x + 60, corner.y + 40};
        ASSERT_FALSE(fixture.view.inside(outside));
        const Events::Button down{control_id(MouseButton::Left), press, Modifiers::None,
            -1, -1, KeyboardKey::Unknown, MouseButton::Left, start};
        EXPECT_FALSE(fixture.send({down}));
        EXPECT_FALSE(fixture.send({outside}));
        ASSERT_TRUE(fixture.session.context().Update());
        EXPECT_GT(document->GetBox().GetSize(Rml::BoxArea::Border).x, initial_width);
        auto up = down;
        up.phase = release;
        up.position = outside;
        EXPECT_FALSE(fixture.send({up}));
    }

    TEST(ConsoleInput, EscapeVetoesBatchAndFollowingEnter) {
        Fixture fixture;
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent)}));
        fixture.field().SetValue("echo preserved");
        EXPECT_FALSE(fixture.send({key(KeyboardKey::Enter), key(KeyboardKey::Escape), key(KeyboardKey::Enter)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_FALSE(fixture.session.owns_keyboard_focus());
        EXPECT_TRUE(fixture.model.history().empty());
        EXPECT_EQ(fixture.field().GetValue(), "echo preserved");
        EXPECT_FALSE(fixture.send({key(KeyboardKey::Escape, release), key(KeyboardKey::Enter, release)}));
        EXPECT_TRUE(fixture.send({}));
    }

    TEST(ConsoleInput, EscapeClosesPendingOpenInAdvancedDrain) {
        Fixture fixture;
        const auto batch = fixture.source.emit({key(KeyboardKey::GraveAccent), key(KeyboardKey::Escape), key(KeyboardKey::Enter)});
        std::vector<bool> selections;
        EXPECT_FALSE(fixture.input.handle_input(batch->records, true, [&](auto filtered) {
            for (const auto& record : filtered) {
                EXPECT_FALSE(record.to_gameplay);
                if (const auto selected = fixture.input.route_toggle(record))
                    selections.push_back(*selected);
            }
            fixture.session.handle_input(filtered, false);
        }));
        ASSERT_EQ(selections.size(), 2);
        EXPECT_TRUE(selections[0]);
        EXPECT_FALSE(selections[1]);
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_FALSE(fixture.session.owns_keyboard_focus());
        EXPECT_TRUE(fixture.model.history().empty());
    }

    TEST(ConsoleInput, EscapePreservesOtherFocusOwner) {
        Fixture fixture;
        fixture.session.request_keyboard_focus();
        EXPECT_FALSE(fixture.send({key(KeyboardKey::Escape)}));
        EXPECT_FALSE(fixture.input.transitioned());
        EXPECT_TRUE(fixture.session.owns_keyboard_focus());
        EXPECT_FALSE(fixture.view.visible());
    }

    TEST(ConsoleInput, TransitionVetoesWholeBatchAndQuarantinesHeldControls) {
        Fixture fixture;
        EXPECT_TRUE(fixture.send({key(KeyboardKey::W)}));
        const auto batch = fixture.source.emit({Events::Pointer{10, 10}, key(KeyboardKey::A),
            key(KeyboardKey::GraveAccent), key(KeyboardKey::D), Events::Pointer{20, 20}});
        EXPECT_FALSE(fixture.input.handle_input(batch->records, true, [&](auto filtered) {
            ASSERT_EQ(filtered.size(), batch->records.size());
            for (const auto& record : filtered) {
                EXPECT_FALSE(record.to_gameplay);
                if (record.device_kind == DeviceKind::Mouse)
                    EXPECT_TRUE(record.ui_consumed);
                static_cast<void>(fixture.input.route_toggle(record));
            }
            EXPECT_FALSE(fixture.session.owns_keyboard_focus());
            fixture.session.handle_input(filtered, false);
        }));
        EXPECT_TRUE(fixture.view.visible());
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent, release), key(KeyboardKey::GraveAccent)}));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::W, release)}));
        EXPECT_TRUE(fixture.send({key(KeyboardKey::W), key(KeyboardKey::W, release)}));
    }

    TEST(ConsoleInput, OrdinaryDrainQuarantinesButtonsOnBothSidesOfTransition) {
        Fixture fixture;
        const Events::Button down{control_id(MouseButton::Left), press, Modifiers::None,
            -1, -1, KeyboardKey::Unknown, MouseButton::Left, Events::Pointer{10, 10}};
        auto up = down;
        up.phase = release;
        EXPECT_TRUE(fixture.send({key(KeyboardKey::W)}));
        EXPECT_FALSE(fixture.send({down, key(KeyboardKey::A), key(KeyboardKey::GraveAccent),
            key(KeyboardKey::D), Events::Pointer{20, 20}}));
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent, release), key(KeyboardKey::GraveAccent), up,
            key(KeyboardKey::W, release), key(KeyboardKey::A, release), key(KeyboardKey::D, release)}));
        EXPECT_TRUE(fixture.send({down, up, key(KeyboardKey::W), key(KeyboardKey::W, release)}));
    }

    TEST(ConsoleInput, OverrideDisablePreemptionAndRetirement) {
        {
            Fixture fixture({KeyboardKey::F10});
            EXPECT_TRUE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
            EXPECT_FALSE(fixture.view.visible());
            EXPECT_FALSE(fixture.send({key(KeyboardKey::F10)}));
            EXPECT_TRUE(fixture.view.visible());
            auto successor = fixture.source.routing().focus(99);
            EXPECT_FALSE(fixture.send({Events::Text{U'x'}}));
            EXPECT_FALSE(fixture.view.visible());
            EXPECT_TRUE(successor.owns_focus());
            successor.reset();
            EXPECT_TRUE(fixture.send({}));
            fixture.input.retire();
            EXPECT_NO_THROW(fixture.input.retire());
            EXPECT_THROW(fixture.send({}), std::logic_error);
        }
        {
            Fixture fixture({std::nullopt});
            EXPECT_TRUE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
            EXPECT_FALSE(fixture.view.visible());
            fixture.view.open();
            EXPECT_FALSE(fixture.send({}));
            EXPECT_FALSE(fixture.send({Events::Text{U'`', KeyboardKey::GraveAccent}}));
            EXPECT_EQ(fixture.field().GetValue(), "`");
        }
    }

    TEST(ConsoleInput, MultipleTogglesAndUndrawableDoNotAcquireFocus) {
        Fixture fixture;
        EXPECT_FALSE(fixture.send({key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release),
            key(KeyboardKey::GraveAccent), key(KeyboardKey::GraveAccent, release)}));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_FALSE(fixture.input.handle_input(fixture.source.emit({key(KeyboardKey::GraveAccent)})->records, false));
        EXPECT_FALSE(fixture.view.visible());
        EXPECT_TRUE(fixture.send({}));
    }

    TEST(ConsoleInput, OwnerRetirementIsSafeToRepeatAfterJoin) {
        std::unique_ptr<Fixture> retired;
        std::exception_ptr failure;
        std::thread owner([&] {
            try {
                auto fixture = std::make_unique<Fixture>();
                EXPECT_FALSE(fixture->send({key(KeyboardKey::GraveAccent)}));
                EXPECT_TRUE(fixture->view.visible());
                fixture->input.retire();
                EXPECT_FALSE(fixture->view.visible());
                EXPECT_FALSE(fixture->session.owns_keyboard_focus());
                retired = std::move(fixture);
            } catch (...) {
                failure = std::current_exception();
            }
        });
        owner.join();
        if (failure)
            std::rethrow_exception(failure);
        ASSERT_NE(retired, nullptr);
        EXPECT_NO_THROW(retired->input.retire());
        EXPECT_THROW(retired->send({}), std::logic_error);
        EXPECT_NO_THROW(retired.reset());
    }
}
