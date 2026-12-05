#include <cheryl/tools/console/button.h>
#include <cheryl/tools/console/parser.h>
#include <cheryl/tools/console/session.h>

#include <gtest/gtest.h>

#include <new>
#include <stdexcept>

namespace CE::Tools::Console {
    namespace {
        struct Requests {
            Authority authority;
            Context context = authority.issue(3);
            Registry registry;
            Session session{context};
            std::uint64_t next = 1;

            Result run(std::string_view line) {
                const auto bound = bind_text(registry, context, line);
                if (!bound)
                    throw std::runtime_error("Button test command did not bind");
                const auto id = next++;
                if (!session.submit(id, *bound) || !session.pump())
                    throw std::runtime_error("Button test command did not execute");
                const auto result = session.lookup(id);
                if (!result)
                    throw std::runtime_error("Button test result is unavailable");
                return **result;
            }
        };
    }

    TEST(ConsoleButtons, TypedAndTextShareRetainedWork) {
        Requests requests;
        std::vector<bool> changes;
        ButtonCommands button(
            requests.registry, "forward",
            [&](bool held) {
                changes.push_back(held);
                return true;
            },
            1
        );
        const auto typed = requests.registry.bind("+forward", {Value::unsigned_integer(17)}, requests.context);
        const auto text = bind_text(requests.registry, requests.context, "+forward source=17");
        ASSERT_TRUE(typed);
        ASSERT_TRUE(text);
        EXPECT_TRUE(typed->same_body(*text));
        EXPECT_TRUE(changes.empty());
        EXPECT_FALSE(button.held());
        ASSERT_TRUE(requests.session.submit(1, *typed));
        ASSERT_TRUE(requests.session.submit(1, *text));
        EXPECT_TRUE(changes.empty());
        ASSERT_TRUE(requests.session.pump());
        ASSERT_EQ(changes, std::vector<bool>{true});
        EXPECT_TRUE(button.held());
        const auto result = requests.session.lookup(1);
        ASSERT_TRUE(result);
        EXPECT_EQ((*result)->stage, Stage::Succeeded);
        EXPECT_TRUE(std::get<bool>((*result)->value.data));
        ASSERT_TRUE(requests.session.pump());
        EXPECT_EQ(changes, std::vector<bool>{true});
    }

    TEST(ConsoleButtons, RepeatsAndIndependentHolders) {
        Requests requests;
        std::vector<bool> changes;
        ButtonCommands button(requests.registry, "jump", [&](bool held) {
            changes.push_back(held);
            return true;
        });
        EXPECT_EQ(requests.run("+jump 1").stage, Stage::Succeeded);
        EXPECT_EQ(requests.run("+jump 1").stage, Stage::Succeeded);
        EXPECT_EQ(requests.run("+jump 2").stage, Stage::Succeeded);
        EXPECT_EQ(requests.run("+jump 3").stage, Stage::Succeeded);
        EXPECT_EQ(changes, std::vector<bool>{true});
        const auto first_release = requests.run("-jump 1");
        EXPECT_EQ(first_release.stage, Stage::Succeeded);
        EXPECT_TRUE(std::get<bool>(first_release.value.data));
        EXPECT_TRUE(button.held());
        EXPECT_EQ(requests.run("-jump 99").stage, Stage::Succeeded);
        EXPECT_TRUE(button.held());
        EXPECT_EQ(requests.run("-jump 2").stage, Stage::Succeeded);
        EXPECT_TRUE(button.held());
        const auto last_release = requests.run("-jump 3");
        EXPECT_EQ(last_release.stage, Stage::Succeeded);
        EXPECT_FALSE(std::get<bool>(last_release.value.data));
        EXPECT_FALSE(button.held());
        EXPECT_EQ(requests.run("-jump 2").stage, Stage::Succeeded);
        EXPECT_EQ(changes, (std::vector<bool>{true, false}));
    }

    TEST(ConsoleButtons, ManualReleaseClearsEveryHolder) {
        Requests requests;
        std::vector<bool> changes;
        ButtonCommands button(requests.registry, "duck", [&](bool held) {
            changes.push_back(held);
            return true;
        });
        EXPECT_EQ(requests.run("+duck 0").stage, Stage::Succeeded);
        EXPECT_EQ(requests.run("+duck 11").stage, Stage::Succeeded);
        EXPECT_EQ(requests.run("-duck 11").stage, Stage::Succeeded);
        EXPECT_TRUE(button.held());
        EXPECT_EQ(changes, std::vector<bool>{true});
        EXPECT_EQ(requests.run("+duck 12").stage, Stage::Succeeded);
        EXPECT_EQ(requests.run("-duck 0").stage, Stage::Succeeded);
        EXPECT_FALSE(button.held());
        EXPECT_EQ(requests.run("-duck 12").stage, Stage::Succeeded);
        EXPECT_EQ(changes, (std::vector<bool>{true, false}));
    }

