#include <cheryl/tools/console/command-buffer.h>

#include <algorithm>
#include <new>
#include <optional>
#include <utility>

namespace CE::Tools::Console {
    namespace {
        bool space(char byte) {
            return byte == ' ' || byte == '\t';
        }

        std::string canonical(std::string_view text) {
            std::string result{text};
            for (char& byte : result)
                if (byte >= 'A' && byte <= 'Z')
                    byte = static_cast<char>(byte + ('a' - 'A'));
            return result;
        }

        bool meta(std::string_view name) {
            return name == "alias" || name == "unalias" || name == "unaliasall";
        }

        bool reserved_name(const CommandBuffer::Reserved& reserved, std::string_view original, std::string_view normalized) {
            return reserved && (reserved(original) || (original != normalized && reserved(normalized)));
        }

        bool valid_name(std::string_view name) {
            if (name.empty() || name.size() > CommandBuffer::alias_name)
                return false;
            if (name.front() == '+' || name.front() == '-')
                name.remove_prefix(1);
            return !name.empty() && std::ranges::all_of(name, [](unsigned char byte) {
                return (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') || byte == '_' || byte == '-' || byte == '.';
            });
        }

        Checked<std::string> word(std::string_view text, std::size_t& cursor, bool partial = false) {
            while (cursor < text.size() && space(text[cursor]))
                ++cursor;
            const auto start = cursor;
            std::string value;
            bool quoted = false, escaping = false;
            while (cursor < text.size()) {
                const auto byte = text[cursor];
                if (!quoted && !escaping && space(byte))
                    break;
                ++cursor;
                if (escaping) {
                    if (byte != '"' && byte != '\\')
                        return std::unexpected(Failure{Code::Syntax, cursor - 1, 1});
                    value += byte;
                    escaping = false;
                } else if (quoted && byte == '\\')
                    escaping = true;
                else if (byte == '"')
                    quoted = !quoted;
                else
                    value += byte;
                if (value.size() > CommandBuffer::alias_body)
                    return std::unexpected(Failure{Code::Limit, start, cursor - start});
            }
            if ((quoted || escaping) && !partial)
                return std::unexpected(Failure{Code::Syntax, start, cursor - start});
            return value;
        }

        Checked<std::vector<std::string>> words(std::string_view text, bool partial = false) {
            std::vector<std::string> result;
            std::size_t cursor = 0;
            while (cursor < text.size()) {
                while (cursor < text.size() && space(text[cursor]))
                    ++cursor;
                if (cursor == text.size())
                    break;
                if (result.size() == CommandBuffer::expansion_commands)
                    return std::unexpected(Failure{Code::Limit, cursor, text.size() - cursor});
                auto value = word(text, cursor, partial);
                if (!value)
                    return std::unexpected(value.error());
                result.push_back(std::move(*value));
            }
            return result;
        }

        std::string quote_alias(std::string_view text) {
            std::string result = "\"";
            for (const auto byte : text) {
                if (byte == '"' || byte == '\\')
                    result += '\\';
                result += byte;
            }
            return result + '"';
        }

        struct Origin {
            std::size_t offset, length;
        };

        class Expansion {
            const std::vector<Alias>& aliases_;
            const CommandBuffer::Reserved& reserved_;
            const CommandBuffer::Execute& execute_;
            std::vector<Alias> stack_;
            std::optional<Failure> failure_;
            std::size_t commands_ = 0, bytes_ = 0;
            bool exhausted_ = false;

            void record(Failure failure, const CommandSlice& slice, std::optional<Origin> origin) {
                if (failure_)
                    return;
                if (origin) {
                    failure.offset = origin->offset;
                    failure.length = origin->length;
                } else {
                    failure.offset = std::min(failure.offset, slice.text.size());
                    failure.length = std::min(failure.length, slice.text.size() - failure.offset);
                    failure.offset += slice.offset;
                }
                failure_ = failure;
            }

            void walk(std::span<const CommandSlice> commands, std::optional<Origin> origin) {
                for (const auto& command : commands) {
                    if (exhausted_)
                        break;
                    if (command.text.empty())
                        continue;
                    if (commands_ == CommandBuffer::expansion_commands || command.text.size() > CommandBuffer::expansion_bytes - bytes_) {
                        record({Code::Limit, 0, command.text.size()}, command, origin);
                        exhausted_ = true;
                        break;
                    }
                    ++commands_;
                    bytes_ += command.text.size();
                    std::size_t cursor = 0;
                    auto original = word(command.text, cursor);
                    if (!original) {
                        record(original.error(), command, origin);
                        continue;
                    }
                    const auto name = canonical(*original);
                    const auto found = std::ranges::find(aliases_, name, &Alias::name);
                    if (!meta(name) && found != aliases_.end() && !reserved_name(reserved_, *original, name)) {
                        const Alias selected = *found;
                        if (std::ranges::any_of(stack_, [&](const Alias& active) {
                                return active.name == selected.name && active.body == selected.body;
                            })) {
                            record({Code::Conflict, 0, cursor}, command, origin);
                            continue;
                        }
                        if (stack_.size() == CommandBuffer::expansion_depth) {
                            record({Code::Limit, 0, cursor}, command, origin);
                            continue;
                        }
                        auto expanded = split_commands(selected.body);
                        if (!expanded) {
                            record(expanded.error(), command, origin ? origin : std::optional{Origin{command.offset, command.text.size()}});
                            continue;
                        }
                        stack_.push_back(selected);
                        walk(*expanded, origin ? origin : std::optional{Origin{command.offset, command.text.size()}});
                        stack_.pop_back();
                    } else {
                        try {
                            auto result = execute_ ? execute_(command.text) : Checked<void>{std::unexpected(Failure{Code::Unsupported})};
                            if (!result)
                                record(result.error(), command, origin);
                        } catch (const std::bad_alloc&) {
                            throw;
                        } catch (...) {
                            record({Code::Owner, 0, cursor}, command, origin);
                        }
                    }
                }
            }

        public:
            Expansion(const std::vector<Alias>& aliases, const CommandBuffer::Reserved& reserved, const CommandBuffer::Execute& execute)
            : aliases_(aliases), reserved_(reserved), execute_(execute) {}

            Checked<void> run(std::span<const CommandSlice> commands) {
                walk(commands, {});
                if (failure_)
                    return std::unexpected(*failure_);
                return {};
            }
        };
    }

