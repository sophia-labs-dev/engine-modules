#include <cheryl/tools/console/model.h>

#include <gtest/gtest.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace CE::Tools::Console {
    namespace {
        using Output = std::vector<std::pair<std::string, bool>>;

        class StreamWork final : public Work {
            Stage outcome_;
            bool pending_;
        public:
            StreamWork(Stage outcome, bool pending) : outcome_(outcome), pending_(pending) {
                result.value = Value::text("completed value");
            }
            void step() noexcept override {
                if (terminal(result.stage))
                    return;
                if (pending_ && result.stage == Stage::Queued) {
                    result.stage = Stage::Pending;
                    return;
                }
                result.stage = outcome_;
                if (outcome_ != Stage::Succeeded)
                    result.failure = {Code::Owner};
            }
            void close() noexcept override {
                if (!terminal(result.stage)) {
                    result.stage = Stage::Cancelled;
                    result.failure = {Code::Cancelled};
                }
            }
        };

        class StreamConnection final : public Presentation::Connection {
            Authority authority_;
            Context context_ = authority_.issue(0);
            Registry registry_;
            Session session_{context_};
            std::vector<Registration> registrations_;
        public:
            Registry& registry() noexcept override { return registry_; }
            Context context() const noexcept override { return context_; }
            Session& session() noexcept override { return session_; }
            std::string scope() const override { return "stdio model test"; }
            void close() noexcept override { session_.close(); }
            void command(std::string name, Stage outcome = Stage::Succeeded, bool pending = false) {
                Descriptor descriptor;
                descriptor.name = std::move(name);
                descriptor.help = "Retained command output";
                descriptor.domain = "test";
                descriptor.result.type = Type::Text;
                descriptor.timing = pending ? Timing::OwnerProgress : Timing::OwnerImmediate;
                auto registration = registry_.add<>(std::move(descriptor), [outcome, pending](const Context&) {
                    return std::make_shared<StreamWork>(outcome, pending);
                });
                if (!registration)
                    throw std::runtime_error("Cannot register stdio model command");
                registrations_.push_back(std::move(*registration));
            }
        };

        void mirror(Presentation::Model& model, Output& output) {
            model.set_output_sink([&output, owner = std::this_thread::get_id()](std::string_view text, bool error) {
                EXPECT_EQ(std::this_thread::get_id(), owner);
                output.emplace_back(text, error);
            });
        }
    }

    TEST(ConsoleLogs, RawStreamsPreserveChunksAndUseExistingFilters) {
        auto buffer = std::make_shared<CE::Logging::RecordBuffer>();
        Presentation::Model model(std::make_shared<StreamConnection>());
        model.set_log_buffer(buffer);
        ASSERT_TRUE(model.submit("clear"));
        buffer->append(CE::Logging::Level::info, "stdout", " \tpartial", CE::Logging::RecordSource::Stdout);
        buffer->append(CE::Logging::Level::info, "stdout", " caf\xc3\xa9\r\n\n", CE::Logging::RecordSource::Stdout);
        buffer->append(CE::Logging::Level::err, "stderr", "problem\n", CE::Logging::RecordSource::Stderr);
        buffer->append(CE::Logging::Level::info, "stdout", "tail", CE::Logging::RecordSource::Stdout);
        buffer->append(CE::Logging::Level::warn, "engine", "structured");
        EXPECT_EQ(model.text(), " \tpartial caf\xc3\xa9\r\n\nproblem\ntail[warn][engine] structured\n");
        ASSERT_TRUE(model.set_log_filter({CE::Logging::Level::warn, {}, {}}));
        EXPECT_EQ(model.text(), "problem\n[warn][engine] structured\n");
        ASSERT_TRUE(model.set_log_filter({CE::Logging::Level::info, "STD", "STDERR"}));
        EXPECT_EQ(model.text(), " \tpartial caf\xc3\xa9\r\n\ntail");
        ASSERT_TRUE(model.submit("clear"));
        EXPECT_TRUE(model.text().empty());
        EXPECT_EQ(buffer->snapshot().records.size(), 5u);
        buffer->append(CE::Logging::Level::info, "stdout", "future", CE::Logging::RecordSource::Stdout);
        EXPECT_EQ(model.text(), "future");
    }

    TEST(ConsoleLogs, OutputSinkMirrorsOnlyFutureCommandOutput) {
        Output output;
        Presentation::Model model(std::make_shared<StreamConnection>());
        ASSERT_TRUE(model.submit("echo old output"));
        mirror(model, output);
        EXPECT_TRUE(output.empty());
        ASSERT_TRUE(model.submit("echo new output"));
        ASSERT_EQ(output.size(), 1u);
        EXPECT_EQ(output.front(), std::make_pair(std::string{"] echo new output\nnew output\n"}, false));
        EXPECT_FALSE(model.submit("unknown.command"));
        ASSERT_EQ(output.size(), 2u);
        EXPECT_TRUE(output.back().second);
        EXPECT_NE(output.back().first.find("Error: unknown command"), std::string::npos);
        model.help("echo");
        ASSERT_EQ(output.size(), 3u);
        EXPECT_FALSE(output.back().second);
        EXPECT_NE(output.back().first.find("echo - echo <text>"), std::string::npos);
        ASSERT_TRUE(model.submit("help echo"));
        ASSERT_EQ(output.size(), 4u);
        EXPECT_EQ(output.back().first, "] help echo\n" + output[2].first);
        ASSERT_TRUE(model.submit("clear"));
        EXPECT_EQ(output.size(), 4u);
        model.pump();
        static_cast<void>(model.text());
        EXPECT_EQ(output.size(), 4u);
        model.set_output_sink({});
        ASSERT_TRUE(model.submit("echo disconnected"));
        EXPECT_EQ(output.size(), 4u);
    }

    TEST(ConsoleLogs, PendingTypedResultsMirrorOnceWhenCompleted) {
        auto connection = std::make_shared<StreamConnection>();
        connection->command("test.pending", Stage::Succeeded, true);
        connection->command("test.failed", Stage::Failed);
        Output output;
        Presentation::Model model(connection);
        mirror(model, output);
        ASSERT_TRUE(model.submit("test.pending"));
        ASSERT_EQ(output.size(), 1u);
        EXPECT_EQ(output.front(), std::make_pair(std::string{"] test.pending\n"}, false));
        model.pump();
        ASSERT_EQ(model.entries().front().result.stage, Stage::Pending);
        EXPECT_EQ(output.size(), 1u);
        model.pump();
        ASSERT_EQ(output.size(), 2u);
        EXPECT_EQ(output.back(), std::make_pair(std::string{"\"completed value\"\n"}, false));
        for (unsigned index = 0; index < 3; ++index) {
            model.pump();
            static_cast<void>(model.text());
        }
        EXPECT_EQ(output.size(), 2u);
        ASSERT_TRUE(model.submit("test.failed"));
        ASSERT_EQ(output.size(), 3u);
        EXPECT_FALSE(output.back().second);
        model.pump();
        ASSERT_EQ(output.size(), 4u);
        EXPECT_TRUE(output.back().second);
        EXPECT_NE(output.back().first.find("[failed]\nError: owner"), std::string::npos);
        model.pump();
        EXPECT_EQ(output.size(), 4u);
        ASSERT_TRUE(model.submit("clear"));
        mirror(model, output);
        model.pump();
        EXPECT_EQ(output.size(), 4u);
    }

    TEST(ConsoleLogs, AttachingOutputSinkDoesNotReplayCompletedResults) {
        auto connection = std::make_shared<StreamConnection>();
        connection->command("test.completed");
        Output output;
        Presentation::Model model(connection);
        ASSERT_TRUE(model.submit("test.completed"));
        model.pump();
        ASSERT_EQ(model.entries().front().result.stage, Stage::Succeeded);
        mirror(model, output);
        model.pump();
        static_cast<void>(model.text());
        EXPECT_TRUE(output.empty());
        ASSERT_TRUE(model.submit("test.completed"));
        model.pump();
        ASSERT_EQ(output.size(), 2u);
        EXPECT_EQ(output.front().first, "] test.completed\n");
        EXPECT_EQ(output.back().first, "\"completed value\"\n");
    }

    TEST(ConsoleLogs, RawRecordsNeverFeedTheOutputSink) {
        auto buffer = std::make_shared<CE::Logging::RecordBuffer>();
        Output output;
        Presentation::Model model(std::make_shared<StreamConnection>());
        model.set_log_buffer(buffer);
        model.set_output_sink([&](std::string_view text, bool error) {
            output.emplace_back(text, error);
            buffer->append(error ? CE::Logging::Level::err : CE::Logging::Level::info, error ? "stderr" : "stdout", text,
                           error ? CE::Logging::RecordSource::Stderr : CE::Logging::RecordSource::Stdout);
        });
        buffer->append(CE::Logging::Level::info, "stdout", "raw stdout\n", CE::Logging::RecordSource::Stdout);
        buffer->append(CE::Logging::Level::err, "stderr", "raw stderr\n", CE::Logging::RecordSource::Stderr);
        buffer->append(CE::Logging::Level::info, "logger", "structured");
        model.pump();
        static_cast<void>(model.text());
        EXPECT_TRUE(output.empty());
        ASSERT_TRUE(model.submit("echo one callback"));
        ASSERT_EQ(output.size(), 1u);
        EXPECT_EQ(buffer->snapshot().records.size(), 4u);
        model.pump();
        static_cast<void>(model.text());
        EXPECT_EQ(output.size(), 1u);
        EXPECT_EQ(buffer->snapshot().records.size(), 4u);
    }

    TEST(ConsoleLogs, BrokenOutputSinkIsContainedAndCanBeReplaced) {
        unsigned calls = 0;
        Output output;
        Presentation::Model model(std::make_shared<StreamConnection>());
        model.set_output_sink([&](std::string_view, bool) {
            ++calls;
            throw std::runtime_error("broken output");
        });
        bool accepted = false;
        EXPECT_NO_THROW(accepted = model.submit("echo survives callback failure"));
        EXPECT_TRUE(accepted);
        ASSERT_TRUE(model.submit("echo failed sink is disabled"));
        EXPECT_EQ(calls, 1u);
        mirror(model, output);
        ASSERT_TRUE(model.submit("echo replacement"));
        ASSERT_EQ(output.size(), 1u);
        EXPECT_NE(model.text().find("survives callback failure"), std::string::npos);
    }

    TEST(ConsoleLogs, OutputSinkRetainsStateAndRejectsReentry) {
        unsigned observed = 0;
        unsigned calls = 0;
        Presentation::Model model(std::make_shared<StreamConnection>());
        model.set_output_sink([count = 0u, &observed](std::string_view, bool) mutable { observed = ++count; });
        ASSERT_TRUE(model.submit("echo first"));
        ASSERT_TRUE(model.submit("echo second"));
        EXPECT_EQ(observed, 2u);
        model.set_output_sink([&](std::string_view text, bool) {
            ++calls;
            const std::string owned{text};
            EXPECT_FALSE(model.accepting());
            EXPECT_FALSE(model.submit("echo nested"));
            ASSERT_TRUE(model.failure());
            EXPECT_EQ(model.failure()->code, Code::Reentrant);
            model.pump();
            model.set_output_sink({});
            EXPECT_EQ(text, owned);
        });
        ASSERT_TRUE(model.submit("echo outer"));
        EXPECT_EQ(calls, 1u);
        EXPECT_TRUE(model.accepting());
        ASSERT_TRUE(model.submit("echo detached"));
        EXPECT_EQ(calls, 1u);
    }
}