    TEST(ConsoleButtons, HolderCapacityPreservesExistingSources) {
        Requests requests;
        unsigned changes = 0;
        ButtonCommands button(requests.registry, "limited", [&](bool) {
            ++changes;
            return true;
        });
        const auto execute = [&](std::string_view command, std::uint64_t source) {
            const auto bound = requests.registry.bind(command, {Value::unsigned_integer(source)}, requests.context);
            if (!bound)
                throw std::runtime_error("Cannot bind the capacity test command");
            Session session(requests.context, 1);
            if (!session.submit(1, *bound) || !session.pump())
                throw std::runtime_error("Cannot execute the capacity test command");
            const auto result = session.lookup(1);
            if (!result)
                throw std::runtime_error("Cannot read the capacity test result");
            return **result;
        };
        for (std::uint64_t source = 1; source <= ButtonCommands::source_count; ++source)
            ASSERT_EQ(execute("+limited", source).stage, Stage::Succeeded);
        EXPECT_EQ(execute("+limited", 1).stage, Stage::Succeeded);
        const auto overflow = execute("+limited", ButtonCommands::source_count + 1);
        EXPECT_EQ(overflow.stage, Stage::Refused);
        EXPECT_EQ(overflow.failure.code, Code::Capacity);
        EXPECT_TRUE(button.held());
        EXPECT_EQ(changes, 1u);
        for (std::uint64_t source = 2; source <= ButtonCommands::source_count; ++source)
            ASSERT_EQ(execute("-limited", source).stage, Stage::Succeeded);
        EXPECT_TRUE(button.held());
        EXPECT_EQ(execute("-limited", 1).stage, Stage::Succeeded);
        EXPECT_FALSE(button.held());
        EXPECT_EQ(changes, 2u);
    }

    TEST(ConsoleButtons, AuthorizationAndArgumentsPrecedeEffects) {
        Requests requests;
        unsigned changes = 0;
        ButtonCommands button(
            requests.registry, "use",
            [&](bool) {
                ++changes;
                return true;
            },
            2
        );
        const auto forbidden = requests.authority.issue(1);
        EXPECT_FALSE(bind_text(requests.registry, forbidden, "+use 1"));
        EXPECT_FALSE(bind_text(requests.registry, forbidden, "-use 0"));
        EXPECT_TRUE(requests.registry.commands(forbidden).empty());
        EXPECT_FALSE(bind_text(requests.registry, requests.context, "+use"));
        EXPECT_FALSE(bind_text(requests.registry, requests.context, "+use -1"));
        EXPECT_FALSE(requests.registry.bind("+use", {Value::boolean(true)}, requests.context));
        EXPECT_EQ(changes, 0u);
        EXPECT_EQ(requests.run("+use 4").stage, Stage::Succeeded);
        EXPECT_EQ(changes, 1u);
    }

    TEST(ConsoleButtons, CloseCancelsQueuedWorkAndReleasesOnce) {
        Requests requests;
        std::vector<bool> changes;
        ButtonCommands button(requests.registry, "attack", [&](bool held) {
            changes.push_back(held);
            return true;
        });
        EXPECT_EQ(requests.run("+attack 1").stage, Stage::Succeeded);
        const auto queued = bind_text(requests.registry, requests.context, "+attack 2");
        ASSERT_TRUE(queued);
        ASSERT_TRUE(requests.session.submit(2, *queued));
        button.close();
        EXPECT_FALSE(button.held());
        EXPECT_EQ(changes, (std::vector<bool>{true, false}));
        EXPECT_FALSE(requests.registry.describe("+attack", requests.context));
        EXPECT_FALSE(requests.registry.describe("-attack", requests.context));
        ASSERT_TRUE(requests.session.pump());
        const auto result = requests.session.lookup(2);
        ASSERT_TRUE(result);
        EXPECT_EQ((*result)->stage, Stage::Cancelled);
        button.close();
        EXPECT_EQ(changes, (std::vector<bool>{true, false}));
    }

