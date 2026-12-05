#include <cheryl/core/logging/log.h>
#include <cheryl/tools/console/model.h>

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <latch>
#include <thread>

namespace CE::Tools::Console {
    namespace {
        constexpr char generation_name[] = "console-generation";
        constexpr char noisy_name[] = "console-noisy-worker";
        constexpr char buffer_name[] = "console-record-buffer";
        constexpr char concurrent_name[] = "console-concurrent";

        struct Directory {
            std::filesystem::path path =
                std::filesystem::temp_directory_path() /
                ("cheryl-console-logs-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            ~Directory() {
                std::error_code error;
                std::filesystem::remove_all(path, error);
            }
            CE::Logging::Config config() const {
                auto config = CE::Logging::Config::for_logger(generation_name);
                config.directory = path;
                config.logger_level = CE::Logging::Level::trace;
                config.file_level = config.console_level = CE::Logging::Level::off;
                return config;
            }
        };

        class LogConnection final : public Presentation::Connection {
            Authority authority_;
            Context context_ = authority_.issue(0);
            Registry registry_;
            Session session_{context_};
        public:
            Registry& registry() noexcept override { return registry_; }
            Context context() const noexcept override { return context_; }
            Session& session() noexcept override { return session_; }
            std::string scope() const override { return "log test"; }
            void close() noexcept override { session_.close(); }
        };
    }

    TEST(ConsoleLogs, RetainsStartupAndFiltersByLevelAndLogger) {
        if (!CE::Logging::Compile::enabled(CE::Logging::Compile::INFO_) || !CE::Logging::Compile::enabled(CE::Logging::Compile::WARNING_))
            GTEST_SKIP() << "Info and warning logging must be compiled";
        Directory directory;
        auto buffer = std::make_shared<CE::Logging::RecordBuffer>();
        CE::Logging::Log<generation_name> generation({}, directory.config());
        CE::Logging::Log<noisy_name> noisy({}, directory.config());
        generation.info("startup elevation complete <terrain>");
        generation.warn("weather retry");
        noisy.info("noisy tick");
        Presentation::Model model(std::make_shared<LogConnection>());
        model.set_log_buffer(buffer);
        EXPECT_NE(model.text().find("[info][console-generation] startup elevation"), std::string::npos);
        EXPECT_NE(model.text().find("noisy tick"), std::string::npos);
        ASSERT_TRUE(model.submit("log_filter GENERATION"));
        EXPECT_EQ(model.text().find("noisy tick"), std::string::npos);
        ASSERT_TRUE(model.submit("log_level warn"));
        EXPECT_EQ(model.text().find("startup elevation"), std::string::npos);
        EXPECT_NE(model.text().find("[warn][console-generation] weather retry"), std::string::npos);
        ASSERT_TRUE(model.submit("log_filter \"\""));
        ASSERT_TRUE(model.submit("log_level info"));
        ASSERT_TRUE(model.submit("log_exclude NOISY"));
        EXPECT_NE(model.text().find("startup elevation"), std::string::npos);
        EXPECT_EQ(model.text().find("noisy tick"), std::string::npos);
        ASSERT_TRUE(model.submit("log_status"));
        EXPECT_NE(model.text().find("retained=3 matching=2 filtered=1 dropped=0 truncated=0"), std::string::npos);
        EXPECT_NE(Presentation::escaped(model.text()).find("&lt;terrain&gt;"), std::string::npos);
        ASSERT_TRUE(model.submit("log_level off"));
        EXPECT_EQ(model.text().find("weather retry"), std::string::npos);
        EXPECT_FALSE(model.submit("log_level invalid"));
        EXPECT_EQ(model.log_filter().minimum_level, CE::Logging::Level::off);
        EXPECT_FALSE(model.submit("log_status extra"));
        EXPECT_FALSE(model.set_log_filter({static_cast<CE::Logging::Level>(90), {}, {}}));
        EXPECT_FALSE(model.set_log_filter({CE::Logging::Level::info, std::string(max_text + 1, 'x'), {}}));
        EXPECT_EQ(model.log_filter().minimum_level, CE::Logging::Level::off);
    }

    TEST(ConsoleLogs, ClearHidesPastRecordsAndRetainsFutureOutput) {
        if (!CE::Logging::Compile::enabled(CE::Logging::Compile::INFO_))
            GTEST_SKIP() << "Info logging must be compiled";
        Directory directory;
        auto buffer = std::make_shared<CE::Logging::RecordBuffer>();
        CE::Logging::Log<generation_name> logger({}, directory.config());
        logger.info("before clear");
        Presentation::Model model(std::make_shared<LogConnection>());
        model.set_log_buffer(buffer);
        EXPECT_NE(model.text().find("before clear"), std::string::npos);
        ASSERT_TRUE(model.submit("echo command output"));
        logger.info("newest log");
        const auto ordered = model.text();
        EXPECT_LT(ordered.find("before clear"), ordered.find("command output"));
        EXPECT_LT(ordered.find("command output"), ordered.find("newest log"));
        ASSERT_TRUE(model.submit("clear"));
        EXPECT_EQ(model.text().find("before clear"), std::string::npos);
        EXPECT_EQ(buffer->snapshot().records.size(), 2u);
        logger.info("after clear");
        EXPECT_NE(model.text().find("after clear"), std::string::npos);
        EXPECT_EQ(model.text().find("before clear"), std::string::npos);
    }

