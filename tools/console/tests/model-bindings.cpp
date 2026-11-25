#include <cheryl/tools/console/button.h>
#include <cheryl/tools/console/model.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <initializer_list>
#include <stdexcept>

namespace CE::Tools::Console {
    namespace {
        namespace Input = CE::Input;
        namespace Events = Input::Events;
        using Key = Input::KeyboardKey;
        constexpr auto press = Events::ButtonPhase::Press;
        constexpr auto release = Events::ButtonPhase::Release;
        constexpr auto repeat = Events::ButtonPhase::Repeat;

        Events::Record key(Key identity, Events::ButtonPhase phase = press, std::uint64_t sequence = 1) {
            return {
                sequence,
                {},
                41,
                Input::DeviceKind::Keyboard,
                Events::Button{Input::control_id(identity), phase, Input::Modifiers::None, -1, -1, identity}
            };
        }

        struct Owner {
            unsigned effects = 0, closes = 0;
            bool forward = false, attack = false, legacy = false;
            bool allow_release = true, allow_legacy_press = true;
            std::vector<std::string> transitions;
            std::vector<bool> effect_states;
        };

        class EffectWork final : public Work {
            std::shared_ptr<Owner> owner_;
        public:
            explicit EffectWork(std::shared_ptr<Owner> owner)
            : owner_(std::move(owner)) {
                result.value = Value::boolean(false);
            }
            void step() noexcept override {
                if (terminal(result.stage))
                    return;
                try {
                    owner_->effect_states.push_back(owner_->forward);
                    ++owner_->effects;
                    result.value.data = true;
                    result.stage = Stage::Succeeded;
                } catch (...) {
                    result.stage = Stage::Failed;
                    result.failure = {Code::Owner};
                }
            }
            void close() noexcept override {
                if (!terminal(result.stage)) {
                    result.stage = Stage::Cancelled;
                    result.failure = {Code::Cancelled};
                }
            }
        };

        class LegacyWork final : public Work {
            std::shared_ptr<Owner> owner_;
            bool held_;
        public:
            LegacyWork(std::shared_ptr<Owner> owner, bool held)
            : owner_(std::move(owner)), held_(held) {
                result.value = Value::boolean(owner_->legacy);
            }
            void step() noexcept override {
                if (terminal(result.stage))
                    return;
                if ((held_ && !owner_->allow_legacy_press) || (!held_ && !owner_->allow_release)) {
                    result.stage = Stage::Refused;
                    result.failure = {Code::Owner};
                    return;
                }
                try {
                    owner_->transitions.push_back(held_ ? "+legacy" : "-legacy");
                    owner_->legacy = held_;
                    result.value.data = held_;
                    result.stage = Stage::Succeeded;
                } catch (...) {
                    result.stage = Stage::Failed;
                    result.failure = {Code::Owner};
                }
            }
            void close() noexcept override {
                if (!terminal(result.stage)) {
                    result.stage = Stage::Cancelled;
                    result.failure = {Code::Cancelled};
                }
            }
        };

        class Connection final : public Presentation::Connection {
            std::shared_ptr<Owner> owner_;
            Authority authority_;
            Context context_ = authority_.issue(1);
            Registry registry_;
            Session session_{context_};
            Registration effect_;
            std::vector<Registration> legacy_;
            ButtonCommands forward_, attack_;
        public:
            explicit Connection(std::shared_ptr<Owner> owner)
            : owner_(std::move(owner)),
              forward_(
                  registry_,
                  "forward",
                  [state = owner_](bool held) {
                      if (!held && !state->allow_release)
                          return false;
                      state->transitions.push_back(held ? "+forward" : "-forward");
                      state->forward = held;
                      return true;
                  },
                  1
              ),
              attack_(
                  registry_,
                  "attack",
                  [state = owner_](bool held) {
                      state->transitions.push_back(held ? "+attack" : "-attack");
                      state->attack = held;
                      return true;
                  },
                  1
              ) {
                Schema boolean;
                boolean.type = Type::Boolean;
                Descriptor descriptor{"app.effect", "Applies an owner effect.", "app", Kind::Action, Timing::OwnerImmediate, 1, {},
                                      boolean};
                auto installed =
                    registry_.add<>(descriptor, [state = owner_](const Context&) { return std::make_shared<EffectWork>(state); });
                if (!installed)
                    throw std::runtime_error("Cannot register the model test effect");
                effect_ = std::move(*installed);
                for (const bool held : {true, false}) {
                    descriptor.name = held ? "+legacy" : "-legacy";
                    auto registration = registry_.add<>(descriptor, [state = owner_, held](const Context&) {
                        return std::make_shared<LegacyWork>(state, held);
                    });
                    if (!registration)
                        throw std::runtime_error("Cannot register the legacy model test action");
                    legacy_.push_back(std::move(*registration));
                }
            }
            Registry& registry() noexcept override { return registry_; }
            Context context() const noexcept override { return context_; }
            Session& session() noexcept override { return session_; }
            std::string scope() const override { return "model bindings regression"; }
            void close() noexcept override {
                ++owner_->closes;
                session_.close();
            }
        };

