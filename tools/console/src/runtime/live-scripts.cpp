#include <cheryl/tools/console/runtime/live-scripts.h>

#include <cheryl/tools/console/runtime/report.h>
#include <cheryl/tools/console/scenario.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <stdexcept>
#include <utility>

namespace Core = CE::Tools::Console;
namespace Script = Core::Scenario;
namespace Runtime = Core::Runtime;

namespace CE::Tools::Console::Runtime {
namespace {
    constexpr std::size_t details_limit = 4096;
    constexpr std::size_t suite_names = 128, suite_statements = 512, script_depth = 4;
    constexpr auto suite_wall_time = std::chrono::seconds(120);
    constexpr auto step_interval = std::chrono::milliseconds(33);

    std::string_view disposition_name(Script::Disposition disposition) noexcept {
        switch (disposition) {
        case Script::Disposition::Running: return "Running";
        case Script::Disposition::Passed: return "Passed";
        case Script::Disposition::Failed: return "Failed";
        case Script::Disposition::Invalid: return "Invalid";
        case Script::Disposition::Incomplete: return "Incomplete";
        case Script::Disposition::Cancelled: return "Cancelled";
        }
        return "Incomplete";
    }

    void bounded_append(std::string& destination, std::string_view text, std::size_t limit = details_limit) {
        if (destination.size() >= limit) return;
        auto count = std::min(limit - destination.size(), text.size());
        // Never cut inside a UTF-8 code point. SDK values and source are UTF-8.
        while (count < text.size() && count && (static_cast<unsigned char>(text[count]) & 0xc0) == 0x80) --count;
        destination.append(text.substr(0, count));
    }

    std::string readable_text(std::string_view text, std::size_t limit = details_limit, bool quoted = false) {
        std::string result;
        const auto total_limit = limit;
        if (quoted && limit) --limit;
        if (quoted) bounded_append(result, "\"", limit);
        for (std::size_t offset = 0; offset < text.size() && result.size() < limit;) {
            const auto byte = static_cast<unsigned char>(text[offset]);
            if (byte < 0x80) {
                ++offset;
                switch (byte) {
                case '\n': bounded_append(result, "\\n", limit); break;
                case '\r': bounded_append(result, "\\r", limit); break;
                case '\t': bounded_append(result, "\\t", limit); break;
                case '"': bounded_append(result, quoted ? "\\\"" : "\"", limit); break;
                case '\\': bounded_append(result, quoted ? "\\\\" : "\\", limit); break;
                default:
                    if (byte < 0x20 || byte == 0x7f) bounded_append(result, "?", limit);
                    else bounded_append(result, text.substr(offset - 1, 1), limit);
                }
                continue;
            }
            const auto width = byte >= 0xf0 ? 4u : byte >= 0xe0 ? 3u : 2u;
            const auto codepoint = text.substr(offset, width);
            if (codepoint.size() != width || !Core::valid_utf8(codepoint)) {
                bounded_append(result, "?", limit);
                ++offset;
            } else {
                if (result.size() + width > limit) break;
                bounded_append(result, codepoint, limit);
                offset += width;
            }
        }
        if (quoted) bounded_append(result, "\"", total_limit);
        return result;
    }