    TEST(ConsoleLogs, BufferObeysLoggerLifecycleAndIndependentDestinationGates) {
        if (!CE::Logging::Compile::enabled(CE::Logging::Compile::INFO_))
            GTEST_SKIP() << "Info logging must be compiled";
        Directory directory;
        CE::Logging::Log<buffer_name> logger({}, directory.config());
        EXPECT_FALSE(logger.should_log(CE::Logging::Level::info));
        {
            auto buffer = std::make_shared<CE::Logging::RecordBuffer>();
            EXPECT_TRUE(logger.should_log(CE::Logging::Level::info));
            logger.info("visible through buffer alone");
            ASSERT_EQ(buffer->snapshot().records.size(), 1u);
            logger.set_level_logger(CE::Logging::Level::warn);
            logger.info("logger gate hides this");
            EXPECT_EQ(buffer->snapshot().records.size(), 1u);
            logger.close();
            EXPECT_FALSE(logger.should_log(CE::Logging::Level::info));
            logger.info("closed log hides this");
            logger.reopen();
            logger.set_level_logger(CE::Logging::Level::info);
            logger.info("after reopen");
            EXPECT_EQ(buffer->snapshot().records.size(), 2u);
        }
        EXPECT_FALSE(logger.should_log(CE::Logging::Level::info));
    }

    TEST(ConsoleLogs, BoundsHistoryAndTextAndReportsLoss) {
        if (!CE::Logging::Compile::enabled(CE::Logging::Compile::INFO_))
            GTEST_SKIP() << "Info logging must be compiled";
        Directory directory;
        auto buffer = std::make_shared<CE::Logging::RecordBuffer>(2, 80, 40);
        CE::Logging::Log<buffer_name> logger({}, directory.config());
        logger.info("old");
        logger.info("middle");
        logger.info("{}", std::string(200, 'x'));
        const auto snapshot = buffer->snapshot();
        ASSERT_EQ(snapshot.records.size(), 2u);
        EXPECT_EQ(snapshot.dropped_records, 1u);
        EXPECT_EQ(snapshot.truncated_records, 1u);
        std::size_t bytes = 0;
        for (const auto& record : snapshot.records) {
            EXPECT_LE(record.logger.size() + record.message.size(), 40u);
            bytes += record.logger.size() + record.message.size();
        }
        EXPECT_LE(bytes, 80u);
        ASSERT_EQ(buffer->snapshot(snapshot.records.front().sequence).records.size(), 1u);
        Presentation::Model model(std::make_shared<LogConnection>());
        model.set_log_buffer(buffer);
        EXPECT_NE(model.text().find("[engine log: 1 dropped, 1 truncated]"), std::string::npos);
        EXPECT_LE(model.text().size(), Presentation::Model::output_bytes);
        EXPECT_THROW(static_cast<void>(CE::Logging::RecordBuffer(0)), CE::Exceptions::invalid_args);
    }

    TEST(ConsoleLogs, ConcurrentCaptureSnapshotsAndDestinationRelease) {
        if (!CE::Logging::Compile::enabled(CE::Logging::Compile::INFO_))
            GTEST_SKIP() << "Info logging must be compiled";
        Directory directory;
        CE::Logging::Log<concurrent_name> logger({}, directory.config());
        auto retained = std::make_shared<CE::Logging::RecordBuffer>(512, 65536);
        std::latch start(1);
        std::atomic<bool> writing{true};
        std::jthread producer([&] {
            start.wait();
            for (unsigned index = 0; index < 400; ++index)
                logger.info("record {}", index);
            writing.store(false);
        });
        start.count_down();
        do {
            auto temporary = std::make_shared<CE::Logging::RecordBuffer>(4, 128);
            const auto snapshot = retained->snapshot();
            for (std::size_t index = 1; index < snapshot.records.size(); ++index)
                EXPECT_LT(snapshot.records[index - 1].sequence, snapshot.records[index].sequence);
        } while (writing.load());
        producer.join();
        const auto snapshot = retained->snapshot();
        EXPECT_EQ(snapshot.records.size(), 400u);
        EXPECT_EQ(snapshot.dropped_records, 0u);
        EXPECT_EQ(snapshot.latest_sequence, 400u);
        const auto copied = snapshot.records.front().message;
        retained.reset();
        EXPECT_EQ(snapshot.records.front().message, copied);
        EXPECT_FALSE(logger.should_log(CE::Logging::Level::info));
    }
}