    TEST(ConsoleButtons, RefusedTransitionsKeepPreviousState) {
        Requests requests;
        bool accept = false;
        unsigned attempts = 0;
        ButtonCommands button(requests.registry, "speed", [&](bool) {
            ++attempts;
            return accept;
        });
        auto result = requests.run("+speed 1");
        EXPECT_EQ(result.stage, Stage::Refused);
        EXPECT_EQ(result.failure.code, Code::Owner);
        EXPECT_FALSE(button.held());
        accept = true;
        EXPECT_EQ(requests.run("+speed 1").stage, Stage::Succeeded);
        EXPECT_TRUE(button.held());
        accept = false;
        result = requests.run("-speed 1");
        EXPECT_EQ(result.stage, Stage::Refused);
        EXPECT_EQ(result.failure.code, Code::Owner);
        EXPECT_TRUE(button.held());
        EXPECT_TRUE(std::get<bool>(result.value.data));
        ASSERT_TRUE(requests.session.pump());
        EXPECT_EQ(attempts, 3u);
        accept = true;
        EXPECT_EQ(requests.run("-speed 1").stage, Stage::Succeeded);
        EXPECT_FALSE(button.held());
        EXPECT_EQ(attempts, 4u);
    }

    TEST(ConsoleButtons, ExceptionsDoNotCommitTransitions) {
        Requests requests;
        unsigned failure = 1;
        ButtonCommands button(requests.registry, "reload", [&](bool) {
            if (failure == 1)
                throw std::runtime_error("Owner failed");
            if (failure == 2)
                throw std::bad_alloc{};
            return true;
        });
        auto result = requests.run("+reload 1");
        EXPECT_EQ(result.stage, Stage::Failed);
        EXPECT_EQ(result.failure.code, Code::Owner);
        EXPECT_FALSE(button.held());
        failure = 0;
        EXPECT_EQ(requests.run("+reload 1").stage, Stage::Succeeded);
        failure = 2;
        result = requests.run("-reload 1");
        EXPECT_EQ(result.stage, Stage::Failed);
        EXPECT_EQ(result.failure.code, Code::Allocation);
        EXPECT_TRUE(button.held());
        failure = 0;
        EXPECT_EQ(requests.run("-reload 1").stage, Stage::Succeeded);
        EXPECT_FALSE(button.held());
    }

    TEST(ConsoleButtons, RetainedWorkOwnsCallbackState) {
        std::weak_ptr<std::vector<bool>> lifetime;
        {
            Requests requests;
            auto changes = std::make_shared<std::vector<bool>>();
            lifetime = changes;
            auto button = std::make_unique<ButtonCommands>(requests.registry, "zoom", [changes](bool held) {
                changes->push_back(held);
                return true;
            });
            EXPECT_EQ(requests.run("+zoom 1").stage, Stage::Succeeded);
            changes.reset();
            button.reset();
            ASSERT_FALSE(lifetime.expired());
            EXPECT_EQ(*lifetime.lock(), (std::vector<bool>{true, false}));
            ASSERT_TRUE(requests.session.pump());
            EXPECT_EQ(*lifetime.lock(), (std::vector<bool>{true, false}));
        }
        EXPECT_TRUE(lifetime.expired());
    }

    TEST(ConsoleButtons, CloseDuringTransitionReleasesTheEffect) {
        Requests requests;
        std::vector<bool> changes;
        ButtonCommands* owner = nullptr;
        ButtonCommands button(requests.registry, "walk", [&](bool held) {
            changes.push_back(held);
            owner->close();
            return true;
        });
        owner = &button;
        const auto result = requests.run("+walk 1");
        EXPECT_EQ(result.stage, Stage::Cancelled);
        EXPECT_FALSE(button.held());
        EXPECT_EQ(changes, (std::vector<bool>{true, false}));
        button.close();
        EXPECT_EQ(changes, (std::vector<bool>{true, false}));
    }

    TEST(ConsoleButtons, FailedPairRegistrationRollsBack) {
        Requests requests;
        Schema source;
        source.type = Type::Unsigned;
        Schema output;
        output.type = Type::Boolean;
        Descriptor descriptor{"-move", "Existing release command.", "button", Kind::Action, Timing::OwnerImmediate,
                              0,       {{"source", source}},        output};
        const auto existing = requests.registry.add<std::uint64_t>(std::move(descriptor), [](const Context&, std::uint64_t) {
            return std::shared_ptr<Work>{};
        });
        ASSERT_TRUE(existing);
        EXPECT_THROW(static_cast<void>(ButtonCommands(requests.registry, "move", [](bool) { return true; })), std::runtime_error);
        EXPECT_FALSE(requests.registry.describe("+move", requests.context));
        EXPECT_TRUE(requests.registry.describe("-move", requests.context));
        EXPECT_THROW(static_cast<void>(ButtonCommands(requests.registry, "empty", {})), std::invalid_argument);
        EXPECT_FALSE(requests.registry.describe("+empty", requests.context));
    }
}
