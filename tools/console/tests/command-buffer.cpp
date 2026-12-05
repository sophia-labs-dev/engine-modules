#include <cheryl/tools/console/command-buffer.h>
#include <cheryl/tools/console/parser.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace CE::Tools::Console {
    namespace {
        struct Commands {
            CommandBuffer buffer;
            std::vector<std::string> executed;
            std::vector<std::string> reserved_names{"echo", "real"};
            std::string output;

            bool reserved(std::string_view name) const { return std::ranges::find(reserved_names, name) != reserved_names.end(); }
            Checked<void> run(std::string_view text) {
                return buffer.run(
                    text,
                    [&](std::string_view line) -> Checked<void> {
                        executed.emplace_back(line);
                        if (line == "bad")
                            return std::unexpected(Failure{Code::UnknownCommand, 0, 3});
                        return {};
                    },
                    [&](std::string_view name) { return reserved(name); }, [&](std::string_view text) { output += text; }
                );
            }
            Checked<std::vector<std::string>> expand(std::string_view text) const {
                return buffer.expand(text, [&](std::string_view name) { return reserved(name); });
            }
        };
    }

    TEST(ConsoleCommands, QuotesCommentsAndOffsets) {
        const std::string text = "  echo \"semi; // text \\\"quote\\\" \\\\ path\"; // ignored\r\nreal next\n";
        auto commands = split_commands(text);
        ASSERT_TRUE(commands);
        ASSERT_EQ(commands->size(), 3u);
        EXPECT_EQ((*commands)[0].offset, 2u);
        EXPECT_EQ((*commands)[0].text, "echo \"semi; // text \\\"quote\\\" \\\\ path\"");
        EXPECT_EQ((*commands)[1].offset, text.find("real next"));
        EXPECT_EQ((*commands)[1].text, "real next");
        EXPECT_TRUE(commands->back().text.empty());
        EXPECT_EQ(commands->back().offset, text.size());
        auto parsed = parse(commands->front().text);
        ASSERT_TRUE(parsed);
        ASSERT_EQ(parsed->tokens.size(), 2u);
        EXPECT_EQ(parsed->tokens[1].text, "semi; // text \"quote\" \\ path");

        auto trailing = split_commands("one;; two;  ");
        ASSERT_TRUE(trailing);
        ASSERT_EQ(trailing->size(), 3u);
        EXPECT_EQ((*trailing)[1].text, "two");
        EXPECT_TRUE(trailing->back().text.empty());
        EXPECT_FALSE(trailing->back().comment);
        auto space = split_commands("echo ");
        ASSERT_TRUE(space);
        EXPECT_EQ(space->front().text, "echo ");
        auto comment = split_commands("real // final comment");
        ASSERT_TRUE(comment);
        ASSERT_EQ(comment->size(), 2u);
        EXPECT_EQ(comment->front().text, "real ");
        EXPECT_TRUE(comment->back().text.empty());
        EXPECT_TRUE(comment->back().comment);
        auto next_line = split_commands("// first line\n");
        ASSERT_TRUE(next_line);
        EXPECT_FALSE(next_line->back().comment);
    }

    TEST(ConsoleCommands, ScannerRejectsBeforeEffects) {
        Commands commands;
        auto result = commands.run("real first;echo \"unfinished");
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error().code, Code::Syntax);
        EXPECT_TRUE(commands.executed.empty());
        auto partial = split_commands("echo \"unfinished;", true);
        ASSERT_TRUE(partial);
        ASSERT_EQ(partial->size(), 1u);
        EXPECT_EQ(partial->front().text, "echo \"unfinished;");
        const std::string invalid = "real first;echo \"bad\\q\"";
        auto escape = split_commands(invalid);
        ASSERT_FALSE(escape);
        EXPECT_EQ(escape.error().offset, invalid.find('q'));
        EXPECT_FALSE(split_commands("echo \"line\nbreak\""));
        EXPECT_FALSE(split_commands(std::string{static_cast<char>(0xff)}));
        EXPECT_FALSE(split_commands(std::string(CommandBuffer::expansion_bytes + 1, 'x')));
    }

    TEST(ConsoleCommands, MetaTokensKeepLargeBodiesAndPartialQuotes) {
        const std::string body(CommandBuffer::alias_body, 'x');
        auto parsed = command_tokens("bind Ctrl+K \"" + body + '"');
        ASSERT_TRUE(parsed);
        ASSERT_EQ(parsed->size(), 3u);
        EXPECT_EQ((*parsed)[1], "Ctrl+K");
        EXPECT_EQ((*parsed)[2], body);
        EXPECT_FALSE(command_tokens("bind K \"" + body + "x\""));
        EXPECT_FALSE(command_tokens("alias name \"unfinished"));
        auto partial = command_tokens("alias name \"unfinished", true);
        ASSERT_TRUE(partial);
        EXPECT_EQ(partial->back(), "unfinished");
        auto equals = command_tokens("alias name \"echo a=b=c\"");
        ASSERT_TRUE(equals);
        EXPECT_EQ(equals->back(), "echo a=b=c");
    }

    TEST(ConsoleCommands, AliasesExpandInInvocationOrder) {
        Commands commands;
        ASSERT_TRUE(commands.run("alias greet \"echo hello;echo goodbye\";real first;greet ignored arguments;real last"));
        EXPECT_EQ(commands.executed, (std::vector<std::string>{"real first", "echo hello", "echo goodbye", "real last"}));
        ASSERT_EQ(commands.buffer.aliases().size(), 1u);
        EXPECT_EQ(commands.buffer.aliases()[0].name, "greet");
        EXPECT_EQ(commands.buffer.aliases()[0].body, "echo hello;echo goodbye");
        ASSERT_TRUE(commands.run("alias greet;greet"));
        EXPECT_TRUE(commands.buffer.aliases()[0].body.empty());
        EXPECT_EQ(commands.executed.size(), 4u);
        auto empty = commands.expand("greet");
        ASSERT_TRUE(empty);
        EXPECT_TRUE(empty->empty());
    }

    TEST(ConsoleCommands, NamesAreCaseInsensitiveAndPaired) {
        Commands commands;
        ASSERT_TRUE(commands.run("ALIAS +On \"real down\";alias -ON \"real up\";+oN;-on"));
        EXPECT_EQ(commands.executed, (std::vector<std::string>{"real down", "real up"}));
        ASSERT_EQ(commands.buffer.aliases().size(), 2u);
        EXPECT_EQ(commands.buffer.aliases()[0].name, "+on");
        EXPECT_EQ(commands.buffer.aliases()[1].name, "-on");
        ASSERT_TRUE(commands.run("unalias +ON"));
        ASSERT_EQ(commands.buffer.aliases().size(), 1u);
        ASSERT_TRUE(commands.run("unalias missing;unaliasall"));
        EXPECT_TRUE(commands.buffer.aliases().empty());
        EXPECT_FALSE(commands.run("alias + real"));
        EXPECT_FALSE(commands.run("alias \"bad name\" real"));
        EXPECT_FALSE(commands.run("unaliasall extra"));
    }

    TEST(ConsoleCommands, RedefinitionSupportsToggles) {
        Commands commands;
        ASSERT_TRUE(commands.run(
            "alias first \"echo first;alias toggle second\";"
            "alias second \"echo second;alias toggle first\";"
            "alias toggle first;toggle;toggle;toggle"
        ));
        EXPECT_EQ(commands.executed, (std::vector<std::string>{"echo first", "echo second", "echo first"}));
        commands.executed.clear();
        ASSERT_TRUE(commands.run("alias once \"alias once \\\"echo done\\\";once\";once"));
        EXPECT_EQ(commands.executed, std::vector<std::string>{"echo done"});
    }

    TEST(ConsoleCommands, FailuresContinueAndCyclesStayBounded) {
        Commands commands;
        auto failed = commands.run("bad;real next");
        ASSERT_FALSE(failed);
        EXPECT_EQ(failed.error().code, Code::UnknownCommand);
        EXPECT_EQ(failed.error().offset, 0u);
        EXPECT_EQ(commands.executed, (std::vector<std::string>{"bad", "real next"}));
        commands.executed.clear();
        const std::string text = "alias first second;alias second first;real before;first;real after";
        auto cycle = commands.run(text);
        ASSERT_FALSE(cycle);
        EXPECT_EQ(cycle.error().code, Code::Conflict);
        EXPECT_EQ(cycle.error().offset, text.find(";first;") + 1);
        EXPECT_EQ(cycle.error().length, 5u);
        EXPECT_EQ(commands.executed, (std::vector<std::string>{"real before", "real after"}));
        auto expanded = commands.expand("first");
        ASSERT_FALSE(expanded);
        EXPECT_EQ(expanded.error().code, Code::Conflict);
    }

    TEST(ConsoleCommands, ReservedCommandsTakePrecedence) {
        Commands commands;
        auto conflict = commands.run("alias real \"echo replacement\";real original");
        ASSERT_FALSE(conflict);
        EXPECT_EQ(conflict.error().code, Code::Conflict);
        EXPECT_TRUE(commands.buffer.aliases().empty());
        EXPECT_EQ(commands.executed, std::vector<std::string>{"real original"});
        ASSERT_TRUE(commands.run("alias shadow \"echo alias\""));
        commands.reserved_names.push_back("shadow");
        commands.executed.clear();
        ASSERT_TRUE(commands.run("shadow original"));
        EXPECT_EQ(commands.executed, std::vector<std::string>{"shadow original"});
        commands.reserved_names.push_back("alias");
        ASSERT_TRUE(commands.run("alias application handler"));
        EXPECT_EQ(commands.executed.back(), "alias application handler");
        ASSERT_EQ(commands.buffer.aliases().size(), 1u);
    }

    TEST(ConsoleCommands, CountNameBodyAndStorageLimits) {
        Commands commands;
        const std::string name(CommandBuffer::alias_name, 'a');
        ASSERT_TRUE(commands.run("alias " + name));
        EXPECT_FALSE(commands.run("alias " + name + 'a'));
        const std::string body(CommandBuffer::alias_body, 'x');
        ASSERT_TRUE(commands.run("alias payload \"" + body + '"'));
        EXPECT_FALSE(commands.run("alias payload \"" + body + "x\""));
        auto retained = commands.expand("payload");
        ASSERT_TRUE(retained);
        EXPECT_EQ(retained->front(), body);
        ASSERT_TRUE(commands.run("unaliasall"));
        for (std::size_t index = 0; index < CommandBuffer::alias_count; ++index)
            ASSERT_TRUE(commands.run("alias a" + std::to_string(index)));
        auto count = commands.run("alias overflow");
        ASSERT_FALSE(count);
        EXPECT_EQ(count.error().code, Code::Limit);
        ASSERT_TRUE(commands.run("alias a0 real replacement"));
        ASSERT_TRUE(commands.run("unaliasall"));
        std::size_t used = 0;
        for (unsigned index = 0; index < 15; ++index) {
            const auto key = "a" + std::to_string(index);
            ASSERT_TRUE(commands.run("alias " + key + " \"" + body + '"'));
            used += key.size() + body.size();
        }
        const std::string final_name = "final";
        const std::string final_body(CommandBuffer::alias_bytes - used - final_name.size(), 'x');
        ASSERT_TRUE(commands.run("alias " + final_name + " \"" + final_body + '"'));
        EXPECT_FALSE(commands.run("alias extra"));
        ASSERT_TRUE(commands.run("unalias a0;alias extra"));
    }

    TEST(ConsoleCommands, ExpansionLimitsStopUnboundedWork) {
        Commands commands;
        for (std::size_t index = 0; index <= CommandBuffer::expansion_depth; ++index) {
            const auto next = index == CommandBuffer::expansion_depth ? "real end" : "a" + std::to_string(index + 1);
            ASSERT_TRUE(commands.run("alias a" + std::to_string(index) + " \"" + next + '"'));
        }
        auto depth = commands.expand("a0");
        ASSERT_FALSE(depth);
        EXPECT_EQ(depth.error().code, Code::Limit);
        std::string excessive;
        for (std::size_t index = 0; index <= CommandBuffer::expansion_commands; ++index)
            excessive += "real;";
        auto count = commands.run(excessive);
        ASSERT_FALSE(count);
        EXPECT_EQ(count.error().code, Code::Limit);
        EXPECT_TRUE(commands.executed.empty());
        const std::string large = "real " + std::string(CommandBuffer::alias_body - 5, 'x');
        ASSERT_TRUE(commands.run("alias large \"" + large + '"'));
        std::string repeat;
        for (unsigned index = 0; index < 17; ++index)
            repeat += "large;";
        auto bytes = commands.expand(repeat);
        ASSERT_FALSE(bytes);
        EXPECT_EQ(bytes.error().code, Code::Limit);
    }

    TEST(ConsoleCommands, ExportReplaysAndExpansionIsASnapshot) {
        Commands commands;
        ASSERT_TRUE(commands.run(
            R"cmd(alias Mixed "echo \"quoted\";real \"C:\\\\tmp\"";alias +Hold "real down";alias -Hold "real up";alias Empty)cmd"
        ));
        const auto exported = commands.buffer.export_aliases();
        Commands replay;
        ASSERT_TRUE(replay.run(exported));
        EXPECT_EQ(replay.buffer.export_aliases(), exported);
        ASSERT_TRUE(commands.run("alias"));
        EXPECT_EQ(commands.output, exported);
        auto snapshot = commands.expand("-HOLD;mixed");
        ASSERT_TRUE(snapshot);
        ASSERT_EQ(snapshot->size(), 3u);
        EXPECT_EQ(snapshot->front(), "real up");
        auto definition = commands.expand("alias untouched \"real value\"");
        ASSERT_TRUE(definition);
        EXPECT_EQ(definition->front(), "alias untouched \"real value\"");
        EXPECT_EQ(commands.buffer.export_aliases(), exported);
        ASSERT_TRUE(commands.run("alias -hold \"real changed\";unalias mixed"));
        EXPECT_EQ(snapshot->front(), "real up");
        EXPECT_EQ((*snapshot)[1], "echo \"quoted\"");
        auto changed = commands.expand("-hold");
        ASSERT_TRUE(changed);
        EXPECT_EQ(changed->front(), "real changed");
        auto empty = commands.expand("empty");
        ASSERT_TRUE(empty);
        EXPECT_TRUE(empty->empty());
    }
}