        struct Fixture {
            std::shared_ptr<Owner> owner = std::make_shared<Owner>();
            std::shared_ptr<Connection> connection = std::make_shared<Connection>(owner);
            Presentation::Model model{connection};

            void send(std::initializer_list<Events::Record> records, bool admitted = true, bool console_selected = false) {
                model.handle_bindings({records.begin(), records.size()}, admitted, console_selected);
            }
            std::vector<std::uint64_t>
            prepare(std::initializer_list<Events::Record> records, bool admitted = true, bool console_selected = false) {
                return model.prepare_bindings({records.begin(), records.size()}, admitted, console_selected);
            }
        };
    }

    TEST(ConsoleModel, DefaultToggleAppearsInBindingQueriesAndConfiguration) {
        Fixture fixture;
        fixture.model.configure_toggle(Key::GraveAccent);
        ASSERT_TRUE(fixture.model.submit("bind GRAVE"));
        EXPECT_NE(fixture.model.text().find("` = toggleconsole"), std::string::npos);
        EXPECT_NE(fixture.model.configuration().find("bind \"`\" \"toggleconsole\"\n"), std::string::npos);
        fixture.model.configure_toggle(Key::F8);
        ASSERT_TRUE(fixture.model.submit("bind F8"));
        EXPECT_NE(fixture.model.text().find("F8 is not bound"), std::string::npos);
    }

    TEST(ConsoleModel, ExplicitUnbindBeforeConfigurationSuppressesTheDefault) {
        for (const auto* command : {"unbind GRAVE", "unbindall"}) {
            SCOPED_TRACE(command);
            Fixture fixture;
            ASSERT_TRUE(fixture.model.submit(command));
            fixture.model.configure_toggle(Key::GraveAccent);
            ASSERT_TRUE(fixture.model.submit("bind GRAVE"));
            EXPECT_NE(fixture.model.text().find("` is not bound"), std::string::npos);
            EXPECT_EQ(fixture.model.configuration().find("toggleconsole"), std::string::npos);
        }
    }

