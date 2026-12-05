#include <cheryl/tools/console/model.h>
#include <cheryl/tools/console/command-buffer.h>
#include <cheryl/tools/console/bindings.h>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace CE::Tools::Console::Presentation {
    Connection::~Connection() = default;

    namespace {
        constexpr std::array builtins = {
            std::pair<std::string_view, std::string_view>{"alias", "alias [name [commands]] - Define or list command aliases."},
            std::pair<std::string_view, std::string_view>{"bind", "bind <key|modifier+key> [commands] - Set or inspect a binding."},
            std::pair<std::string_view, std::string_view>{"bindlist", "List bound keys and commands."},
            std::pair<std::string_view, std::string_view>{"key_listboundkeys", "List bound keys and commands."},
            std::pair<std::string_view, std::string_view>{"unbind", "unbind <key|modifier+key> - Remove a binding."},
            std::pair<std::string_view, std::string_view>{"unbindall", "Remove all key bindings."},
            std::pair<std::string_view, std::string_view>{"unalias", "unalias <name> - Remove a command alias."},
            std::pair<std::string_view, std::string_view>{"unaliasall", "Remove all command aliases."},
            std::pair<std::string_view, std::string_view>{"toggleconsole", "Open or close the developer console."},
            std::pair<std::string_view, std::string_view>{"clear", "Clear the console output."},
            std::pair<std::string_view, std::string_view>{"echo", "echo <text> - Print text to the console."},
            std::pair<std::string_view, std::string_view>{"exit", "Close the application."},
            std::pair<std::string_view, std::string_view>{"find", "find <text> - Search command names and descriptions."},
            std::pair<std::string_view, std::string_view>{"help", "help [command] - List commands or show command usage."},
            std::pair<std::string_view, std::string_view>{"namespaces", "List available command namespaces; use find <namespace>. to explore."},
            std::pair<std::string_view, std::string_view>{
                "log_level", "log_level [trace|debug|info|warn|error|critical|off] - Filter retained engine logs by severity."
            },
            std::pair<std::string_view, std::string_view>{
                "log_filter", "log_filter [logger substring] - Include matching logger names; \"\" clears."
            },
            std::pair<std::string_view, std::string_view>{
                "log_exclude", "log_exclude [logger substring] - Hide matching logger names; \"\" clears."
            },
            std::pair<std::string_view, std::string_view>{"log_status", "Show retained engine log counts, filters, and capture loss."},
            std::pair<std::string_view, std::string_view>{"quit", "Close the application."}
        };

        bool builtin(std::string_view name) {
            return std::ranges::any_of(builtins, [name](const auto& command) { return command.first == name; });
        }

        std::string_view trimmed(std::string_view line) {
            const auto first = line.find_first_not_of(" \t");
            if (first == std::string_view::npos)
                return {};
            const auto last = line.find_last_not_of(" \t");
            return line.substr(first, last - first + 1);
        }

        Core::Failure original_failure(Core::Failure failure, std::size_t offset, std::size_t command_size, std::size_t target_size) {
            const auto position = [&](std::size_t byte) {
                if (byte <= offset)
                    return byte;
                if (byte >= offset + target_size)
                    return byte - target_size + command_size;
                return offset + std::min(byte - offset, command_size);
            };
            const auto end = position(failure.offset + failure.length);
            failure.offset = position(failure.offset);
            failure.length = end - failure.offset;
            return failure;
        }

        bool contains(std::string_view text, std::string_view search) {
            const auto lower = [](unsigned char byte) { return byte >= 'A' && byte <= 'Z' ? byte + ('a' - 'A') : byte; };
            return std::ranges::search(text, search, [lower](char left, char right) {
                return lower(static_cast<unsigned char>(left)) == lower(static_cast<unsigned char>(right));
            }).begin() != text.end();
        }

        constexpr std::array<std::string_view, 7> log_levels = {"trace", "debug", "info", "warn", "error", "critical", "off"};

        bool visible(const CE::Logging::Record& record, const LogFilter& filter) {
            return record.level >= filter.minimum_level && filter.minimum_level != CE::Logging::Level::off &&
                   (filter.include_logger.empty() || contains(record.logger, filter.include_logger)) &&
                   (filter.exclude_logger.empty() || !contains(record.logger, filter.exclude_logger));
        }

        Core::Checked<std::string> echo_text(std::string_view text, std::size_t offset) {
            std::string result;
            bool quoted = false, escaping = false;
            for (std::size_t index = 0; index < text.size(); ++index) {
                const char byte = text[index];
                if (escaping) {
                    if (byte != '"' && byte != '\\')
                        return std::unexpected(Core::Failure{Core::Code::Syntax, offset + index, 1});
                    result += byte;
                    escaping = false;
                } else if (quoted && byte == '\\')
                    escaping = true;
                else if (byte == '"')
                    quoted = !quoted;
                else
                    result += byte;
            }
            if (quoted || escaping)
                return std::unexpected(Core::Failure{Core::Code::Syntax, offset, text.size()});
            return result;
        }

        std::size_t prefix_size(std::string_view text, std::size_t bytes) {
            bytes = std::min(bytes, text.size());
            while (bytes && bytes < text.size() && (static_cast<unsigned char>(text[bytes]) & 0xc0) == 0x80)
                --bytes;
            return bytes;
        }

        bool append(std::string& output, std::string_view text, std::size_t limit = Model::output_bytes) {
            const auto count = prefix_size(text, limit > output.size() ? limit - output.size() : 0);
            output.append(text.substr(0, count));
            return count == text.size();
        }

        bool unsafe(std::uint32_t codepoint) {
            return codepoint < 32 || (codepoint >= 127 && codepoint <= 159) || codepoint == 0x2028 || codepoint == 0x2029 ||
                   (codepoint >= 0x202a && codepoint <= 0x202e) || (codepoint >= 0x2066 && codepoint <= 0x2069);
        }

        std::pair<std::uint32_t, std::size_t> scalar(std::string_view text, std::size_t offset) {
            const auto first = static_cast<unsigned char>(text[offset]);
            const std::size_t length = first < 0x80 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
            std::uint32_t codepoint = first & (length == 1 ? 0x7f : length == 2 ? 0x1f : length == 3 ? 0x0f : 0x07);
            for (std::size_t index = 1; index < length; ++index)
                codepoint = (codepoint << 6) | (static_cast<unsigned char>(text[offset + index]) & 0x3f);
            return {codepoint, length};
        }

        std::optional<Core::Failure> input_failure(std::string_view line) {
            if (line.size() > Model::command_bytes)
                return Core::Failure{Core::Code::Limit, Model::command_bytes, line.size() - Model::command_bytes};
            if (!Core::valid_utf8(line))
                return Core::Failure{Core::Code::Encoding, 0, line.size()};
            for (std::size_t offset = 0; offset < line.size();) {
                const auto [codepoint, length] = scalar(line, offset);
                if (unsafe(codepoint))
                    return Core::Failure{Core::Code::Encoding, offset, length};
                offset += length;
            }
            return {};
        }

        std::string type_text(const Core::Schema& schema) {
            using enum Core::Type;
            switch (schema.type) {
            case Boolean: return "boolean";
            case Unsigned: return std::format("unsigned [0, {}] {}", schema.unsigned_max, schema.unit);
            case Integer: return std::format("integer [{}, {}] {}", schema.integer_min, schema.integer_max, schema.unit);
            case Scalar: return "scalar " + schema.unit + (schema.unit_optional ? " (unit suffix optional)" : "");
            case Text: return std::format("UTF-8 text ({} bytes)", schema.text_limit);
            case Handle: return "handle/alias: " + schema.domain;
            case Record: return "record";
            case List: return std::format("list ({} entries)", schema.count);
            case Enumeration: {
                std::string choices = "one of:";
                for (const auto& choice : schema.choices)
                    append(choices, " " + display_text(choice));
                return choices;
            }
            }
            return "unknown";
        }

        bool value_text(std::string& output, const Core::Value& value, const Core::Schema& schema,
                        std::size_t limit, std::size_t depth = 0) {
            using enum Core::Type;
            if (output.size() >= limit)
                return false;
            if (depth > Core::max_depth) {
                append(output, "[depth limit]", limit);
                return false;
            }
            bool complete = true;
            const auto put = [&](std::string_view text) { complete &= append(output, text, limit); };
            switch (value.type) {
            case Boolean: put(std::get<bool>(value.data) ? "true" : "false"); break;
            case Unsigned: put(std::to_string(std::get<std::uint64_t>(value.data))); break;
            case Integer: put(std::to_string(std::get<std::int64_t>(value.data))); break;
            case Scalar: put(std::format("{}", std::get<double>(value.data))); break;
            case Text: put("\"" + display_text(std::get<std::string>(value.data)) + "\""); break;
            case Enumeration: {
                const auto index = std::get<Core::Enum>(value.data).index;
                put(index < schema.choices.size() ? display_text(schema.choices[index]) : std::to_string(index));
                break;
            }
            case Handle: {
                const auto& handle = std::get<Core::Handle>(value.data);
                put(std::format("{}#{}", display_text(handle.domain()), handle.key()));
                break;
            }
            case Record:
            case List: {
                const auto& children = std::get<Core::Value::Children>(value.data);
                put(value.type == Record ? "{" : "[");
                for (std::size_t index = 0; index < children.size() && index < Core::max_nodes && output.size() < limit; ++index) {
                    if (index)
                        put(", ");
                    if (value.type == Record && index < schema.fields.size())
                        put(display_text(schema.fields[index]) + ": ");
                    const auto child = value.type == List ? 0 : index;
                    complete &= value_text(output, children[index], child < schema.children.size() ? schema.children[child] : Core::Schema{}, limit, depth + 1);
                }
                put(value.type == Record ? "}" : "]");
                break;
            }
            }
            return complete;
        }

        std::string result_text(const Entry& entry) {
            constexpr std::string_view omitted = "\n[value truncated at byte limit; retained typed result remains owned]";
            std::string rendered;
            if (entry.result.stage != Core::Stage::Succeeded)
                rendered += std::format("[{}]\n", stage_name(entry.result.stage));
            if (entry.result.failure.code != Core::Code::None)
                rendered += std::format(
                    "Error: {} at UTF-8 bytes [{}, {})\n", code_name(entry.result.failure.code), entry.result.failure.offset,
                    entry.result.failure.offset + entry.result.failure.length
                );
            if (entry.result.stage != Core::Stage::Queued) {
                std::string value;
                if (!value_text(value, entry.result.value, entry.schema, Core::max_output)) {
                    value.resize(prefix_size(value, Core::max_output - omitted.size()));
                    value += omitted;
                }
                rendered += value + '\n';
            }
            return rendered;
        }

        std::string stream_text(std::string_view text) {
            if (!Core::valid_utf8(text))
                return "[invalid UTF-8]";
            std::string rendered;
            while (!text.empty()) {
                const auto whitespace = text.find_first_of("\n\r\t");
                rendered += display_text(text.substr(0, whitespace));
                if (whitespace == std::string_view::npos)
                    break;
                rendered += text[whitespace];
                text.remove_prefix(whitespace + 1);
            }
            return rendered;
        }

        std::string quote(std::string_view token) {
            if (token.find_first_of(" \t\"'\\;/") == std::string_view::npos)
                return std::string{token};
            std::string result = "\"";
            for (const auto character : token) {
                if (character == '\\' || character == '"')
                    result += '\\';
                result += character;
            }
            return result + '"';
        }
    }

    struct Model::Live {
        struct Stream {
            Core::BoundRequest request;
            std::string line;
            bool cleanup;
            std::uint64_t source;
            std::uint64_t retained = 0;
            std::unique_ptr<Core::Session> session;
        };
        struct Held {
            Core::BoundRequest request;
            std::uint64_t source;
        };
        struct Prepared {
            BindingEvent event;
            bool routed_toggle;
        };
        std::shared_ptr<CE::Logging::RecordBuffer> log_buffer;
        std::shared_ptr<std::function<void(std::string_view, bool)>> output_sink;
        LogFilter log_filter;
        std::uint64_t log_after = 0;
        Core::CommandBuffer buffer;
        Bindings bindings;
        std::vector<Stream> stream;
        std::vector<Held> held, active;
        std::map<std::uint64_t, std::vector<std::string>> releases;
        std::vector<BindingEvent> events;
        std::vector<Prepared> prepared_events;
        std::set<std::string> touched;
        std::set<std::uint64_t> retired;
        bool prepared = false, prepared_blocked = false, configured = false, cleared = false;
        std::uint64_t toggles = 0;
        bool console_lane = false, buffering = false;
        bool pumping = false, closing = false, close_requested = false, release_requested = false;
        bool emitting_output = false;
        static constexpr std::size_t pending_limit = 1024;
    };

    Model::Model(std::shared_ptr<Connection> connection)
    : live_(std::make_unique<Live>()), client_(std::move(connection)) {
        if (!client_) throw std::invalid_argument("Console Model requires an owned connection");
        entries_.reserve(Core::max_requests);
        scope_ = client_->scope();
        notice_ = "Type namespaces to list command namespaces, or help for all commands.\n";
    }
    Model::~Model() { close(); }

    bool Model::accepting() const noexcept {
        return !closed_ && !live_->pumping && !live_->emitting_output && !live_->closing && !live_->close_requested &&
               client_->session().accepting();
    }

    void Model::set_log_buffer(std::shared_ptr<CE::Logging::RecordBuffer> buffer) {
        live_->log_buffer = std::move(buffer);
        live_->log_after = 0;
    }

    void Model::set_output_sink(std::function<void(std::string_view, bool)> sink) {
        live_->output_sink = sink ? std::make_shared<std::function<void(std::string_view, bool)>>(std::move(sink)) : nullptr;
    }

    void Model::emit_output(std::string_view text, bool error) {
        if (!live_->output_sink || live_->emitting_output)
            return;
        live_->emitting_output = true;
        try {
            // Keep both callable and text alive when the callback disconnects itself.
            const auto sink = live_->output_sink;
            const std::string owned{text};
            (*sink)(owned, error);
        } catch (...) {
            live_->output_sink = {};
        }
        live_->emitting_output = false;
    }

    bool Model::set_log_filter(LogFilter filter) {
        if (filter.minimum_level < CE::Logging::Level::trace || filter.minimum_level > CE::Logging::Level::off ||
            filter.include_logger.size() > Core::max_text || filter.exclude_logger.size() > Core::max_text ||
            !Core::valid_utf8(filter.include_logger) || !Core::valid_utf8(filter.exclude_logger))
            return false;
        live_->log_filter = std::move(filter);
        return true;
    }

    const LogFilter& Model::log_filter() const noexcept {
        return live_->log_filter;
    }

    bool Model::reserved(std::string_view command) const {
        const bool meta = command == "alias" || command == "unalias" || command == "unaliasall";
        return client_->registry().registered(command_target(command)) || (!meta && builtin(command));
    }

    std::string_view Model::command_target(std::string_view command) const noexcept {
        auto& registry = client_->registry();
        if (registry.registered(command))
            return command;
        if ((command == "quit" || command == "exit") && registry.registered("app.quit"))
            return "app.quit";
        if (command == "exit" && registry.registered("quit"))
            return "quit";
        if (command == "echo" && registry.registered("app.echo"))
            return "app.echo";
        return command;
    }

    std::vector<Core::Descriptor> Model::commands() const {
        auto& registry = client_->registry();
        const auto context = client_->context();
        auto descriptors = registry.commands(context);
        for (const auto& [name, description] : builtins) {
            const auto target = command_target(name);
            if (registry.registered(target)) {
                if (target != name)
                    if (auto descriptor = registry.describe(target, context)) {
                        descriptor->name = name;
                        descriptors.push_back(std::move(*descriptor));
                    }
            } else if (name != "quit" && name != "exit") {
                Core::Descriptor descriptor;
                descriptor.name = name;
                descriptor.help = description;
                descriptors.push_back(std::move(descriptor));
            }
        }
        for (const auto& alias : live_->buffer.aliases()) {
            if (!reserved(alias.name)) {
                Core::Descriptor descriptor;
                descriptor.name = alias.name;
                descriptor.help = "alias: " + alias.body;
                descriptors.push_back(std::move(descriptor));
            }
        }
        std::ranges::sort(descriptors, {}, &Core::Descriptor::name);
        return descriptors;
    }

    void Model::remember(std::string_view line) {
        if (history_.empty() || history_.back() != line) {
            while (!history_.empty() && (history_.size() >= history_count || history_bytes_ + line.size() > history_bytes)) {
                history_bytes_ -= history_.front().size();
                history_.erase(history_.begin());
                history_trimmed_ = true;
            }
            history_.emplace_back(line);
            history_bytes_ += line.size();
        }
        history_cursor_ = history_.size();
        draft_.clear();
    }

    void Model::refuse(std::string_view line, Core::Failure failure) {
        failure_ = failure;
        notice_.clear();
        if (live_->buffering)
            return;
        std::string message;
        if (!line.empty()) {
            message = "] ";
            append(message, display_text(line.substr(0, prefix_size(line, command_bytes))), 8192 - 256);
            message += '\n';
        }
        append(message, std::format("Error: {} at UTF-8 bytes [{}, {})\n", code_name(failure.code), failure.offset,
                                   failure.offset + failure.length), 8192);
        if (line.size() > command_bytes)
            append(message, "[command exceeds capacity]\n", 8192);
        write(std::move(message), 0, true);
    }

    void Model::write(std::string text, std::uint64_t request, bool error) {
        while (!display_.empty() && (display_.size() >= 512 || display_bytes_ + text.size() > output_bytes)) {
            display_bytes_ -= display_.front().text.size();
            display_.erase(display_.begin());
            output_trimmed_ = true;
        }
        display_bytes_ += text.size();
        display_.push_back({request, std::move(text), std::chrono::system_clock::now()});
        if (!live_->output_sink)
            return;
        if (request)
            emit_output("] " + display_text(display_.back().text) + '\n', error);
        else
            emit_output(display_.back().text, error);
    }

    bool Model::submit(std::string_view line) {
        if (const auto failure = input_failure(line)) {
            refuse(line, *failure);
            return false;
        }
        if (!accepting() || live_->pumping) {
            refuse(line, {live_->pumping || live_->emitting_output ? Core::Code::Reentrant : Core::Code::Expired});
            return false;
        }
        if (trimmed(line).empty())
            return true;
        remember(line);
        const auto accepted = run(line, false);
        if (live_->close_requested)
            close();
        return accepted;
    }

    bool Model::run(std::string_view text, bool streamed, std::uint64_t source, bool cleanup) {
        failure_.reset();
        notice_.clear();
        const auto toggles = live_->toggles;
        Core::Checked<void> result;
        {
            live_->buffering = true;
            struct Reset {
                bool& buffering;
                ~Reset() { buffering = false; }
            } reset{live_->buffering};
            result = live_->buffer.run(
                text,
                [&](std::string_view line) -> Core::Checked<void> {
                    const bool original = !streamed && trimmed(text) == trimmed(line);
                    if (execute(original ? text : line, streamed, source, cleanup))
                        return {};
                    auto failure = failure_.value_or(Core::Failure{Core::Code::Owner});
                    if (original) {
                        const auto offset = static_cast<std::size_t>(trimmed(text).data() - text.data());
                        failure.offset = failure.offset >= offset ? failure.offset - offset : 0;
                    }
                    return std::unexpected(failure);
                },
                [&](std::string_view name) { return reserved(name); }, [&](std::string_view output) { write(std::string{output}); }
            );
        }
        const auto failure = result ? std::optional<Core::Failure>{} : std::optional{result.error()};
        if (toggles != live_->toggles)
            release_bindings();
        else
            binding_events();
        if (failure) {
            refuse(text, *failure);
            return false;
        }
        failure_.reset();
        return true;
    }

    bool Model::execute(std::string_view line, bool streamed, std::uint64_t source, bool cleanup) {
        const auto command_line = trimmed(line);
        if (command_line.empty())
            return true;
        const auto separator = command_line.find_first_of(" \t");
        const auto typed_command = command_line.substr(0, separator);
        const auto arguments = separator == std::string_view::npos ? std::string_view{} : trimmed(command_line.substr(separator));
        auto& registry = client_->registry();
        std::string normalized{typed_command};
        std::ranges::transform(normalized, normalized.begin(), [](unsigned char byte) {
            return byte >= 'A' && byte <= 'Z' ? byte + 'a' - 'A' : byte;
        });
        const auto command = registry.registered(typed_command) ? typed_command : std::string_view{normalized};
        const auto context = client_->context();
        const auto target = command_target(command);
        // Hidden registrations must still bind through their authority gate.
        const bool registered = registry.registered(target);
        if (builtin(command) && !registered) {
            failure_.reset();
            notice_.clear();
            if (command == "bind" || command == "unbind" || command == "unbindall" || command == "bindlist" ||
                command == "key_listboundkeys") {
                // Meta command bodies have their own limit; typed command arguments keep Core's limits.
                const auto parts = Core::command_tokens(line);
                if (!parts) {
                    refuse(line, parts.error());
                    return false;
                }
                const auto& tokens = *parts;
                if (command == "bind" && tokens.size() == 1) {
                    write("bind <key|modifier+key> [commands]\n");
                    return true;
                }
                if ((command == "bind" && tokens.size() < 2) || (command == "unbind" && tokens.size() != 2) ||
                    (command != "bind" && command != "unbind" && tokens.size() != 1)) {
                    refuse(line, {Core::Code::Arguments, line.size(), 0});
                    return false;
                }
                if (command == "bind" && tokens.size() == 2) {
                    const auto key = Bindings::canonical_key(tokens[1]);
                    if (!key) {
                        refuse(line, key.error());
                        return false;
                    }
                    const auto bound = live_->bindings.lookup(*key);
                    write(quote(*key) + (bound ? " = " + quote(*bound) : " is not bound") + '\n');
                } else if (command == "bind") {
                    std::string body;
                    for (std::size_t index = 2; index < tokens.size(); ++index) {
                        if (index != 2)
                            body += ' ';
                        body += tokens[index];
                    }
                    const auto key = Bindings::canonical_key(tokens[1]);
                    if (!key) {
                        refuse(line, key.error());
                        return false;
                    }
                    const auto trigger = key->substr(key->rfind('+') == std::string::npos ? 0 : key->rfind('+') + 1);
                    const auto result = live_->bindings.bind(*key, body);
                    if (!result) {
                        refuse(line, result.error());
                        return false;
                    }
                    live_->touched.insert(trigger);
                } else if (command == "unbind") {
                    const auto key = Bindings::canonical_key(tokens[1]);
                    if (!key) {
                        refuse(line, key.error());
                        return false;
                    }
                    live_->touched.insert(key->substr(key->rfind('+') == std::string::npos ? 0 : key->rfind('+') + 1));
                    const auto result = live_->bindings.unbind(*key);
                    if (!result) {
                        refuse(line, result.error());
                        return false;
                    }
                } else if (command == "unbindall") {
                    live_->cleared = true;
                    live_->bindings.clear();
                } else {
                    for (const auto& binding : live_->bindings.definitions())
                        write(quote(binding.key) + " " + quote(binding.command) + '\n');
                }
                auto releases = live_->bindings.take_releases();
                if (live_->prepared)
                    for (const auto& release : releases)
                        live_->retired.insert(release.source);
                live_->events.insert(
                    live_->events.end(), std::make_move_iterator(releases.begin()), std::make_move_iterator(releases.end())
                );
                return true;
            }
            if (command == "echo") {
                const auto text = echo_text(arguments, arguments.empty() ? line.size() : static_cast<std::size_t>(arguments.data() - line.data()));
                if (!text) {
                    refuse(line, text.error());
                    return false;
                }
                write("] " + std::string{line} + '\n' + *text + '\n');
                return true;
            }
            const auto parsed = Core::parse(line);
            if (!parsed) {
                refuse(line, parsed.error());
                return false;
            }
            const auto count = parsed->tokens.size();
            if ((command == "help" && count > 2) || (command == "find" && count != 2) ||
                ((command == "clear" || command == "quit" || command == "exit" || command == "toggleconsole" || command == "namespaces") &&
                 count != 1)) {
                refuse(line, {Core::Code::Arguments, line.size(), 0});
                return false;
            }
            if (command == "log_level" || command == "log_filter" || command == "log_exclude" || command == "log_status") {
                if (count > (command == "log_status" ? 1u : 2u)) {
                    refuse(line, {Core::Code::Arguments, line.size(), 0});
                    return false;
                }
                auto filter = live_->log_filter;
                if (count == 2) {
                    const auto& argument = parsed->tokens[1];
                    if (command == "log_level") {
                        const auto level = std::ranges::find(log_levels, argument.text);
                        if (level == log_levels.end()) {
                            refuse(line, {Core::Code::Range, argument.offset, argument.length});
                            return false;
                        }
                        filter.minimum_level = static_cast<CE::Logging::Level>(level - log_levels.begin());
                    } else if (command == "log_filter")
                        filter.include_logger = argument.text;
                    else
                        filter.exclude_logger = argument.text;
                    if (!set_log_filter(std::move(filter))) {
                        refuse(line, {Core::Code::Limit, argument.offset, argument.length});
                        return false;
                    }
                }
                std::string result = std::format(
                    "log_level={} include=\"{}\" exclude=\"{}\"\n", log_levels[static_cast<std::size_t>(live_->log_filter.minimum_level)],
                    display_text(live_->log_filter.include_logger), display_text(live_->log_filter.exclude_logger)
                );
                if (command == "log_status") {
                    if (live_->log_buffer) {
                        const auto snapshot = live_->log_buffer->snapshot(live_->log_after);
                        const auto shown =
                            std::ranges::count_if(snapshot.records, [&](const auto& record) { return visible(record, live_->log_filter); });
                        result += std::format(
                            "retained={} matching={} filtered={} dropped={} truncated={}\n", snapshot.records.size(), shown,
                            snapshot.records.size() - shown, snapshot.dropped_records, snapshot.truncated_records
                        );
                        result += "Capture follows compiled and logger levels; file/stdio completion is independent.\n";
                    } else
                        result += "Engine log capture is not attached.\n";
                }
                write("] " + std::string{line} + '\n' + result);
                return true;
            }
            if (command == "toggleconsole") {
                ++live_->toggles;
                return true;
            }
            if (command == "clear") {
                display_.clear();
                display_bytes_ = 0;
                if (live_->log_buffer)
                    live_->log_after = live_->log_buffer->snapshot().latest_sequence;
                output_trimmed_ = history_trimmed_ = false;
                return true;
            }
            if (command == "help") {
                help(count == 2 ? parsed->tokens[1].text : std::string_view{});
                write("] " + std::string{line} + '\n' + notice_);
                notice_.clear();
                return true;
            }
            if (command == "namespaces") {
                std::set<std::string> names;
                for (const auto& descriptor : commands()) {
                    const auto dot = descriptor.name.find('.');
                    if (dot != std::string::npos && dot != 0)
                        names.insert(descriptor.name.substr(0, dot));
                }
                std::string result = names.empty() ? "No command namespaces.\n" : "Command namespaces:\n";
                for (const auto& name : names)
                    result += name + ".*\n";
                result += "Use find <namespace>. to explore; help lists all commands; help <command> shows usage.\n";
                write("] " + std::string{line} + '\n' + result);
                return true;
            }
            if (command == "find") {
                const auto& search = parsed->tokens[1].text;
                std::string result;
                for (const auto& descriptor : commands())
                    if (contains(descriptor.name, search) || contains(descriptor.help, search))
                        append(result, descriptor.name + " - " + display_text(descriptor.help) + '\n', 16384);
                if (result.empty())
                    result = "No matching commands.\n";
                write("] " + std::string{line} + '\n' + result);
                return true;
            }
            refuse(line, {Core::Code::Unsupported});
            return false;
        }
        const auto bind = [&]() -> Core::Checked<Core::BoundRequest> {
            if ((command.starts_with('+') || command.starts_with('-')) && arguments.empty()) {
                const auto descriptor = registry.describe(target, context);
                if (!descriptor)
                    return std::unexpected(descriptor.error());
                if (descriptor->arguments.size() == 1 && descriptor->arguments.front().schema.type == Core::Type::Unsigned)
                    return registry.bind(target, {Core::Value::unsigned_integer(source)}, context);
            }
            if (command == "echo") {
                const auto descriptor = registry.describe(target, context);
                if (!descriptor)
                    return std::unexpected(descriptor.error());
                if (descriptor->arguments.size() == 1 && descriptor->arguments[0].schema.type == Core::Type::Text &&
                    !arguments.starts_with(descriptor->arguments[0].name + '=')) {
                    const auto text = echo_text(arguments, arguments.empty() ? line.size() : static_cast<std::size_t>(arguments.data() - line.data()));
                    if (!text)
                        return std::unexpected(text.error());
                    return registry.bind(target, {Core::Value::text(*text)}, context);
                }
            }
            if (target == typed_command)
                return Core::bind_text(registry, context, line);
            const auto offset = static_cast<std::size_t>(typed_command.data() - line.data());
            std::string translated{line};
            translated.replace(offset, typed_command.size(), target);
            auto bound = Core::bind_text(registry, context, translated);
            if (!bound)
                return std::unexpected(original_failure(bound.error(), offset, typed_command.size(), target.size()));
            return bound;
        };
        auto bound = bind();
        if (!bound) {
            refuse(line, bound.error());
            return false;
        }
        const bool prefixed = target.starts_with('+') || target.starts_with('-');
        if (prefixed && bound->descriptor().timing != Core::Timing::OwnerImmediate) {
            refuse(line, {Core::Code::Unsupported});
            return false;
        }
        if (streamed || prefixed) {
            if (!cleanup && live_->stream.size() >= Live::pending_limit) {
                refuse(line, {Core::Code::Capacity});
                return false;
            }
            auto holder = source;
            const auto& descriptor = bound->descriptor();
            const bool sourced = descriptor.arguments.size() == 1 && descriptor.arguments.front().schema.type == Core::Type::Unsigned;
            if (prefixed && sourced)
                holder = std::get<std::uint64_t>(bound->arguments().front().data);
            auto positive = std::string{target};
            if (prefixed)
                positive.front() = '+';
            const auto matches = [&](const Live::Held& held) { return held.request.descriptor().name == positive; };
            const auto same_holder = [&](const Live::Held& held) {
                return matches(held) && held.source == holder &&
                       (descriptor.arguments.empty() || sourced || std::ranges::equal(held.request.arguments(), bound->arguments()));
            };
            if (prefixed && target.front() == '+' && live_->held.size() >= Live::pending_limit &&
                !std::ranges::any_of(live_->held, same_holder)) {
                refuse(line, {Core::Code::Capacity});
                return false;
            }
            Live::Stream scheduled{*bound, std::string{line}, cleanup, holder, 0, {}};
            if (live_->stream.size() == live_->stream.capacity())
                live_->stream.reserve(std::max<std::size_t>(8, live_->stream.capacity() * 2));
            // Zero-argument host commands receive effective transitions. Source-aware
            // commands receive every source and can implement richer button state.
            if (prefixed && descriptor.arguments.empty()) {
                if (target.front() == '+') {
                    if (std::ranges::any_of(live_->held, same_holder))
                        return true;
                    const bool already = std::ranges::any_of(live_->held, matches) || std::ranges::any_of(live_->active, matches);
                    live_->held.push_back({*bound, holder});
                    if (already)
                        return true;
                } else {
                    std::erase_if(live_->held, [&](const auto& held) { return matches(held) && (!holder || held.source == holder); });
                    if (holder && std::ranges::any_of(live_->held, matches))
                        return true;
                }
            } else if (prefixed && target.front() == '+') {
                if (!std::ranges::any_of(live_->held, same_holder))
                    live_->held.push_back({*bound, holder});
            } else if (prefixed) {
                std::erase_if(live_->held, [&](const auto& held) { return matches(held) && (!holder || same_holder(held)); });
            }
            live_->stream.push_back(std::move(scheduled));
            failure_.reset();
            notice_.clear();
            return true;
        }
        if (entries_.size() >= Core::max_requests || next_id_ == std::numeric_limits<std::uint64_t>::max()) {
            refuse(line, {Core::Code::Capacity});
            write("Request capacity reached; retained IDs are never evicted. Create a new Model for a fresh session.\n", 0, true);
            return false;
        }
        Live::Stream scheduled{*bound, std::string{line}, false, 0, next_id_, {}};
        if (live_->stream.size() == live_->stream.capacity())
            live_->stream.reserve(std::max<std::size_t>(8, live_->stream.capacity() * 2));
        entries_.push_back({next_id_, std::string{line}, bound->descriptor().result, {}});
        const auto submitted = client_->session().submit(next_id_, *bound);
        if (!submitted) {
            entries_.pop_back();
            refuse(line, submitted.error());
            return false;
        }
        live_->stream.push_back(std::move(scheduled));
        ++next_id_;
        entries_.back().result = **submitted;
        write(std::string{line}, entries_.back().id);
        failure_.reset();
        notice_.clear();
        return true;
    }

    void Model::refresh() {
        for (auto& entry : entries_) {
            const auto completed = Core::terminal(entry.result.stage);
            const auto result = client_->session().lookup(entry.id);
            if (result)
                entry.result = **result;
            if (!completed && Core::terminal(entry.result.stage) && live_->output_sink)
                emit_output(result_text(entry), entry.result.stage != Core::Stage::Succeeded);
        }
    }
    void Model::pump_stream() {
        for (auto& pending : live_->stream) {
            if (live_->close_requested && !pending.cleanup)
                continue;
            if (pending.retained) {
                const auto pumped = client_->session().pump_request(pending.retained);
                if (!pumped)
                    refuse(pending.line, pumped.error());
                continue;
            }
            if (pending.cleanup && pending.request.descriptor().name.starts_with('-') && pending.request.arguments().empty()) {
                auto positive = pending.request.descriptor().name;
                positive.front() = '+';
                if (!std::ranges::any_of(live_->active, [&](const auto& held) { return held.request.descriptor().name == positive; }))
                    continue;
            }
            if (!pending.session) {
                pending.session = std::make_unique<Core::Session>(client_->context(), 1);
                const auto accepted = pending.session->submit(1, pending.request);
                if (!accepted) {
                    refuse(pending.line, accepted.error());
                    continue;
                }
            }
            static_cast<void>(pending.session->pump());
            const auto result = pending.session->lookup(1);
            if (!result || !Core::terminal((*result)->stage))
                continue;
            const auto& name = pending.request.descriptor().name;
            const bool prefixed = name.starts_with('+') || name.starts_with('-');
            if (prefixed) {
                auto positive = name;
                positive.front() = '+';
                const bool zero = pending.request.arguments().empty();
                const bool sourced = pending.request.descriptor().arguments.size() == 1 &&
                                     pending.request.descriptor().arguments.front().schema.type == Core::Type::Unsigned;
                const auto same_name = [&](const Live::Held& held) { return held.request.descriptor().name == positive; };
                const auto same_body = [&](const Live::Held& held) {
                    return same_name(held) && (zero || std::ranges::equal(held.request.arguments(), pending.request.arguments()));
                };
                if ((*result)->stage == Core::Stage::Succeeded) {
                    if (name.front() == '+') {
                        if (!std::ranges::any_of(live_->active, same_body))
                            live_->active.push_back({pending.request, pending.source});
                    } else {
                        const bool clear = zero || (sourced && !pending.source);
                        std::erase_if(live_->active, [&](const auto& held) { return clear ? same_name(held) : same_body(held); });
                    }
                } else if (name.front() == '+') {
                    std::erase_if(live_->held, [&](const auto& held) {
                        return same_name(held) && (zero || (held.source == pending.source && same_body(held))) &&
                               !std::ranges::any_of(live_->active, [&](const auto& active) {
                                   return active.request.same_body(held.request);
                               });
                    });
                }
            }
            if ((*result)->stage != Core::Stage::Succeeded) {
                write("] " + display_text(pending.line) + "\n[" + std::string{stage_name((*result)->stage)} + "]\n", 0, true);
                if ((*result)->failure.code != Core::Code::None)
                    refuse({}, (*result)->failure);
            } else if (!pending.request.descriptor().name.starts_with('+') && !pending.request.descriptor().name.starts_with('-')) {
                std::string value;
                static_cast<void>(value_text(value, (*result)->value, pending.request.descriptor().result, Core::max_output));
                write(value + '\n');
            }
        }
        std::erase_if(live_->stream, [&](const auto& pending) {
            if (live_->close_requested && !pending.cleanup)
                return true;
            if (pending.retained) {
                const auto result = client_->session().lookup(pending.retained);
                return !result || Core::terminal((*result)->stage);
            }
            if (!pending.session)
                return true;
            const auto result = pending.session->lookup(1);
            return !result || Core::terminal((*result)->stage);
        });
    }

    void Model::pump() {
        if (live_->pumping || live_->emitting_output) {
            refuse({}, {Core::Code::Reentrant});
            return;
        }
        if (!closed_ && !client_->context().live())
            close();
        live_->pumping = true;
        try {
            if (!closed_) {
                pump_stream();
                if (!live_->close_requested) {
                    std::array<std::uint64_t, Core::max_requests> retained{};
                    std::ranges::transform(entries_, retained.begin(), &Entry::id);
                    const auto pumped = client_->session().pump_remaining(std::span{retained}.first(entries_.size()));
                    if (!pumped)
                        refuse({}, pumped.error());
                }
            }
            refresh();
        } catch (...) {
            live_->pumping = false;
            throw;
        }
        live_->pumping = false;
        if (live_->close_requested)
            close();
        else if (live_->release_requested) {
            live_->release_requested = false;
            release_bindings();
        }
    }

    void Model::binding_events() {
        auto events = std::move(live_->events);
        live_->events.clear();
        for (const auto& event : events) {
            if (event.released) {
                const auto found = live_->releases.find(event.source);
                if (found == live_->releases.end())
                    continue;
                auto lines = std::move(found->second);
                live_->releases.erase(found);
                // Release aliases were resolved at press, so redefining/removing
                // an alias while held cannot replace its pending cleanup.
                for (const auto& line : lines) {
                    const auto result = live_->buffer.run(
                        line,
                        [&](std::string_view leaf) -> Core::Checked<void> {
                            if (execute(leaf, true, event.source, true))
                                return {};
                            return std::unexpected(failure_.value_or(Core::Failure{Core::Code::Owner}));
                        },
                        [&](std::string_view name) {
                            return (name != "alias" && name != "unalias" && name != "unaliasall") || reserved(name);
                        },
                        [&](std::string_view output) { write(std::string{output}); }
                    );
                    if (!result)
                        refuse(line, result.error());
                }
            } else {
                if (event.command.starts_with('+')) {
                    auto negative = event.command;
                    negative.front() = '-';
                    auto lines = live_->buffer.expand(negative, [&](std::string_view name) { return reserved(name); });
                    if (!lines) {
                        refuse(event.command, lines.error());
                        continue;
                    }
                    live_->releases[event.source] = std::move(*lines);
                }
                static_cast<void>(run(event.command, true, event.source));
            }
        }
    }

    bool Model::toggle_command(std::string_view command) const {
        const auto expanded = live_->buffer.expand(command, [&](std::string_view name) { return reserved(name); });
        if (!expanded || expanded->size() != 1)
            return false;
        auto name = std::string{trimmed(expanded->front())};
        if (client_->registry().registered(name) || client_->registry().registered("toggleconsole"))
            return false;
        std::ranges::transform(name, name.begin(), [](unsigned char byte) { return byte >= 'A' && byte <= 'Z' ? byte + 'a' - 'A' : byte; });
        return name == "toggleconsole";
    }

    void Model::configure_toggle(std::optional<CE::Input::KeyboardKey> key) {
        if (live_->configured)
            return;
        if (!key) {
            live_->configured = true;
            return;
        }
        const auto name = Bindings::key_name(*key);
        if (name.empty())
            throw std::invalid_argument("Console toggle requires a known physical key");
        if (!live_->cleared && !live_->touched.contains(name)) {
            const auto result = live_->bindings.bind(name, "toggleconsole");
            if (!result)
                throw std::runtime_error("Cannot install the console toggle binding");
        }
        live_->configured = true;
    }

    std::vector<std::uint64_t>
    Model::prepare_bindings(std::span<const CE::Input::Events::Record> records, bool admitted, bool console_selected) {
        if (closed_)
            return {};
        if (live_->pumping || live_->prepared)
            throw std::logic_error("Console binding preparation cannot be reentered");
        if (console_selected && !live_->console_lane)
            release_bindings();
        live_->console_lane = console_selected;
        live_->prepared = true;
        live_->prepared_blocked = std::ranges::any_of(records, [](const auto& record) { return !record.to_gameplay; });
        live_->prepared_events.clear();
        live_->retired.clear();
        struct Reset {
            Live& live;
            bool complete = false;
            ~Reset() {
                if (!complete) {
                    live.prepared = false;
                    live.prepared_events.clear();
                }
            }
        } reset{*live_};
        std::vector<std::uint64_t> toggles;
        const auto collect = [&](std::span<const CE::Input::Events::Record> batch, std::uint64_t sequence) {
            auto events = live_->bindings.handle(batch, (admitted || console_selected) && accepting());
            for (auto& event : events) {
                const bool toggle = !event.released && toggle_command(event.command);
                if (toggle)
                    toggles.push_back(sequence);
                live_->prepared_events.push_back({std::move(event), toggle});
            }
        };
        if (records.empty())
            collect({}, 0);
        for (auto record : records) {
            // Discover console shortcuts before toolkit delivery even when another
            // focus owner suppresses gameplay. Commit still honors that veto.
            record.to_gameplay = true;
            collect(std::span{&record, 1}, record.sequence);
        }
        reset.complete = true;
        return toggles;
    }

    void Model::handle_bindings(std::span<const CE::Input::Events::Record> records, bool admitted, bool console_selected) {
        if (closed_)
            return;
        if (live_->pumping || live_->emitting_output) {
            refuse({}, {Core::Code::Reentrant});
            return;
        }
        const auto first = live_->stream.size();
        const auto toggles = live_->toggles;
        bool routed_toggle = false, blocked = false;
        if (live_->prepared) {
            blocked = live_->prepared_blocked;
            auto events = std::move(live_->prepared_events);
            live_->prepared_events.clear();
            live_->prepared = false;
            routed_toggle = std::ranges::any_of(events, &Live::Prepared::routed_toggle);
            for (auto& prepared : events) {
                if (prepared.event.released || (admitted && !blocked && !routed_toggle && !live_->retired.contains(prepared.event.source)))
                    live_->events.push_back(std::move(prepared.event));
            }
            live_->retired.clear();
        } else {
            if (console_selected && !live_->console_lane)
                release_bindings();
            live_->console_lane = console_selected;
            std::vector<CE::Input::Events::Record> console_records;
            if (console_selected) {
                console_records.assign(records.begin(), records.end());
                for (auto& record : console_records)
                    record.to_gameplay = true;
                records = console_records;
            }
            auto events = live_->bindings.handle(records, (admitted || console_selected) && accepting());
            for (auto& event : events)
                if (event.released || admitted || (console_selected && toggle_command(event.command)))
                    live_->events.push_back(std::move(event));
        }
        binding_events();
        if (blocked || routed_toggle || toggles != live_->toggles) {
            // A console transition vetoes the complete binding batch, including
            // gameplay commands encountered before its toggle.
            if (first < live_->stream.size())
                live_->stream.erase(
                    std::remove_if(
                        live_->stream.begin() + static_cast<std::ptrdiff_t>(first), live_->stream.end(),
                        [](const auto& command) { return !command.cleanup; }
                    ),
                    live_->stream.end()
                );
            release_bindings();
        } else if (!admitted && !console_selected)
            release_bindings();
    }

    void Model::release_held(bool all) {
        std::set<std::string> zero_argument;
        auto candidates = live_->held;
        for (const auto& active : live_->active)
            if (!std::ranges::any_of(candidates, [&](const auto& held) { return held.request.same_body(active.request); }))
                candidates.push_back(active);
        for (const auto& held : candidates) {
            if (!all && !held.source)
                continue;
            if (held.request.arguments().empty()) {
                const auto& positive = held.request.descriptor().name;
                if ((!all &&
                     std::ranges::any_of(
                         live_->held, [&](const auto& other) { return !other.source && other.request.descriptor().name == positive; }
                     )) ||
                    !zero_argument.insert(positive).second)
                    continue;
            }
            auto negative = held.request.descriptor().name;
            negative.front() = '-';
            std::vector<Core::Value> arguments{held.request.arguments().begin(), held.request.arguments().end()};
            auto request = client_->registry().bind(negative, std::move(arguments), client_->context());
            if (request && request->descriptor().timing == Core::Timing::OwnerImmediate &&
                !std::ranges::any_of(live_->stream, [&](const auto& pending) { return pending.request.same_body(*request); }))
                live_->stream.push_back({std::move(*request), negative, true, held.source, 0, {}});
        }
        std::erase_if(live_->held, [&](const auto& held) { return all || held.source; });
    }

    void Model::release_bindings() {
        if (closed_)
            return;
        if (live_->pumping) {
            live_->release_requested = true;
            return;
        }
        auto events = live_->bindings.release();
        if (live_->prepared)
            for (const auto& event : events)
                live_->retired.insert(event.source);
        live_->events.insert(live_->events.end(), std::make_move_iterator(events.begin()), std::make_move_iterator(events.end()));
        binding_events();
        release_held(false);
    }

    std::uint64_t Model::console_toggles() const noexcept {
        return live_->toggles;
    }

    std::string Model::configuration() const {
        return "unbindall\nunaliasall\n" + live_->buffer.export_aliases() + live_->bindings.export_bindings();
    }

    bool Model::restore_configuration(std::string_view text) {
        if (!accepting() || live_->pumping) {
            refuse({}, {live_->pumping ? Core::Code::Reentrant : Core::Code::Expired});
            return false;
        }
        // A serialized table can grow when quotes/backslashes are escaped.
        constexpr std::size_t limit = 2 * (Core::CommandBuffer::alias_bytes + 128 * 4096) + 32768;
        if (text.size() > limit || !Core::valid_utf8(text)) {
            refuse({}, {text.size() > limit ? Core::Code::Limit : Core::Code::Encoding});
            return false;
        }
        // Replay definitions only; reject command invocations from loaded text.
        std::vector<std::string> lines;
        while (!text.empty()) {
            const auto end = text.find('\n');
            const auto line = text.substr(0, end);
            const auto parts = Core::split_commands(line);
            if (!parts) {
                refuse(line, parts.error());
                return false;
            }
            for (const auto& part : *parts) {
                if (part.text.empty())
                    continue;
                const auto tokens = Core::command_tokens(part.text);
                if (!tokens || tokens->empty()) {
                    refuse(line, tokens ? Core::Failure{Core::Code::Syntax} : tokens.error());
                    return false;
                }
                const auto& name = tokens->front();
                if ((name != "bind" && name != "alias" && name != "unbindall" && name != "unaliasall") ||
                    client_->registry().registered(name)) {
                    refuse(line, {Core::Code::Unsupported});
                    return false;
                }
                lines.push_back(part.text);
            }
            if (end == std::string_view::npos)
                break;
            text.remove_prefix(end + 1);
        }
        for (const auto& line : lines)
            if (!run(line, true))
                return false;
        return true;
    }

    void Model::close() noexcept {
        if (closed_ || live_->closing)
            return;
        if (live_->pumping || live_->emitting_output) {
            live_->close_requested = true;
            return;
        }
        live_->closing = true;
        live_->close_requested = false;
        live_->prepared = false;
        live_->prepared_events.clear();
        live_->retired.clear();
        try {
            // Cancel unexecuted presses before flushing held releases.
            std::erase_if(live_->stream, [](const auto& pending) { return !pending.cleanup; });
            release_bindings();
            release_held(true);
            live_->pumping = true;
            pump_stream();
            live_->pumping = false;
        } catch (...) {
            live_->pumping = false;
        }
        live_->stream.clear();
        closed_ = true;
        client_->close();
    }

    void Model::help(std::string_view command) {
        notice_.clear();
        failure_.reset();
        const auto descriptors = commands();
        for (const auto& descriptor : descriptors) {
            if (!command.empty() && descriptor.name != command)
                continue;
            append(notice_, descriptor.name + " - " + display_text(descriptor.help) + "\n", 16384);
            for (const auto& argument : descriptor.arguments)
                append(notice_, "  " + argument.name + ": " + type_text(argument.schema) + "\n", 16384);
        }
        if (notice_.empty())
            notice_ = "No matching command.\n";
        if (notice_.size() >= 16384 - 64) {
            notice_.resize(prefix_size(notice_, 16384 - 64));
            notice_ += "\n[help truncated at byte limit]\n";
        }
        if (!live_->buffering) {
            emit_output(notice_, false);
            if (live_->close_requested && !live_->pumping)
                close();
        }
    }

    std::vector<std::string> Model::suggestions(std::string_view line) {
        if (!accepting())
            return {};
        if (const auto failure = input_failure(line)) {
            refuse(line, *failure);
            return {};
        }
        const auto slices = Core::split_commands(line, true);
        if (!slices || slices->empty())
            return {};
        const auto& active = slices->back();
        if (active.comment)
            return {};
        const auto parsed = Core::parse(active.text, true);
        if (!parsed) {
            const auto separator = active.text.find_first_of(" \t");
            const auto name = std::string_view{active.text}.substr(0, separator);
            if (parsed.error().code == Core::Code::Limit && (name == "bind" || name == "alias") && !client_->registry().registered(name))
                return {};
            auto failure = parsed.error();
            failure.offset += active.offset;
            refuse(line, failure);
            return {};
        }
        std::vector<std::string> completion;
        const auto count = parsed->tokens.size();
        const auto token = count ? std::string_view{parsed->tokens.front().text} : std::string_view{};
        const auto current = count && !parsed->trailing_space ? std::string_view{parsed->tokens.back().text} : std::string_view{};
        const auto argument = count ? count - (parsed->trailing_space ? 0 : 1) : 0;
        const auto add_commands = [&](std::string_view prefix) {
            for (const auto& descriptor : commands())
                if (descriptor.name.starts_with(prefix))
                    completion.push_back(descriptor.name);
        };
        if (count == 0 || (count == 1 && !parsed->trailing_space))
            add_commands(current);
        else if (!client_->registry().registered(token) && (token == "help" || token == "alias" || token == "unalias") && argument == 1) {
            if (token == "help")
                add_commands(current);
            else
                for (const auto& alias : live_->buffer.aliases())
                    if (alias.name.starts_with(current))
                        completion.push_back(alias.name);
        } else if (!client_->registry().registered(token) && (token == "bind" || token == "unbind") && argument == 1) {
            auto prefix = std::string{current};
            std::ranges::transform(prefix, prefix.begin(), [](unsigned char byte) {
                return byte >= 'a' && byte <= 'z' ? byte - 'a' + 'A' : byte;
            });
            const auto separator = prefix.rfind('+');
            const auto modifiers = separator == std::string::npos ? std::string{} : prefix.substr(0, separator + 1);
            const auto suffix = separator == std::string::npos ? prefix : prefix.substr(separator + 1);
            for (const auto& key : live_->bindings.keys())
                if (key.starts_with(suffix))
                    completion.push_back(modifiers + key);
        } else if (!client_->registry().registered(token) && token == "bind" && argument == 2)
            add_commands(current);
        else if (!client_->registry().registered(command_target(token)) && builtin(token))
            return {};
        else {
            const auto target = command_target(token);
            if (token == "echo") {
                const auto descriptor = client_->registry().describe(target, client_->context());
                if (!descriptor || (descriptor->arguments.size() == 1 && descriptor->arguments[0].schema.type == Core::Type::Text))
                    return {};
            }
            std::string translated = active.text;
            if (target != token)
                translated.replace(parsed->tokens.front().offset, token.size(), target);
            auto candidates = Core::complete(client_->registry(), client_->context(), translated);
            if (!candidates) {
                auto failure = target != token
                                   ? original_failure(candidates.error(), parsed->tokens.front().offset, token.size(), target.size())
                                   : candidates.error();
                failure.offset += active.offset;
                refuse(line, failure);
                return {};
            }
            completion = std::move(*candidates);
        }
        std::ranges::sort(completion);
        completion.erase(std::unique(completion.begin(), completion.end()), completion.end());
        std::vector<std::string> result;
        std::size_t bytes = 0;
        for (const auto& candidate : completion) {
            if (result.size() == suggestion_count || bytes + candidate.size() > suggestion_bytes)
                break;
            bytes += candidate.size();
            result.push_back(candidate);
        }
        return result;
    }

    std::string Model::complete(std::string_view line) {
        const auto candidates = suggestions(line);
        if (candidates.empty())
            return std::string{line.substr(0, prefix_size(line, command_bytes))};
        return complete(line, candidates.front());
    }

    std::string Model::complete(std::string_view line, std::string_view candidate) {
        const auto candidates = suggestions(line);
        const auto slices = Core::split_commands(line, true);
        if (!slices || slices->empty() || std::ranges::find(candidates, candidate) == candidates.end())
            return std::string{line.substr(0, prefix_size(line, command_bytes))};
        const auto& active = slices->back();
        const auto parsed = Core::parse(active.text, true);
        if (!parsed)
            return std::string{line};
        std::string completed{line};
        if (!parsed->tokens.empty() && !parsed->trailing_space) {
            const auto& token = parsed->tokens.back();
            completed.resize(active.offset + token.offset);
            if (token.equals)
                completed += token.text.substr(0, *token.equals + 1);
        }
        completed += quote(candidate);
        if (!completed.ends_with('='))
            completed += ' ';
        if (completed.size() > command_bytes) {
            refuse(line, {Core::Code::Limit});
            return std::string{line};
        }
        return completed;
    }

    std::string Model::previous(std::string_view current) {
        if (history_cursor_ == history_.size())
            draft_ = std::string{current.substr(0, prefix_size(current, command_bytes))};
        if (history_cursor_)
            --history_cursor_;
        return history_cursor_ < history_.size() ? history_[history_cursor_] : draft_;
    }
    std::string Model::next() {
        if (history_cursor_ < history_.size())
            ++history_cursor_;
        return history_cursor_ < history_.size() ? history_[history_cursor_] : draft_;
    }

    std::string Model::text() const {
        constexpr std::string_view omitted = "[output truncated: showing recent entries; retained typed results remain owned]\n\n";
        std::string history;
        if (history_trimmed_)
            history = "[history truncated: oldest entries discarded at the count/byte limit]\n\n";
        const auto snapshot = live_->log_buffer ? live_->log_buffer->snapshot(live_->log_after) : CE::Logging::RecordSnapshot{};
        std::string log_notice;
        if (snapshot.dropped_records || snapshot.truncated_records)
            log_notice = std::format("[engine log: {} dropped, {} truncated]\n", snapshot.dropped_records, snapshot.truncated_records);
        const std::size_t available = output_bytes - history.size() - notice_.size() - omitted.size() - log_notice.size();
        std::vector<std::string> recent;
        std::size_t used = 0;
        bool trimmed = false;
        auto display = display_.rbegin();
        auto record = snapshot.records.rbegin();
        while (display != display_.rend() || record != snapshot.records.rend()) {
            while (record != snapshot.records.rend() && !visible(*record, live_->log_filter))
                ++record;
            if (display == display_.rend() && record == snapshot.records.rend())
                break;
            std::string rendered;
            if (record != snapshot.records.rend() && (display == display_.rend() || record->time > display->time)) {
                const bool structured = record->source == CE::Logging::RecordSource::Logger;
                rendered = structured ? std::format(
                    "[{}][{}] {}\n", log_levels[static_cast<std::size_t>(record->level)], display_text(record->logger),
                    display_text(record->message)
                ) : stream_text(record->message);
                // Escaping control characters can expand a retained message substantially.
                if (rendered.size() > Core::max_output) {
                    rendered.resize(prefix_size(rendered, Core::max_output - 32));
                    rendered += structured ? " [log display truncated]\n" : " [log display truncated]";
                }
                ++record;
            } else {
                rendered = display->text;
                if (display->request) {
                    const auto& entry = entries_[display->request - 1];
                    rendered = "] " + display_text(entry.line) + '\n';
                    rendered += result_text(entry);
                }
                ++display;
            }
            if (rendered.size() > available - used) {
                trimmed = true;
                break;
            }
            used += rendered.size();
            recent.push_back(std::move(rendered));
        }
        std::string output;
        output.reserve(history.size() + omitted.size() + used + notice_.size() + log_notice.size());
        output += history;
        if (output_trimmed_ || trimmed)
            output += omitted;
        output += log_notice;
        for (auto iterator = recent.rbegin(); iterator != recent.rend(); ++iterator)
            output += *iterator;
        output += notice_;
        return output;
    }

    std::string display_text(std::string_view text) {
        if (!Core::valid_utf8(text))
            return "[invalid UTF-8]";
        std::string result;
        for (std::size_t offset = 0; offset < text.size();) {
            const auto [codepoint, length] = scalar(text, offset);
            if (unsafe(codepoint))
                result += "[control]";
            else
                result.append(text.substr(offset, length));
            offset += length;
        }
        return result;
    }
    std::string escaped(std::string_view text) {
        std::string result;
        for (const auto character : text) {
            switch (character) {
            case '&': result += "&amp;"; break;
            case '<': result += "&lt;"; break;
            case '>': result += "&gt;"; break;
            case '"': result += "&quot;"; break;
            case '\'': result += "&#39;"; break;
            default: result += character;
            }
        }
        return result;
    }
    std::string_view stage_name(Core::Stage stage) noexcept {
        switch (stage) {
        case Core::Stage::Queued: return "queued";
        case Core::Stage::Pending: return "pending";
        case Core::Stage::Succeeded: return "succeeded";
        case Core::Stage::Refused: return "refused";
        case Core::Stage::Failed: return "failed";
        case Core::Stage::Cancelled: return "cancelled";
        }
        return "unknown";
    }
    std::string_view code_name(Core::Code code) noexcept {
        switch (code) {
        case Core::Code::None: return "none";
        case Core::Code::Unauthorized: return "unauthorized";
        case Core::Code::Expired: return "expired/closed";
        case Core::Code::UnknownCommand: return "unknown command";
        case Core::Code::Duplicate: return "duplicate";
        case Core::Code::Schema: return "schema";
        case Core::Code::Unsupported: return "unsupported";
        case Core::Code::Syntax: return "syntax";
        case Core::Code::Encoding: return "encoding/control character";
        case Core::Code::Limit: return "byte/token limit";
        case Core::Code::Type: return "type";
        case Core::Code::Range: return "range";
        case Core::Code::Arguments: return "arguments";
        case Core::Code::Conflict: return "conflict";
        case Core::Code::Unregistered: return "unregistered";
        case Core::Code::Capacity: return "capacity";
        case Core::Code::Allocation: return "allocation";
        case Core::Code::Owner: return "owner failure";
        case Core::Code::Cancelled: return "cancelled";
        case Core::Code::Reentrant: return "reentrant";
        }
        return "unknown";
    }
}
