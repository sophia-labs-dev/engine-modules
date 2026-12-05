#include <cheryl/tools/console/runtime/live-scripts.h>
#include <cheryl/tools/console/runtime/command.h>

#include <chrono>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>

namespace Core = CE::Tools::Console;
namespace Runtime = Core::Runtime;
namespace {
    void check(bool success, const char* message) {
        if (!success) throw std::runtime_error(message);
    }
    class ValueWork final : public Core::Work {
        Core::Value value_;
    public:
        explicit ValueWork(Core::Value value) : value_(std::move(value)) {}
        void step() noexcept override { result.value = std::move(value_); result.stage = Core::Stage::Succeeded; }
        void close() noexcept override { if (!Core::terminal(result.stage)) result.stage = Core::Stage::Cancelled; }
    };
    Core::Result finish(const std::shared_ptr<Core::Presentation::Connection>& client, std::uint64_t id) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            const auto found = client->session().lookup(id);
            check(bool(found), "request disappeared");
            if (Core::terminal((*found)->stage)) return **found;
            check(bool(client->session().pump()), "request pump failed");
            check(std::chrono::steady_clock::now() < deadline, "request did not finish");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void submit(const std::shared_ptr<Core::Presentation::Connection>& client, std::uint64_t id,
                const std::string& command, std::vector<Core::Value> arguments = {}) {
        auto bound = client->registry().bind(command, std::move(arguments), client->context());
        check(bool(bound), "command did not bind");
        check(bool(client->session().submit(id, *bound)), "command did not submit");
    }
    std::string disposition(const Core::Result& result) {
        check(result.value.type == Core::Type::Record, "missing structured live report");
        return std::get<std::string>(std::get<Core::Value::Children>(result.value.data).at(0).data);
    }
    Runtime::LiveScripts::Reader sources(std::map<std::string, std::string> files) {
        return [files = std::move(files)](std::filesystem::path root, std::string name) {
            check(root.is_absolute(), "host root was not normalized");
            std::promise<std::string> ready;
            const auto found = files.find(name);
            if (found == files.end()) ready.set_exception(std::make_exception_ptr(std::runtime_error("missing source")));
            else ready.set_value(found->second);
            return ready.get_future();
        };
    }
    Core::Registration probe(const std::shared_ptr<Runtime::Service>& service,
                             const Core::Context& expected, bool& matched, unsigned& calls,
                             std::string name = "probe.inspect", Core::Rights rights = 1) {
        Core::Descriptor descriptor;
        descriptor.name = std::move(name);
        descriptor.help = "Live host boundary probe";
        descriptor.domain = "probe";
        descriptor.rights = rights;
        auto installed = service->registry().add<>(descriptor, [expected, &matched, &calls](const Core::Context& actual) {
            matched = matched && actual.same_scope(expected);
            ++calls;
            return std::make_shared<ValueWork>(Core::Value::text("ready"));
        });
        check(bool(installed), "probe registration failed");
        return std::move(*installed);
    }
    void names_fixture_and_context() {
        auto service = std::make_shared<Runtime::Service>();
        const auto client = service->connect();
        bool matched = true;
        unsigned calls = 0;
        auto registration = probe(service, client->context(), matched, calls);
        auto protected_registration = probe(service, client->context(), matched, calls, "probe.protected", 8);
        Runtime::LiveScripts::Config config;
        config.script_root = std::filesystem::temp_directory_path();
        config.fixture = "custom-live";
        config.run_command = "checks.run";
        config.call_command = "checks.call";
        config.return_command = "checks.return";
        config.last_command = "checks.last";
        config.result_command = "checks.result";
        config.blocked_commands = {"probe.blocked"};
        Runtime::LiveScripts host(service, config, sources({
            {"pass.console", "script.version 1\nfixture.load custom-live\nprobe.inspect -> seen\nexpect $seen == ready\nfinish\n"},
            {"suite.console", "suite.version 1\nfixture.load custom-live\nchecks.call pass.console -> child\nexpect $child.disposition == Passed\nfinish\n"},
            {"protected.console", "script.version 1\nfixture.load custom-live\nprobe.protected -> seen\nexpect $seen == ready\nfinish\n"},
            {"blocked.console", "script.version 1\nfixture.load custom-live\nprobe.inspect -> seen\nprobe.blocked -> forbidden\nexpect $seen == ready\nfinish\n"},
            {"recursive.console", "script.version 1\nfixture.load custom-live\nchecks.run pass.console -> child\nexpect $child.disposition == Passed\nfinish\n"}
        }));
        submit(client, 1, config.run_command, {Core::Value::text("suite.console")});
        check(disposition(finish(client, 1)) == "Passed" && calls == 1 && matched, "custom suite or caller context changed");
        submit(client, 2, config.run_command, {Core::Value::text("protected.console")});
        check(disposition(finish(client, 2)) == "Invalid" && calls == 1, "live host elevated caller rights");
        submit(client, 3, config.run_command, {Core::Value::text("blocked.console")});
        check(disposition(finish(client, 3)) == "Invalid" && calls == 1, "blocked controls escaped whole-source admission");
        submit(client, 4, config.run_command, {Core::Value::text("recursive.console")});
        check(disposition(finish(client, 4)) == "Invalid", "custom run name allowed recursive admission");
        submit(client, 5, config.return_command, {Core::Value::text("probe.inspect")});
        check(finish(client, 5).stage == Core::Stage::Succeeded && calls == 2 && matched, "command envelope lost caller context");
        Core::Authority foreign;
        check(!service->registry().bind(config.run_command, {Core::Value::text("pass.console")}, foreign.issue(3)),
              "foreign authority admitted a live command");
        host.close();
        check(client->session().accepting(), "host close shut down unrelated interactive client");
    }
    void isolated_and_live_coexist() {
        auto service = std::make_shared<Runtime::Service>();
        auto client = service->connect();
        CE::Workers::Pool pool(1);
        auto io = std::make_shared<Runtime::IoService>(pool.make_group());
        Runtime::Config isolated_config;
        isolated_config.io = io;
        isolated_config.factory = [](std::string_view, std::string_view) -> std::unique_ptr<Runtime::Fixture> { return {}; };
        Runtime::Commands isolated(service->registry(), std::move(isolated_config));
        Runtime::LiveScripts::Config live_config;
        live_config.script_root = std::filesystem::temp_directory_path();
        Runtime::LiveScripts live(service, live_config, sources({}));
        check(bool(service->registry().describe("test.live.run", client->context())), "default live command unavailable");
        check(!service->registry().describe("test.run", client->context()), "isolated default privilege changed");
        live.close();
        check(!service->registry().describe("test.live.run", client->context()), "live close retained admission");
        isolated.close();
        io->close_admission();
        io->settle();
        pool.shutdown();
    }
    void pending_close() {
        auto service = std::make_shared<Runtime::Service>();
        auto client = service->connect();
        auto pending = std::make_shared<std::promise<std::string>>();
        Runtime::LiveScripts::Config config;
        config.script_root = std::filesystem::temp_directory_path();
        Runtime::LiveScripts host(service, config, [pending](std::filesystem::path, std::string) {
            return pending->get_future();
        });
        submit(client, 1, config.run_command, {Core::Value::text("pending.console")});
        check(bool(client->session().pump()), "pending read pump failed");
        host.close();
        check(disposition(finish(client, 1)) == "Cancelled", "close did not publish pending read cancellation");
        check(client->session().accepting(), "pending close stopped other clients");
        pending->set_value("source arriving after host cancellation");
    }
}
int main() {
    try {
        names_fixture_and_context(); isolated_and_live_coexist(); pending_close();
        std::cout << "Live script host API tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