    TEST(ConsoleModel, PreparedPressWaitsForAdmissionAndOwnerPump) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind F app.effect; bind W +forward"));
        EXPECT_TRUE(fixture.prepare({key(Key::F, press, 10), key(Key::W, press, 11)}).empty());
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_FALSE(fixture.owner->forward);
        fixture.send({key(Key::F, press, 10), key(Key::W, press, 11)});
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_FALSE(fixture.owner->forward);
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 1u);
        EXPECT_TRUE(fixture.owner->forward);
    }

    TEST(ConsoleModel, DeniedPreparedPressRequiresAReleaseBeforeReadmission) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +forward"));
        EXPECT_TRUE(fixture.prepare({key(Key::W, press, 20)}).empty());
        fixture.send({key(Key::W, press, 20)}, false);
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_TRUE(fixture.owner->transitions.empty());
        fixture.send({key(Key::W, repeat, 21)});
        fixture.send({});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        fixture.send({key(Key::W, release, 22), key(Key::W, press, 23)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
        EXPECT_EQ(fixture.owner->transitions, std::vector<std::string>{"+forward"});
    }

    TEST(ConsoleModel, PreparedToggleReportsItsSequenceAndVetoesTheBatch) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit(
            R"(alias consolemenu toggleconsole; bind F8 consolemenu; bind F "echo prepared-binding-ran; app.effect"; bind G app.effect)"
        ));
        const auto toggles = fixture.prepare({key(Key::F, press, 30), key(Key::F8, press, 31), key(Key::G, press, 32)});
        EXPECT_EQ(toggles, std::vector<std::uint64_t>{31});
        EXPECT_EQ(fixture.model.console_toggles(), 0u);
        fixture.send({key(Key::F, press, 30), key(Key::F8, press, 31), key(Key::G, press, 32)});
        fixture.model.pump();
        EXPECT_EQ(fixture.model.console_toggles(), 0u);
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_EQ(fixture.model.text().find("prepared-binding-ran"), std::string::npos);
    }

    TEST(ConsoleModel, PreparedTogglePreemptsUiBlockedGameplayWithoutRunningItsEffects) {
        Fixture fixture;
        ASSERT_TRUE(
            fixture.model.submit(R"(bind W +forward; bind F "echo blocked-binding-ran; app.effect"; bind F8 toggleconsole; bind G +attack)")
        );
        fixture.send({key(Key::W)});
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->forward);
        auto effect = key(Key::F, press, 60);
        auto toggle = key(Key::F8, press, 61);
        auto attack = key(Key::G, press, 62);
        effect.to_gameplay = toggle.to_gameplay = attack.to_gameplay = false;
        EXPECT_EQ(fixture.prepare({effect, toggle, attack}), std::vector<std::uint64_t>{61});
        EXPECT_EQ(fixture.model.console_toggles(), 0u);
        fixture.send({effect, toggle, attack});
        fixture.model.pump();
        EXPECT_EQ(fixture.model.console_toggles(), 0u);
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_EQ(fixture.model.text().find("blocked-binding-ran"), std::string::npos);
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_FALSE(fixture.owner->attack);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward"}));
    }

    TEST(ConsoleModel, PumpPreservesExternalSessionRequestsAndTheirTypedResults) {
        Fixture fixture;
        const auto bound = fixture.connection->registry().bind("app.effect", {}, fixture.connection->context());
        ASSERT_TRUE(bound);
        const auto submitted = fixture.connection->session().submit(999, *bound);
        ASSERT_TRUE(submitted);
        EXPECT_EQ((*submitted)->stage, Stage::Queued);
        EXPECT_EQ(fixture.owner->effects, 0u);
        fixture.model.pump();
        const auto result = fixture.connection->session().lookup(999);
        ASSERT_TRUE(result);
        EXPECT_EQ((*result)->stage, Stage::Succeeded);
        EXPECT_EQ((*result)->value.type, Type::Boolean);
        EXPECT_TRUE(std::get<bool>((*result)->value.data));
        EXPECT_EQ(fixture.owner->effects, 1u);
        EXPECT_EQ(fixture.connection->session().retained(), 1u);
        EXPECT_TRUE(fixture.model.entries().empty());
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 1u);
        const auto retained = fixture.connection->session().lookup(999);
        ASSERT_TRUE(retained);
        EXPECT_EQ((*retained)->stage, Stage::Succeeded);
        EXPECT_TRUE(std::get<bool>((*retained)->value.data));
    }

    TEST(ConsoleModel, UnbindingAPreparedSourceCancelsItsUncommittedPress) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +forward"));
        EXPECT_TRUE(fixture.prepare({key(Key::W, press, 40)}).empty());
        ASSERT_TRUE(fixture.model.submit("unbind W"));
        fixture.send({key(Key::W, press, 40)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_TRUE(fixture.owner->transitions.empty());
        ASSERT_TRUE(fixture.model.submit("bind W +attack"));
        fixture.send({key(Key::W, repeat, 41)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->attack);
        fixture.send({key(Key::W, release, 42), key(Key::W, press, 43)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->attack);
        EXPECT_EQ(fixture.owner->transitions, std::vector<std::string>{"+attack"});
    }

    TEST(ConsoleModel, ReleasingPreparedBindingsCancelsTheirUncommittedPresses) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +forward"));
        EXPECT_TRUE(fixture.prepare({key(Key::W, press, 50)}).empty());
        fixture.model.release_bindings();
        fixture.send({});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_TRUE(fixture.owner->transitions.empty());
        fixture.send({key(Key::W, repeat, 51)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        fixture.send({key(Key::W, release, 52), key(Key::W, press, 53)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
    }

    TEST(ConsoleModel, BoundAliasesUseRegisteredOwnerWork) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit(R"(alias pulse "app.effect; app.effect")"));
        ASSERT_TRUE(fixture.model.submit("bind F pulse"));
        fixture.send({key(Key::F)});
        EXPECT_EQ(fixture.owner->effects, 0u);
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 2u);
        fixture.send({key(Key::F, repeat), key(Key::F, release)});
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 2u);
        EXPECT_EQ(fixture.connection->session().retained(), 0u);
        EXPECT_TRUE(fixture.model.entries().empty());
    }

    TEST(ConsoleModel, RepeatedBindingsDoNotConsumeRetainedIds) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind F app.effect"));
        ASSERT_TRUE(fixture.model.submit("bind W +forward"));
        for (unsigned index = 0; index < 80; ++index) {
            SCOPED_TRACE(index);
            fixture.send({key(Key::F), key(Key::W)});
            fixture.model.pump();
            EXPECT_TRUE(fixture.owner->forward);
            fixture.send({key(Key::F, release), key(Key::W, release)});
            fixture.model.pump();
            EXPECT_FALSE(fixture.owner->forward);
            EXPECT_EQ(fixture.connection->session().retained(), 0u);
        }
        EXPECT_EQ(fixture.owner->effects, 80u);
        EXPECT_EQ(fixture.owner->transitions.size(), 160u);
        EXPECT_TRUE(fixture.model.entries().empty());
        EXPECT_FALSE(fixture.model.failure());
    }

    TEST(ConsoleModel, MultipleBindingsHoldUntilEveryRelease) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +forward; bind UPARROW +forward"));
        fixture.send({key(Key::W), key(Key::Up)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
        EXPECT_EQ(fixture.owner->transitions, std::vector<std::string>{"+forward"});
        fixture.send({key(Key::W, release)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
        fixture.send({key(Key::Up, release)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward"}));
    }

    TEST(ConsoleModel, ManualButtonsShareStateWithBoundHolders) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("+forward"));
        EXPECT_FALSE(fixture.owner->forward);
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->forward);
        ASSERT_TRUE(fixture.model.submit("bind W +forward"));
        fixture.send({key(Key::W)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
        ASSERT_TRUE(fixture.model.submit("-forward"));
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        fixture.send({key(Key::W, release)});
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward"}));
        EXPECT_EQ(fixture.connection->session().retained(), 0u);
    }

    TEST(ConsoleModel, PairedAliasesPreserveIndependentSources) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit(R"(alias +combo "+forward; +attack"; alias -combo "-forward; -attack")"));
        ASSERT_TRUE(fixture.model.submit("bind W +combo; bind UPARROW +combo"));
        fixture.send({key(Key::W), key(Key::Up)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
        EXPECT_TRUE(fixture.owner->attack);
        fixture.send({key(Key::W, release)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
        EXPECT_TRUE(fixture.owner->attack);
        fixture.send({key(Key::Up, release)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_FALSE(fixture.owner->attack);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "+attack", "-forward", "-attack"}));
    }

    TEST(ConsoleModel, HeldAliasKeepsItsOriginalRelease) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit(R"(alias +held "+forward"; alias -held "-forward"; bind W +held)"));
        fixture.send({key(Key::W)});
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->forward);
        ASSERT_TRUE(fixture.model.submit(R"(alias +held "+attack"; alias -held "-attack")"));
        fixture.send({key(Key::W, release)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_FALSE(fixture.owner->attack);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward"}));
    }

    TEST(ConsoleModel, RebindAndUnbindReleaseHeldActions) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +forward"));
        fixture.send({key(Key::W)});
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->forward);
        ASSERT_TRUE(fixture.model.submit("bind W +attack"));
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_FALSE(fixture.owner->attack);
        fixture.send({key(Key::W, repeat)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->attack);
        fixture.send({key(Key::W, release), key(Key::W)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->attack);
        ASSERT_TRUE(fixture.model.submit("unbind W"));
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->attack);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward", "+attack", "-attack"}));
    }

    TEST(ConsoleModel, FocusReleaseRequiresFreshPhysicalInput) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +forward"));
        fixture.send({key(Key::W)});
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->forward);
        fixture.send({}, false);
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        fixture.send({key(Key::W, repeat)}, false);
        fixture.send({});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
        fixture.send({key(Key::W, release), key(Key::W)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
        fixture.model.release_bindings();
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->forward);
    }

    TEST(ConsoleModel, CloseReleasesHeldAndCancelsQueuedPresses) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +forward; bind F +attack"));
        fixture.send({key(Key::W)});
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->forward);
        fixture.send({key(Key::F)});
        fixture.model.close();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_FALSE(fixture.owner->attack);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward"}));
        EXPECT_FALSE(fixture.model.accepting());
        fixture.model.pump();
        fixture.model.close();
        EXPECT_EQ(fixture.owner->closes, 1u);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward"}));
    }

    TEST(ConsoleModel, FailedReleaseCanRetryDuringClose) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +forward"));
        fixture.send({key(Key::W)});
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->forward);
        fixture.owner->allow_release = false;
        fixture.send({key(Key::W, release)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->forward);
        fixture.owner->allow_release = true;
        fixture.model.close();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward"}));
    }

    TEST(ConsoleModel, ZeroArgumentHoldersShareEffectiveTransitions) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +legacy; bind UPARROW +legacy"));
        fixture.send({key(Key::W), key(Key::Up)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->legacy);
        EXPECT_EQ(fixture.owner->transitions, std::vector<std::string>{"+legacy"});
        fixture.send({key(Key::W, release)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->legacy);
        fixture.send({key(Key::Up, release)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->legacy);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+legacy", "-legacy"}));
    }

    TEST(ConsoleModel, RefusedZeroArgumentPressDoesNotOwnAHold) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +legacy; bind UPARROW +legacy"));
        fixture.owner->allow_legacy_press = false;
        fixture.send({key(Key::W)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->legacy);
        EXPECT_TRUE(fixture.owner->transitions.empty());
        fixture.owner->allow_legacy_press = true;
        fixture.send({key(Key::Up)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->legacy);
        fixture.send({key(Key::W, release)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->legacy);
        fixture.send({key(Key::Up, release)});
        fixture.model.pump();
        EXPECT_FALSE(fixture.owner->legacy);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+legacy", "-legacy"}));
    }

    TEST(ConsoleModel, FailedZeroArgumentReleaseCanRetryDuringClose) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind W +legacy"));
        fixture.send({key(Key::W)});
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->legacy);
        fixture.owner->allow_release = false;
        fixture.send({key(Key::W, release)});
        fixture.model.pump();
        EXPECT_TRUE(fixture.owner->legacy);
        fixture.owner->allow_release = true;
        fixture.model.close();
        EXPECT_FALSE(fixture.owner->legacy);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+legacy", "-legacy"}));
    }

    TEST(ConsoleModel, ManualSourcesReleaseDuringClose) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("+forward; +legacy"));
        fixture.model.pump();
        ASSERT_TRUE(fixture.owner->forward);
        ASSERT_TRUE(fixture.owner->legacy);
        fixture.model.close();
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_FALSE(fixture.owner->legacy);
        EXPECT_EQ(fixture.owner->transitions.size(), 4u);
        EXPECT_EQ(std::ranges::count(fixture.owner->transitions, "-forward"), 1);
        EXPECT_EQ(std::ranges::count(fixture.owner->transitions, "-legacy"), 1);
    }

    TEST(ConsoleModel, InteractiveListsPreserveMixedWorkOrder) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("+forward; app.effect; -forward"));
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_FALSE(fixture.owner->forward);
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effect_states, std::vector<bool>{true});
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_EQ(fixture.owner->transitions, (std::vector<std::string>{"+forward", "-forward"}));
    }

    TEST(ConsoleModel, SeparateSubmissionsPreserveMixedWorkOrder) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("app.effect"));
        ASSERT_TRUE(fixture.model.submit("+forward"));
        ASSERT_TRUE(fixture.model.submit("app.effect"));
        ASSERT_TRUE(fixture.model.submit("-forward"));
        ASSERT_TRUE(fixture.model.submit("app.effect"));
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effect_states, (std::vector<bool>{false, true, false}));
        EXPECT_FALSE(fixture.owner->forward);
    }

    TEST(ConsoleModel, PureToggleAliasWorksWhileConsoleOwnsInput) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("alias consolemenu toggleconsole; bind F8 consolemenu"));
        EXPECT_EQ(fixture.model.console_toggles(), 0u);
        fixture.send({key(Key::F8)});
        EXPECT_EQ(fixture.model.console_toggles(), 1u);
        auto released = key(Key::F8, release);
        released.to_gameplay = false;
        auto pressed = key(Key::F8);
        pressed.to_gameplay = false;
        fixture.send({released}, false, true);
        fixture.send({pressed}, false, true);
        EXPECT_EQ(fixture.model.console_toggles(), 2u);
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_TRUE(fixture.owner->transitions.empty());
    }

    TEST(ConsoleModel, ConsoleToggleVetoesEffectsAcrossItsBatch) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit("bind F app.effect; bind G app.effect; bind F8 toggleconsole; bind W +forward"));
        fixture.send({key(Key::F), key(Key::F8), key(Key::G), key(Key::W)});
        EXPECT_EQ(fixture.model.console_toggles(), 1u);
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_TRUE(fixture.owner->transitions.empty());
        fixture.send({key(Key::F, release), key(Key::F8, release), key(Key::G, release), key(Key::W, release)}, false, true);
        fixture.send({key(Key::F), key(Key::F8), key(Key::G), key(Key::W)}, false, true);
        EXPECT_EQ(fixture.model.console_toggles(), 2u);
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_FALSE(fixture.owner->forward);
        EXPECT_TRUE(fixture.owner->transitions.empty());
    }

    TEST(ConsoleModel, ConsoleOwnedInputRejectsMixedToggleAliases) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit(R"(alias mixed "toggleconsole; app.effect"; bind F8 mixed)"));
        fixture.send({key(Key::F8)}, false, true);
        fixture.model.pump();
        EXPECT_EQ(fixture.model.console_toggles(), 0u);
        EXPECT_EQ(fixture.owner->effects, 0u);
    }

    TEST(ConsoleModel, ConfigurationRoundTripsWithoutEffects) {
        Fixture original;
        ASSERT_TRUE(original.model.submit(R"(alias pulse "app.effect; echo \"saved; // literal\"")"));
        ASSERT_TRUE(original.model.submit(R"(alias +combo "+forward; +attack"; alias -combo "-forward; -attack")"));
        ASSERT_TRUE(original.model.submit("bind W +combo; bind CTRL+K pulse"));
        const auto configuration = original.model.configuration();
        Fixture restored;
        ASSERT_TRUE(restored.model.restore_configuration(configuration));
        EXPECT_EQ(restored.model.configuration(), configuration);
        EXPECT_EQ(restored.owner->effects, 0u);
        EXPECT_TRUE(restored.owner->transitions.empty());
        restored.send({key(Key::W)});
        restored.model.pump();
        EXPECT_TRUE(restored.owner->forward);
        EXPECT_TRUE(restored.owner->attack);
        restored.send({key(Key::W, release), key(Key::LeftControl), key(Key::K)});
        restored.model.pump();
        EXPECT_FALSE(restored.owner->forward);
        EXPECT_FALSE(restored.owner->attack);
        EXPECT_EQ(restored.owner->effects, 1u);
        EXPECT_NE(restored.model.text().find("saved; // literal"), std::string::npos);
    }

    TEST(ConsoleModel, ListsCommentsAndCompletionKeepTheirBoundaries) {
        Fixture fixture;
        ASSERT_TRUE(fixture.model.submit(R"(echo first; echo "literal; // text"; // ignored; app.effect)"));
        fixture.model.pump();
        EXPECT_EQ(fixture.owner->effects, 0u);
        EXPECT_NE(fixture.model.text().find("literal; // text"), std::string::npos);
        const auto suggestions = fixture.model.suggestions("echo prior; app.e");
        EXPECT_NE(std::ranges::find(suggestions, "app.effect"), suggestions.end());
        EXPECT_EQ(fixture.model.complete("echo prior; app.e"), "echo prior; app.effect ");
        EXPECT_EQ(fixture.model.complete(R"(echo "semi; // literal"; app.e)"), R"(echo "semi; // literal"; app.effect )");
    }
}