    void append_value(std::string& output, const Core::Value& value, const Core::Schema& schema,
                      std::size_t limit, std::size_t depth = 0) {
        if (value.type != schema.type || depth > Core::max_depth) {
            bounded_append(output, "unavailable", limit);
            return;
        }
        using Core::Type;
        switch (value.type) {
        case Type::Boolean: bounded_append(output, std::get<bool>(value.data) ? "true" : "false", limit); break;
        case Type::Unsigned: bounded_append(output, std::to_string(std::get<std::uint64_t>(value.data)), limit); break;
        case Type::Integer: bounded_append(output, std::to_string(std::get<std::int64_t>(value.data)), limit); break;
        case Type::Scalar: {
            char buffer[64];
            const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), std::get<double>(value.data));
            bounded_append(output, converted.ec == std::errc{} ? std::string_view(buffer, converted.ptr) : "unavailable", limit);
            if (!schema.unit.empty()) bounded_append(output, " " + schema.unit, limit);
            break;
        }
        case Type::Text:
            bounded_append(output, readable_text(std::get<std::string>(value.data), limit, true), limit);
            break;
        case Type::Enumeration: {
            const auto index = std::get<Core::Enum>(value.data).index;
            bounded_append(output, index < schema.choices.size() ? readable_text(schema.choices[index], limit) : "unavailable", limit);
            break;
        }
        case Type::Handle: {
            const auto& handle = std::get<Core::Handle>(value.data);
            bounded_append(output, readable_text(handle.domain(), limit) + "#" + std::to_string(handle.key()), limit);
            break;
        }
        case Type::Record:
        case Type::List: {
            const auto& children = std::get<Core::Value::Children>(value.data);
            const bool record = value.type == Type::Record;
            bounded_append(output, record ? "{" : "[", limit);
            for (std::size_t index = 0; index < children.size() && output.size() < limit; ++index) {
                if (index) bounded_append(output, ", ", limit);
                if (record && index < schema.fields.size()) bounded_append(output, readable_text(schema.fields[index], limit) + "=", limit);
                const auto child = record ? index : 0;
                if (child >= schema.children.size()) bounded_append(output, "unavailable", limit);
                else append_value(output, children[index], schema.children[child], limit, depth + 1);
            }
            bounded_append(output, record ? "}" : "]", limit);
            break;
        }
        }
    }

    std::string human_value(const Core::Value& value, const Core::Schema& schema, std::size_t limit = details_limit) {
        std::string output;
        append_value(output, value, schema, limit);
        return output;
    }

    Core::Schema report_schema() {
        Core::Schema text, number;
        number.type = Core::Type::Unsigned;
        Core::Schema details = text;
        details.text_limit = details_limit;
        Core::Schema report;
        report.type = Core::Type::Record;
        report.fields = {"disposition", "script", "passed", "assertions", "line", "details"};
        report.children = {text, text, number, number, number, details};
        return report;
    }

    Core::Value report_value(Script::Disposition disposition, const std::string& script,
                            std::size_t passed, std::size_t assertions, std::size_t line, std::string details) {
        return Core::Value::record({Core::Value::text(std::string(disposition_name(disposition))),
            Core::Value::text(script), Core::Value::unsigned_integer(passed),
            Core::Value::unsigned_integer(assertions), Core::Value::unsigned_integer(line),
            Core::Value::text(std::move(details))});
    }

    Core::Schema return_schema() {
        Core::Schema boolean, text, value;
        boolean.type = Core::Type::Boolean;
        value.text_limit = Core::max_output - 256;
        Core::Schema envelope;
        envelope.type = Core::Type::Record;
        envelope.fields = {"ok", "stage", "error", "value"};
        envelope.children = {boolean, text, text, value};
        return envelope;
    }

    bool script_path(std::string_view name) {
        const std::filesystem::path path(name);
        if (name.empty() || name.size() > Core::max_text || path.is_absolute() || path.has_root_name() || path.extension() != ".console" ||
            name.find('\\') != std::string_view::npos) return false;
        for (const auto& component : path) if (component == "." || component == ".." || component.empty()) return false;
        return true;
    }

    struct SuiteStatement {
        enum Kind { Call, Await, Expect, Finish } kind = Finish;
        std::size_t line = 0, output = 0, source = 0, field = 0;
        std::string path, reference;
        Core::Value expected;
    };
    struct SuitePlan {
        std::vector<SuiteStatement> statements;
        std::vector<Script::NamedResult> results;
        std::size_t assertions = 0;
    };

    bool suite_source(std::string_view source) {
        while (!source.empty()) {
            const auto end = source.find('\n');
            auto line = source.substr(0, end);
            source = end == std::string_view::npos ? std::string_view{} : source.substr(end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            const auto first = line.find_first_not_of(" \t\r");
            if (first == std::string_view::npos || line[first] == '#') continue;
            const auto parsed = Core::parse(line);
            return parsed && !parsed->tokens.empty() && parsed->tokens[0].text == "suite.version";
        }
        return false;
    }

    Script::Checked<SuitePlan> prepare_suite(std::string_view source, const LiveScripts::Config& config) {
        const auto invalid = [](std::size_t line, Core::Code code = Core::Code::Syntax) {
            return std::unexpected(Script::Error{line, {code}});
        };
        if (source.size() > Script::max_file_bytes || !Core::valid_utf8(source)) return invalid(0, Core::Code::Limit);
        SuitePlan plan;
        const auto schema = report_schema();
        std::size_t line_number = 0, header = 0;
        bool finished = false;
        const auto find_name = [&](std::string_view name) -> std::optional<std::size_t> {
            if (!name.starts_with('$')) return std::nullopt;
            name.remove_prefix(1);
            const auto found = std::ranges::find(plan.results, name, &Script::NamedResult::name);
            if (found == plan.results.end()) return std::nullopt;
            return static_cast<std::size_t>(found - plan.results.begin());
        };
        while (!source.empty()) {
            if (++line_number > 1024) return invalid(line_number, Core::Code::Limit);
            const auto end = source.find('\n');
            auto line = source.substr(0, end);
            source = end == std::string_view::npos ? std::string_view{} : source.substr(end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            const auto first = line.find_first_not_of(" \t");
            if (first == std::string_view::npos || line[first] == '#') continue;
            auto parsed = Core::parse(line);
            if (!parsed) return std::unexpected(Script::Error{line_number, parsed.error()});
            const auto& tokens = parsed->tokens;
            if (finished || tokens.empty()) return invalid(line_number);
            if (header < 2) {
                if (tokens.size() != 2 || tokens[0].text != (header ? "fixture.load" : "suite.version") ||
                    tokens[1].text != (header ? std::string_view(config.fixture) : std::string_view("1"))) return invalid(line_number);
                ++header;
                continue;
            }
            if (plan.statements.size() >= suite_statements) return invalid(line_number, Core::Code::Limit);
            SuiteStatement statement;
            statement.line = line_number;
            if (tokens[0].text == "finish") {
                if (tokens.size() != 1) return invalid(line_number);
                statement.kind = SuiteStatement::Finish;
                finished = true;
            } else if (tokens[0].text == "expect") {
                if (tokens.size() != 4 || tokens[2].text != "==") return invalid(line_number);
                const auto dot = tokens[1].text.find('.');
                const auto named = find_name(std::string_view(tokens[1].text).substr(0, dot));
                if (!named || dot == std::string::npos) return invalid(line_number, Core::Code::Arguments);
                const auto field = std::ranges::find(schema.fields, tokens[1].text.substr(dot + 1));
                if (field == schema.fields.end()) return invalid(line_number, Core::Code::Schema);
                statement.kind = SuiteStatement::Expect;
                statement.source = *named;
                statement.field = static_cast<std::size_t>(field - schema.fields.begin());
                statement.reference = tokens[1].text;
                if (schema.children[statement.field].type == Core::Type::Text) {
                    if (tokens[3].text.size() > schema.children[statement.field].text_limit) return invalid(line_number, Core::Code::Limit);
                    statement.expected = Core::Value::text(tokens[3].text);
                }
                else {
                    std::uint64_t value = 0;
                    const auto& text = tokens[3].text;
                    const auto number = std::from_chars(text.data(), text.data() + text.size(), value);
                    if (number.ec != std::errc{} || number.ptr != text.data() + text.size()) return invalid(line_number, Core::Code::Type);
                    statement.expected = Core::Value::unsigned_integer(value);
                }
                ++plan.assertions;
            } else {
                const bool call = tokens[0].text == config.call_command;
                if ((!call && tokens[0].text != "await") || tokens.size() != (call ? 4u : 5u) ||
                    tokens[tokens.size() - 2].text != "->") return invalid(line_number);
                if (call) {
                    if (!script_path(tokens[1].text)) return invalid(line_number, Core::Code::Arguments);
                    statement.kind = SuiteStatement::Call;
                    statement.path = tokens[1].text;
                } else {
                    const auto named = find_name(tokens[1].text);
                    if (!named || !tokens[2].text.starts_with("max_steps=")) return invalid(line_number);
                    const auto budget = std::string_view(tokens[2].text).substr(10);
                    std::size_t value = 0;
                    const auto number = std::from_chars(budget.data(), budget.data() + budget.size(), value);
                    if (number.ec != std::errc{} || number.ptr != budget.data() + budget.size() || value > Script::max_steps)
                        return invalid(line_number, Core::Code::Limit);
                    statement.kind = SuiteStatement::Await;
                    statement.source = *named;
                }
                const auto& name = tokens.back().text;
                if (name.empty() || name.size() > 64 || !std::ranges::all_of(name, [](unsigned char character) {
                        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                            (character >= '0' && character <= '9') || character == '_';
                    }) || std::ranges::find(plan.results, name, &Script::NamedResult::name) != plan.results.end())
                    return invalid(line_number, Core::Code::Duplicate);
                if (plan.results.size() >= suite_names) return invalid(line_number, Core::Code::Limit);
                statement.output = plan.results.size();
                plan.results.push_back({name, line_number, 0, schema, {}, false, Script::Route::Gameplay});
            }
            plan.statements.push_back(std::move(statement));
        }
        if (!finished || !plan.assertions) return invalid(line_number);
        return plan;
    }

    class OwnedConnection final : public Core::Presentation::Connection {
        std::shared_ptr<Service> service_;
        Core::Context context_;
        Core::Session session_;
    public:
        OwnedConnection(std::shared_ptr<Service> service, Core::Context context)
            : service_(std::move(service)), context_(std::move(context)), session_(context_) {}
        ~OwnedConnection() override { close(); }
        Core::Registry& registry() noexcept override { return service_->registry(); }
        Core::Context context() const noexcept override { return context_; }
        Core::Session& session() noexcept override { return session_; }
        std::string scope() const override { return "Live scenario"; }
        void close() noexcept override { session_.close(); }
    };

    // Check every command before any script effect, including prefixed refusals
    // and diagnostic routes. Scenario::prepare remains the grammar/type authority.
    std::optional<std::size_t> blocked_source(std::string_view source, const LiveScripts::Config& config) {
        std::size_t number = 0;
        while (!source.empty()) {
            ++number;
            const auto end = source.find('\n');
            auto line = source.substr(0, end);
            source = end == std::string_view::npos ? std::string_view{} : source.substr(end + 1);
            const auto first = line.find_first_not_of(" \t\r");
            if (first == std::string_view::npos || line[first] == '#') continue;
            const auto parsed = Core::parse(line);
            if (!parsed || parsed->tokens.empty()) continue;
            const auto& tokens = parsed->tokens;
            std::size_t command = tokens[0].text == "observe" ? 1 : 0;
            if (command < tokens.size() && tokens[command].text == "refuse") ++command;
            else if (command < tokens.size() && tokens[command].text == "error") command += 2;
            if (command >= tokens.size()) continue;
            const auto& name = tokens[command].text;
            if (name == config.run_command || std::ranges::find(config.blocked_commands, name) != config.blocked_commands.end())
                return number;
        }
        return std::nullopt;
    }

    class ReportWork final : public Core::Work {
        std::function<Core::Value()> snapshot_;
    public:
        explicit ReportWork(std::function<Core::Value()> snapshot) : snapshot_(std::move(snapshot)) {}
        void step() noexcept override {
            if (Core::terminal(result.stage)) return;
            try { result.value = snapshot_(); result.stage = Core::Stage::Succeeded; }
            catch (...) { result.stage = Core::Stage::Failed; result.failure = {Core::Code::Allocation}; }
            snapshot_ = {};
        }
        void close() noexcept override {
            if (Core::terminal(result.stage)) return;
            snapshot_ = {};
            result.stage = Core::Stage::Cancelled;
            result.failure = {Core::Code::Cancelled};
        }
    };
}

struct LiveScripts::State {
    struct Family {
        std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + suite_wall_time;
        std::weak_ptr<ScriptWork> leaf;
        std::size_t stepping = 0;
        bool cancel_requested = false;
    };
    bool accepting = true;
    std::shared_ptr<Runtime::Service> service;
    Config config;
    std::filesystem::path root;
    Reader reader;
    Output output;
    std::weak_ptr<ScriptWork> active;
    std::vector<std::weak_ptr<ReturnWork>> wrappers;
    ScriptWork* executing = nullptr;
    Core::Value last = report_value(Script::Disposition::Incomplete, "", 0, 0, 0, "No script has completed");
    std::vector<Script::NamedResult> last_results;
};

class LiveScripts::ScriptWork final : public Core::Work, public std::enable_shared_from_this<ScriptWork> {
    struct FamilyStep {
        std::shared_ptr<State> owner;
        std::shared_ptr<State::Family> family;
        ScriptWork& work;
        FamilyStep(std::shared_ptr<State> owner, std::shared_ptr<State::Family> family, ScriptWork& work)
            : owner(std::move(owner)), family(std::move(family)), work(work) { ++this->family->stepping; ++work.stepping_; }
        ~FamilyStep() {
            --work.stepping_;
            if (--family->stepping == 0 && family->cancel_requested) {
                family->cancel_requested = false;
                // The outer SDK/suite step has returned; its borrowed state can
                // now be closed and destroyed safely, including nested clients.
                if (auto root = owner->active.lock()) root->close();
            }
        }
    };
    std::shared_ptr<State> owner_;
    std::string script_;
    Core::Context context_;
    std::weak_ptr<ScriptWork> parent_;
    std::shared_ptr<State::Family> family_;
    std::vector<std::string> ancestry_;
    std::shared_ptr<Core::Presentation::Connection> client_;
    // A Run borrows the client and registry. Destroy it before releasing either.
    std::unique_ptr<Script::Run> run_;
    std::optional<SuitePlan> suite_;
    std::shared_ptr<ScriptWork> suite_child_;
    std::vector<Script::Assertion> suite_assertions_;
    std::size_t suite_cursor_ = 0;
    std::size_t stepping_ = 0;
    Script::Disposition suite_disposition_ = Script::Disposition::Running;
    Script::Error suite_error_;
    std::future<std::string> source_;
    std::chrono::steady_clock::time_point next_step_{};
    std::chrono::steady_clock::time_point deadline_{};
    std::size_t assertions_ = 0;
    std::size_t emitted_assertions_ = 0;
    std::array<bool, suite_names + 1> emitted_results_{}, emitted_pending_{};
    bool nested_ = false, admitted_ = false, read_started_ = false, emitted_read_pending_ = false;

    bool prepared() const noexcept { return run_ || suite_; }
    bool stopping() const noexcept { return !owner_->accepting || (family_ && family_->cancel_requested); }
    std::span<const Script::NamedResult> results() const noexcept {
        return run_ ? run_->results() : suite_ ? std::span<const Script::NamedResult>(suite_->results) : std::span<const Script::NamedResult>{};
    }
    std::span<const Script::Assertion> assertions() const noexcept {
        return run_ ? run_->assertions() : std::span<const Script::Assertion>(suite_assertions_);
    }

    void emit(std::string_view message, bool error = false) noexcept {
        if (!owner_->output) return;
        try {
            const auto clean = readable_text(message);
            const auto callback = owner_->output;
            callback(clean, error);
        } catch (...) { owner_->output = {}; }
    }

    std::string assertion_text(const Script::Assertion& assertion) const {
        constexpr std::size_t assertion_value_limit = 1536;
        return std::string(assertion.passed ? "PASS" : "FAIL") + " line " +
            std::to_string(assertion.line) + " " + assertion.reference + " actual=" +
            (assertion.executed ? human_value(assertion.actual, assertion.schema, assertion_value_limit) : "unavailable") +
            " expected=" + human_value(assertion.expected, assertion.schema, assertion_value_limit);
    }

    std::string named_text(const Script::NamedResult& named, std::size_t limit = details_limit) const {
        std::string text;
        bounded_append(text, "result " + named.name + " line " + std::to_string(named.line) + ": " +
            std::string(Core::Presentation::stage_name(named.result.stage)), limit);
        if (named.result.failure.code != Core::Code::None)
            bounded_append(text, " error=" + std::string(Core::Presentation::code_name(named.result.failure.code)), limit);
        bounded_append(text, " " + human_value(named.result.value, named.schema, limit), limit);
        return text;
    }

    void progress() {
        // Snapshot every newly available item before invoking host callbacks.
        // This also handles an SDK step that completes several statements.
        std::vector<std::pair<std::string, bool>> events;
        for (const auto& named : results()) {
            if (!named.available || !named.request_id || named.request_id >= emitted_results_.size()) continue;
            const auto id = static_cast<std::size_t>(named.request_id);
            if (Core::terminal(named.result.stage)) {
                if (emitted_results_[id]) continue;
                emitted_results_[id] = true;
                events.emplace_back(named_text(named), named.result.stage != Core::Stage::Succeeded);
            } else if (!emitted_pending_[id]) {
                emitted_pending_[id] = true;
                events.emplace_back("Pending " + readable_text(script_) + " line " + std::to_string(named.line) +
                    ": " + named.name, false);
            }
        }
        const auto observed = assertions();
        while (emitted_assertions_ < observed.size()) {
            const auto& assertion = observed[emitted_assertions_++];
            events.emplace_back(assertion_text(assertion), !assertion.passed);
        }
        for (const auto& [message, error] : events) {
            emit(message, error);
            if (!prepared() || Core::terminal(result.stage) || stopping()) break;
        }
    }

    void retire() noexcept {
        run_.reset();
        suite_child_.reset();
        suite_.reset();
        if (client_) client_->close();
        client_.reset();
        if (admitted_) {
            if (auto parent = parent_.lock()) family_->leaf = parent;
            else owner_->active.reset();
        }
        admitted_ = false;
    }

    void complete(Script::Disposition disposition, std::size_t line, std::string details,
                  std::size_t passed = 0, bool publish = true, std::vector<Script::NamedResult> captured = {}) {
        const bool success = disposition == Script::Disposition::Passed;
        std::string summary = std::string(success ? "PASS " : "FAIL ") + readable_text(script_, Core::max_text) + ": " +
            std::to_string(passed) + "/" + std::to_string(assertions_) + " assertions";
        if (!success) {
            summary += " (" + std::string(disposition_name(disposition));
            if (line) summary += ", line " + std::to_string(line);
            summary += ")";
        }
        std::string retained;
        bounded_append(retained, summary);
        if (!details.empty()) {
            bounded_append(retained, "; ");
            bounded_append(retained, readable_text(details));
        }
        result.value = report_value(disposition, script_, passed, assertions_, line, std::move(retained));
        result.stage = Core::Stage::Succeeded;
        if (publish && !nested_) {
            owner_->last = result.value;
            owner_->last_results = std::move(captured);
        }
        retire();
        if (!success && !details.empty()) {
            bounded_append(summary, "; ");
            bounded_append(summary, readable_text(details));
        }
        emit(summary, !success);
    }

    void snapshot() {
        progress();
        if (!prepared() || Core::terminal(result.stage)) return;
        const auto disposition = run_ ? run_->disposition() : suite_disposition_;
        const auto error = run_ ? run_->error() : suite_error_;
        std::size_t passed = 0;
        std::string details;
        if (error.failure.code != Core::Code::None)
            bounded_append(details, "line " + std::to_string(error.line) + ": " +
                std::string(Core::Presentation::code_name(error.failure.code)) + "; ");
        // Put the failing assertion first so long successful transcripts cannot
        // hide its actual/expected values when the console report is bounded.
        const auto append_assertion = [&](const Script::Assertion& assertion) {
            bounded_append(details, assertion_text(assertion) + "; ");
        };
        for (const auto& assertion : assertions()) {
            if (assertion.passed) ++passed;
            else append_assertion(assertion);
        }
        for (const auto& assertion : assertions()) if (assertion.passed) append_assertion(assertion);
        std::array<bool, suite_names + 1> retained_results{};
        for (const auto& named : results()) if (named.available) {
            if (named.request_id < retained_results.size()) {
                if (retained_results[named.request_id]) continue;
                retained_results[named.request_id] = true;
            }
            bounded_append(details, named_text(named) + "; ");
        }
        const auto retained = results();
        std::vector<Script::NamedResult> captured(retained.begin(), retained.end());
        complete(disposition, error.line, std::move(details), passed, true, std::move(captured));
    }

    void prepare(std::string source) {
        if (source.size() > Script::max_file_bytes || !Core::valid_utf8(source)) {
            complete(Script::Disposition::Invalid, 0, "FAIL Invalid source size or UTF-8");
            return;
        }
        if (suite_source(source)) {
            auto plan = prepare_suite(source, owner_->config);
            if (!plan) {
                complete(Script::Disposition::Invalid, plan.error().line, "FAIL Invalid suite line " +
                    std::to_string(plan.error().line) + ": " + std::string(Core::Presentation::code_name(plan.error().failure.code)));
                return;
            }
            assertions_ = plan->assertions;
            suite_ = std::move(*plan);
            deadline_ = family_->deadline;
            next_step_ = {};
            emit("Loaded " + readable_text(script_) + ": " + std::to_string(assertions_) + " assertions (suite)");
            return;
        }
        // This fresh client is dedicated to this run, even after many commands
        // have filled the interactive console's own retained session.
        client_ = std::make_shared<OwnedConnection>(owner_->service, context_);
        if (const auto blocked = blocked_source(source, owner_->config)) {
            complete(Script::Disposition::Invalid, *blocked, "FAIL Unsupported live control command");
            return;
        }
        const Script::Channels channels{{client_->context(), client_->session()}, std::nullopt};
        auto plan = Script::prepare(client_->registry(), channels, source);
        if (!plan) {
            complete(Script::Disposition::Invalid, plan.error().line, "FAIL Invalid line " +
                std::to_string(plan.error().line) + ": " +
                std::string(Core::Presentation::code_name(plan.error().failure.code)));
            return;
        }
        assertions_ = plan->assertions();
        if (plan->fixture() != owner_->config.fixture) {
            complete(Script::Disposition::Invalid, 0,
                "FAIL Invalid fixture: expected fixture.load " + owner_->config.fixture + " (uses the current live state; does not reset it)");
            return;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline_ - std::chrono::steady_clock::now());
        if (remaining <= std::chrono::milliseconds::zero()) {
            complete(Script::Disposition::Incomplete, 0, "FAIL Limit: script preparation exceeded the 10 second run deadline");
            return;
        }
        run_ = std::make_unique<Script::Run>(std::move(*plan), client_->registry(), remaining);
        next_step_ = {};
        emit("Loaded " + readable_text(script_) + ": " + std::to_string(assertions_) + " assertions");
    }

    Script::Disposition suite_step() {
        if (std::chrono::steady_clock::now() >= deadline_) {
            if (suite_child_) suite_child_->close();
            suite_error_ = {suite_->statements[suite_cursor_].line, {Core::Code::Limit}};
            return suite_disposition_ = Script::Disposition::Incomplete;
        }
        const auto& statement = suite_->statements[suite_cursor_];
        if (statement.kind == SuiteStatement::Call) {
            if (!suite_child_) suite_child_ = std::make_shared<ScriptWork>(owner_, statement.path, context_, shared_from_this());
            suite_child_->step();
            auto& named = suite_->results[statement.output];
            named.request_id = statement.output + 1;
            named.available = true;
            named.result = suite_child_->result;
            if (!Core::terminal(named.result.stage)) return suite_disposition_;
            if (named.result.value.type != Core::Type::Record)
                named.result.value = report_value(Script::Disposition::Incomplete, statement.path, 0, 0, 0,
                    "Child execution could not produce a report: " + std::string(Core::Presentation::code_name(named.result.failure.code)));
            // A child's failed test is data. It never aborts the suite driver.
            named.result.stage = Core::Stage::Succeeded;
            named.result.failure = {};
            suite_child_.reset();
        } else if (statement.kind == SuiteStatement::Await) {
            auto& destination = suite_->results[statement.output];
            const auto name = destination.name;
            const auto line = destination.line;
            destination = suite_->results[statement.source];
            destination.name = name;
            destination.line = line;
        } else if (statement.kind == SuiteStatement::Expect) {
            const auto& named = suite_->results[statement.source];
            Script::Assertion assertion{statement.line, statement.reference, report_schema().children[statement.field],
                statement.expected, {}, false, false};
            if (named.available && named.result.value.type == Core::Type::Record) {
                const auto& values = std::get<Core::Value::Children>(named.result.value.data);
                if (statement.field < values.size()) {
                    assertion.actual = values[statement.field];
                    assertion.executed = true;
                    assertion.passed = assertion.actual == assertion.expected;
                }
            }
            if (!assertion.passed && suite_error_.failure.code == Core::Code::None)
                suite_error_ = {statement.line, {Core::Code::Type}};
            suite_assertions_.push_back(std::move(assertion));
        } else {
            return suite_disposition_ = suite_error_.failure.code == Core::Code::None ?
                Script::Disposition::Passed : Script::Disposition::Failed;
        }
        ++suite_cursor_;
        return suite_disposition_;
    }

public:
    ScriptWork(std::shared_ptr<State> owner, std::string script, Core::Context context, std::shared_ptr<ScriptWork> parent = {})
        : owner_(std::move(owner)), script_(std::move(script)), context_(std::move(context)), parent_(parent),
          family_(parent ? parent->family_ : nullptr), ancestry_(parent ? parent->ancestry_ : std::vector<std::string>{}),
          nested_(bool(parent)) {
        if (parent && !context_.same_scope(parent->context_))
            throw std::invalid_argument("Nested live scripts require the parent's exact context");
        ancestry_.push_back(std::filesystem::path(script_).lexically_normal().generic_string());
        result.value = report_value(Script::Disposition::Running, script_, 0, 0, 0, "Waiting to execute script");
    }
    ~ScriptWork() override { if (!Core::terminal(result.stage)) close(); }

    void step() noexcept override {
        if (Core::terminal(result.stage)) return;
        std::optional<FamilyStep> family_step;
        try {
            if (!owner_->accepting) { close(); return; }
            if (!admitted_) {
                if (ancestry_.size() > script_depth || std::ranges::find(ancestry_.begin(), ancestry_.end() - 1, ancestry_.back()) != ancestry_.end() - 1) {
                    complete(Script::Disposition::Invalid, 0, "FAIL Script cycle or maximum nesting depth exceeded", 0, false);
                    return;
                }
                const auto parent = parent_.lock();
                const auto active = owner_->active.lock();
                if ((nested_ && (!parent || !family_ || !active || active->family_ != family_ || family_->leaf.lock() != parent)) ||
                    (!nested_ && active && active.get() != this)) {
                    complete(Script::Disposition::Invalid, 0, "FAIL Another console script is running", 0, false);
                    if (!nested_) { result.stage = Core::Stage::Refused; result.failure = {Core::Code::Conflict}; }
                    return;
                }
                if (!nested_) {
                    family_ = std::make_shared<State::Family>();
                    owner_->active = shared_from_this();
                }
                family_->leaf = shared_from_this();
                admitted_ = true;
                deadline_ = std::chrono::steady_clock::now() + Script::max_wall_time;
                family_step.emplace(owner_, family_, *this);
                result.stage = Core::Stage::Pending;
                emit("Running " + readable_text(script_));
                if (Core::terminal(result.stage) || stopping()) return;
            }
            if (!family_step) family_step.emplace(owner_, family_, *this);
            if (!prepared() && std::chrono::steady_clock::now() >= deadline_) {
                complete(Script::Disposition::Incomplete, 0, "FAIL Limit: script read exceeded the 10 second run deadline");
                return;
            }
            if (!read_started_) {
                read_started_ = true;
                if (!script_path(script_)) {
                    complete(Script::Disposition::Invalid, 0, "FAIL Expected a relative .console script path");
                    return;
                }
                // read_source checks every directory component without following
                // symlinks and bounds regular-file bytes before and during reads.
                if (owner_->reader) {
                    source_ = owner_->reader(owner_->root, script_);
                    if (!source_.valid()) throw std::runtime_error("Script reader returned an invalid future");
                }
                else prepare(Runtime::read_source(owner_->root, script_));
            }
            if (source_.valid()) {
                if (source_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                    if (!emitted_read_pending_) {
                        emitted_read_pending_ = true;
                        emit("Pending " + readable_text(script_) + ": reading script");
                        if (Core::terminal(result.stage) || stopping()) return;
                    }
                    result.value = report_value(Script::Disposition::Running, script_, 0, 0, 0, "Reading script");
                    result.stage = Core::Stage::Pending;
                    return;
                }
                prepare(source_.get());
            }
            if (Core::terminal(result.stage) || stopping()) return;
            const auto now = std::chrono::steady_clock::now();
            if (prepared() && now >= next_step_) {
                next_step_ = now + step_interval;
                struct Executing {
                    State& state;
                    ScriptWork* previous;
                    Executing(State& state, ScriptWork* work) : state(state), previous(state.executing) { state.executing = work; }
                    ~Executing() { state.executing = previous; }
                } executing(*owner_, this);
                const auto outcome = run_ ? run_->step() : suite_step();
                if (stopping()) return;
                progress();
                if (!prepared() || Core::terminal(result.stage) || stopping()) return;
                if (outcome != Script::Disposition::Running) { snapshot(); return; }
            }
            result.value = report_value(Script::Disposition::Running, script_, 0, assertions_, 0, "Running live console assertions");
            result.stage = Core::Stage::Pending;
        } catch (const std::exception& error) {
            try {
                if (suite_child_) suite_child_->close();
                if (run_) run_->close(Script::Disposition::Incomplete);
                std::string details = "FAIL ";
                bounded_append(details, error.what());
                complete(prepared() ? Script::Disposition::Incomplete : Script::Disposition::Invalid, 0, std::move(details));
            } catch (...) { retire(); result.stage = Core::Stage::Failed; result.failure = {Core::Code::Allocation}; }
        } catch (...) {
            retire(); result.stage = Core::Stage::Failed; result.failure = {Core::Code::Allocation};
        }
    }

    void close() noexcept override {
        if (Core::terminal(result.stage)) return;
        if (family_ && stepping_) {
            family_->cancel_requested = true;
            result.stage = Core::Stage::Pending;
            return;
        }
        try {
            if (run_) { run_->close(); snapshot(); }
            else if (suite_) {
                if (suite_child_) {
                    suite_child_->close();
                    const auto& statement = suite_->statements[suite_cursor_];
                    auto& named = suite_->results[statement.output];
                    named.request_id = statement.output + 1;
                    named.available = true;
                    named.result = suite_child_->result;
                    named.result.stage = Core::Stage::Succeeded;
                    named.result.failure = {};
                }
                suite_disposition_ = Script::Disposition::Cancelled;
                suite_error_ = {suite_->statements[suite_cursor_].line, {Core::Code::Cancelled}};
                snapshot();
            }
            else complete(Script::Disposition::Cancelled, 0, "FAIL Cancelled before script execution");
        } catch (...) { retire(); result.stage = Core::Stage::Failed; result.failure = {Core::Code::Allocation}; }
    }
};

class LiveScripts::ReturnWork final : public Core::Work {
    std::shared_ptr<State> owner_;
    std::string command_;
    Core::Context context_;
    std::shared_ptr<Core::Presentation::Connection> client_;
    Core::Schema schema_;
    bool submitted_ = false;

    void finish(std::string stage, Core::Code error, std::string value = {}, bool ok = false) {
        result.value = Core::Value::record({Core::Value::boolean(ok), Core::Value::text(std::move(stage)),
            Core::Value::text(std::string(Core::Presentation::code_name(error))), Core::Value::text(std::move(value))});
        result.stage = Core::Stage::Succeeded;
        if (client_) client_->close();
    }
public:
    ReturnWork(std::shared_ptr<State> owner, std::string command, Core::Context context) : owner_(std::move(owner)), command_(std::move(command)), context_(std::move(context)) {
        result.value = Core::Value::record({Core::Value::boolean(false), Core::Value::text("queued"),
            Core::Value::text(std::string(Core::Presentation::code_name(Core::Code::None))), Core::Value::text("")});
    }
    void step() noexcept override {
        if (Core::terminal(result.stage)) return;
        try {
            if (!owner_->accepting) { close(); return; }
            if (!submitted_) {
                const auto parsed = Core::parse(command_);
                if (!parsed || parsed->tokens.empty()) { finish("invalid", parsed ? Core::Code::Syntax : parsed.error().code); return; }
                const auto& name = parsed->tokens.front().text;
                if (name == owner_->config.run_command || name == owner_->config.call_command || name == owner_->config.return_command ||
                    std::ranges::find(owner_->config.blocked_commands, name) != owner_->config.blocked_commands.end()) {
                    finish("invalid", Core::Code::Unsupported);
                    return;
                }
                client_ = std::make_shared<OwnedConnection>(owner_->service, context_);
                auto bound = Core::bind_text(client_->registry(), client_->context(), command_);
                if (!bound) { finish("invalid", bound.error().code); return; }
                schema_ = bound->descriptor().result;
                const auto submitted = client_->session().submit(1, *bound);
                if (!submitted) { finish("invalid", submitted.error().code); return; }
                submitted_ = true;
            }
            const auto pumped = client_->session().pump();
            if (Core::terminal(result.stage)) return;
            if (!pumped) { finish("failed", pumped.error().code); return; }
            const auto current = client_->session().lookup(1);
            if (!current) { finish("failed", current.error().code); return; }
            const auto& inner = **current;
            if (!Core::terminal(inner.stage)) {
                result.value = Core::Value::record({Core::Value::boolean(false), Core::Value::text("pending"),
                    Core::Value::text(std::string(Core::Presentation::code_name(Core::Code::None))), Core::Value::text("")});
                result.stage = Core::Stage::Pending;
                return;
            }
            finish(std::string(Core::Presentation::stage_name(inner.stage)), inner.failure.code,
                human_value(inner.value, schema_, Core::max_output - 256), inner.stage == Core::Stage::Succeeded);
        } catch (...) {
            try { finish("failed", Core::Code::Owner); }
            catch (...) { result.stage = Core::Stage::Failed; result.failure = {Core::Code::Allocation}; }
        }
    }
    void close() noexcept override {
        if (Core::terminal(result.stage)) return;
        try {
            if (client_) client_->close();
            finish("cancelled", Core::Code::Cancelled);
        } catch (...) { result.stage = Core::Stage::Failed; result.failure = {Core::Code::Allocation}; }
    }
};

LiveScripts::LiveScripts(std::shared_ptr<Service> service, Config config, Reader reader, Output output)
    : state_(std::make_shared<State>()) {
    if (!service) throw std::invalid_argument("Live console scripts require a console service");
    if (config.script_root.empty() || config.fixture.empty() || config.fixture.size() > Core::max_text || !Core::valid_utf8(config.fixture))
        throw std::invalid_argument("Live console scripts require an approved root and fixture name");
    const std::array names{config.run_command, config.call_command, config.return_command, config.last_command, config.result_command};
    for (std::size_t first = 0; first < names.size(); ++first) {
        if (names[first].empty()) throw std::invalid_argument("Live console command names cannot be empty");
        for (std::size_t other = first + 1; other < names.size(); ++other)
            if (names[first] == names[other]) throw std::invalid_argument("Live console command names must be distinct");
    }
    state_->service = std::move(service);
    state_->root = std::filesystem::absolute(config.script_root).lexically_normal();
    state_->config = std::move(config);
    state_->reader = std::move(reader);
    state_->output = std::move(output);
    Core::Descriptor descriptor;
    descriptor.name = state_->config.run_command;
    descriptor.help = "Runs a relative .console script against the current live state; fixture.load " + state_->config.fixture + " does not reset it";
    descriptor.domain = "scenario";
    descriptor.kind = Core::Kind::Action;
    descriptor.timing = Core::Timing::OwnerProgress;
    descriptor.rights = state_->config.run_rights;
    descriptor.arguments = {{"script", {}}};
    descriptor.result = report_schema();
    auto added = state_->service->registry().add<std::string>(descriptor,
        [state = state_](const Core::Context& context, std::string script) {
            return std::make_shared<ScriptWork>(state, std::move(script), context);
        });
    if (!added) throw std::runtime_error("Cannot register live run command");
    registrations_.push_back(std::move(*added));
    descriptor.name = state_->config.call_command;
    descriptor.help = "Runs a child script and returns its report; failed assertions remain inspectable data";
    auto call = state_->service->registry().add<std::string>(descriptor,
        [state = state_](const Core::Context& context, std::string script) {
            auto parent = state->executing ? state->executing->shared_from_this() : std::shared_ptr<ScriptWork>{};
            return std::make_shared<ScriptWork>(state, std::move(script), context, std::move(parent));
        });
    if (!call) throw std::runtime_error("Cannot register live child command");
    registrations_.push_back(std::move(*call));
    Core::Descriptor wrapped = descriptor;
    wrapped.name = state_->config.return_command;
    wrapped.help = "Executes a quoted command and returns ok, stage, error and readable value without throwing test failures";
    wrapped.arguments = {{"command", {}}};
    wrapped.arguments[0].schema.text_limit = Core::max_line;
    wrapped.result = return_schema();
    auto returned = state_->service->registry().add<std::string>(std::move(wrapped),
        [state = state_](const Core::Context& context, std::string command) {
            std::erase_if(state->wrappers, [](const auto& weak) {
                const auto work = weak.lock();
                return !work || Core::terminal(work->result.stage);
            });
            if (state->wrappers.size() >= Core::max_requests) throw std::runtime_error("Command envelope capacity exhausted");
            auto work = std::make_shared<ReturnWork>(state, std::move(command), context);
            state->wrappers.push_back(work);
            return work;
        });
    if (!returned) throw std::runtime_error("Cannot register live return command");
    registrations_.push_back(std::move(*returned));
    descriptor.name = state_->config.last_command;
    descriptor.help = "Shows the most recent completed live console script report, assertions and captured results";
    descriptor.kind = Core::Kind::Query;
    descriptor.timing = Core::Timing::OwnerImmediate;
    descriptor.rights = state_->config.query_rights;
    descriptor.arguments.clear();
    auto last = state_->service->registry().add<>(std::move(descriptor), [state = state_](const Core::Context&) {
        return std::make_shared<ReportWork>([state] { return state->last; });
    });
    if (!last) throw std::runtime_error("Cannot register live report command");
    registrations_.push_back(std::move(*last));
    Core::Descriptor captured;
    captured.name = state_->config.result_command;
    captured.help = "Shows one named command result from the most recently completed script, including actual inspected values";
    captured.domain = "scenario";
    captured.kind = Core::Kind::Query;
    captured.timing = Core::Timing::OwnerImmediate;
    captured.rights = state_->config.query_rights;
    captured.arguments = {{"name", {}}};
    captured.result.text_limit = Core::max_output;
    auto result = state_->service->registry().add<std::string>(std::move(captured),
        [state = state_](const Core::Context&, std::string name) {
            return std::make_shared<ReportWork>([state, name = std::move(name)] {
                const auto found = std::ranges::find(state->last_results, name, &Script::NamedResult::name);
                if (found == state->last_results.end()) return Core::Value::text("No captured result named " + readable_text(name));
                std::string output;
                bounded_append(output, "result " + found->name + " line " + std::to_string(found->line) + " ", Core::max_output);
                if (!found->available) bounded_append(output, "not executed", Core::max_output);
                else {
                    bounded_append(output, std::string(Core::Presentation::stage_name(found->result.stage)) + " error=" +
                        std::string(Core::Presentation::code_name(found->result.failure.code)) + " ", Core::max_output);
                    bounded_append(output, human_value(found->result.value, found->schema, Core::max_output), Core::max_output);
                }
                return Core::Value::text(std::move(output));
            });
        });
    if (!result) throw std::runtime_error("Cannot register live result command");
    registrations_.push_back(std::move(*result));
}

LiveScripts::~LiveScripts() { close(); }

void LiveScripts::close() noexcept {
    if (!state_->accepting) return;
    state_->accepting = false;
    if (auto active = state_->active.lock()) active->close();
    for (const auto& weak : state_->wrappers) if (auto work = weak.lock()) work->close();
    state_->wrappers.clear();
    registrations_.clear();
}

}