    Checked<std::vector<CommandSlice>> split_commands(std::string_view text, bool partial) {
        try {
            if (text.size() > CommandBuffer::expansion_bytes)
                return std::unexpected(Failure{Code::Limit, CommandBuffer::expansion_bytes, text.size() - CommandBuffer::expansion_bytes});
            if (!valid_utf8(text))
                return std::unexpected(Failure{Code::Encoding, 0, text.size()});
            std::vector<CommandSlice> result;
            std::size_t start = 0, quote = 0, end = text.size();
            bool quoted = false, escaping = false, comment = false;
            const auto append = [&](std::size_t stop, bool final) -> Checked<void> {
                while (start < stop && space(text[start]))
                    ++start;
                if (start != stop || final) {
                    if (result.size() == CommandBuffer::expansion_commands && start != stop)
                        return std::unexpected(Failure{Code::Limit, start, stop - start});
                    result.push_back({std::string{text.substr(start, stop - start)}, start});
                }
                return {};
            };
            for (std::size_t cursor = 0; cursor < text.size(); ++cursor) {
                const auto byte = text[cursor];
                if (comment) {
                    if (byte != '\r' && byte != '\n')
                        continue;
                    comment = false;
                    start = cursor + 1;
                    end = text.size();
                    if (byte == '\r' && cursor + 1 < text.size() && text[cursor + 1] == '\n')
                        start = ++cursor + 1;
                    continue;
                }
                if (escaping) {
                    if (byte != '"' && byte != '\\')
                        return std::unexpected(Failure{Code::Syntax, cursor, 1});
                    escaping = false;
                    continue;
                }
                if (quoted) {
                    if (byte == '\\')
                        escaping = true;
                    else if (byte == '"')
                        quoted = false;
                    else if (byte == '\r' || byte == '\n')
                        return std::unexpected(Failure{Code::Syntax, cursor, 1});
                    continue;
                }
                if (byte == '"') {
                    quoted = true;
                    quote = cursor;
                } else if (byte == '/' && cursor + 1 < text.size() && text[cursor + 1] == '/') {
                    auto appended = append(cursor, false);
                    if (!appended)
                        return std::unexpected(appended.error());
                    comment = true;
                    end = cursor;
                    start = text.size();
                    ++cursor;
                } else if (byte == ';' || byte == '\r' || byte == '\n') {
                    auto appended = append(cursor, false);
                    if (!appended)
                        return std::unexpected(appended.error());
                    start = cursor + 1;
                    if (byte == '\r' && cursor + 1 < text.size() && text[cursor + 1] == '\n')
                        start = ++cursor + 1;
                }
            }
            if ((quoted || escaping) && !partial)
                return std::unexpected(Failure{Code::Syntax, quote, text.size() - quote});
            if (comment)
                result.push_back({{}, text.size(), true});
            else {
                auto appended = append(end, true);
                if (!appended)
                    return std::unexpected(appended.error());
            }
            return result;
        } catch (const std::bad_alloc&) {
            return std::unexpected(Failure{Code::Allocation});
        }
    }

    Checked<std::vector<std::string>> command_tokens(std::string_view text, bool partial) {
        try {
            if (text.size() > CommandBuffer::expansion_bytes)
                return std::unexpected(Failure{Code::Limit, CommandBuffer::expansion_bytes, text.size() - CommandBuffer::expansion_bytes});
            if (!valid_utf8(text))
                return std::unexpected(Failure{Code::Encoding, 0, text.size()});
            if (const auto newline = text.find_first_of("\r\n"); newline != std::string_view::npos)
                return std::unexpected(Failure{Code::Syntax, newline, 1});
            return words(text, partial);
        } catch (const std::bad_alloc&) {
            return std::unexpected(Failure{Code::Allocation});
        }
    }

    Checked<void> CommandBuffer::run(std::string_view text, const Execute& execute, const Reserved& reserved, const Print& print) {
        if (running_)
            return std::unexpected(Failure{Code::Reentrant});
        running_ = true;
        struct Reset {
            bool& running;
            ~Reset() { running = false; }
        } reset{running_};
        try {
            auto commands = split_commands(text);
            if (!commands)
                return std::unexpected(commands.error());
            const Execute dispatch = [&](std::string_view line) -> Checked<void> {
                std::size_t cursor = 0;
                auto original = word(line, cursor);
                if (!original)
                    return std::unexpected(original.error());
                const auto name = canonical(*original);
                if (!meta(name) || reserved_name(reserved, *original, name))
                    return execute ? execute(line) : Checked<void>{std::unexpected(Failure{Code::Unsupported})};
                auto parsed = words(line);
                if (!parsed)
                    return std::unexpected(parsed.error());
                if (name == "alias" && parsed->size() == 1) {
                    if (print)
                        for (const auto& alias : aliases_)
                            print("alias " + alias.name + ' ' + quote_alias(alias.body) + '\n');
                    return {};
                }
                if (name == "unaliasall") {
                    if (parsed->size() != 1)
                        return std::unexpected(Failure{Code::Arguments, line.size(), 0});
                    aliases_.clear();
                    alias_bytes_ = 0;
                    return {};
                }
                if (parsed->size() < 2 || (name == "unalias" && parsed->size() != 2))
                    return std::unexpected(Failure{Code::Arguments, line.size(), 0});
                const auto alias_name = canonical((*parsed)[1]);
                if (!valid_name(alias_name)) {
                    const auto code = alias_name.size() > CommandBuffer::alias_name ? Code::Limit : Code::Syntax;
                    return std::unexpected(Failure{code, cursor, line.size() - cursor});
                }
                auto found = std::ranges::find(aliases_, alias_name, &Alias::name);
                if (name == "unalias") {
                    if (found != aliases_.end()) {
                        alias_bytes_ -= found->name.size() + found->body.size();
                        aliases_.erase(found);
                    }
                    return {};
                }
                if (meta(alias_name) || reserved_name(reserved, (*parsed)[1], alias_name))
                    return std::unexpected(Failure{Code::Conflict, cursor, line.size() - cursor});
                std::string body;
                for (std::size_t index = 2; index < parsed->size(); ++index) {
                    if (index != 2)
                        body += ' ';
                    body += (*parsed)[index];
                }
                if (body.size() > CommandBuffer::alias_body)
                    return std::unexpected(Failure{Code::Limit, cursor, line.size() - cursor});
                auto checked = split_commands(body);
                if (!checked)
                    return std::unexpected(Failure{checked.error().code, cursor, line.size() - cursor});
                const auto previous = found == aliases_.end() ? 0 : found->name.size() + found->body.size();
                const auto bytes = alias_name.size() + body.size();
                if ((found == aliases_.end() && aliases_.size() == alias_count) || bytes > alias_bytes - (alias_bytes_ - previous))
                    return std::unexpected(Failure{Code::Limit, cursor, line.size() - cursor});
                if (found == aliases_.end())
                    aliases_.push_back({alias_name, std::move(body)});
                else
                    found->body = std::move(body);
                alias_bytes_ = alias_bytes_ - previous + bytes;
                std::ranges::sort(aliases_, {}, &Alias::name);
                return {};
            };
            return Expansion(aliases_, reserved, dispatch).run(*commands);
        } catch (const std::bad_alloc&) {
            return std::unexpected(Failure{Code::Allocation});
        } catch (...) {
            return std::unexpected(Failure{Code::Owner});
        }
    }

    Checked<std::vector<std::string>> CommandBuffer::expand(std::string_view text, const Reserved& reserved) const {
        try {
            auto commands = split_commands(text);
            if (!commands)
                return std::unexpected(commands.error());
            std::vector<std::string> lines;
            const Execute append = [&](std::string_view line) -> Checked<void> {
                lines.emplace_back(line);
                return {};
            };
            auto result = Expansion(aliases_, reserved, append).run(*commands);
            if (!result)
                return std::unexpected(result.error());
            return lines;
        } catch (const std::bad_alloc&) {
            return std::unexpected(Failure{Code::Allocation});
        } catch (...) {
            return std::unexpected(Failure{Code::Owner});
        }
    }

    std::string CommandBuffer::export_aliases() const {
        std::string text;
        for (const auto& alias : aliases_)
            text += "alias " + alias.name + ' ' + quote_alias(alias.body) + '\n';
        return text;
    }
}
