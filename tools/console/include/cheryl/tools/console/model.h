#pragma once

#include <cheryl/tools/console/session.h>
#include <cheryl/tools/console/parser.h>
#include <cheryl/core/controls/input-record.h>
#include <cheryl/core/logging/record-buffer.h>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace CE::Tools::Console::Presentation {
    namespace Core = CE::Tools::Console;
    /** Retained owner bridge. All methods run on the Model caller/Session owner.
     * It owns or retains the Registry, Context gate, and Session through close.
     * close must stop admission without waiting; retained results stay readable.
     */
    class CE_CONSOLE_API Connection {
    public:
        virtual ~Connection();
        virtual Core::Registry& registry() noexcept = 0;
        virtual Core::Context context() const noexcept = 0;
        virtual Core::Session& session() noexcept = 0;
        virtual std::string scope() const = 0;
        virtual void close() noexcept = 0;
    };

    /** Display filters apply to retained records without changing logger admission. */
    struct LogFilter {
        CE::Logging::Level minimum_level = CE::Logging::Level::info;
        std::string include_logger, exclude_logger;
    };

    struct Entry {
        std::uint64_t id;
        std::string line;
        Core::Schema schema;
        Core::Result result;
    };

    class CE_TYPE_API Model {
        struct Live;
        std::unique_ptr<Live> live_;
        struct DisplayEntry {
            std::uint64_t request;
            std::string text;
            std::chrono::system_clock::time_point time;
        };
        std::shared_ptr<Connection> client_;
        std::vector<Entry> entries_;
        std::vector<DisplayEntry> display_;
        std::vector<std::string> history_;
        std::size_t display_bytes_ = 0;
        std::size_t history_bytes_ = 0;
        std::size_t history_cursor_ = 0;
        std::string draft_, notice_, scope_;
        std::optional<Core::Failure> failure_;
        std::uint64_t next_id_ = 1;
        bool closed_ = false, history_trimmed_ = false, output_trimmed_ = false;

        void remember(std::string_view line);
        void write(std::string text, std::uint64_t request = 0, bool error = false);
        void emit_output(std::string_view text, bool error);
        void refuse(std::string_view line, Core::Failure failure);
        void refresh();
        bool reserved(std::string_view command) const;
        bool toggle_command(std::string_view command) const;
        bool execute(std::string_view line, bool streamed, std::uint64_t source, bool cleanup);
        bool run(std::string_view text, bool streamed, std::uint64_t source = 0, bool cleanup = false);
        void binding_events();
        void pump_stream();
        void release_held(bool all);
        std::string_view command_target(std::string_view command) const noexcept;
        std::vector<Core::Descriptor> commands() const;

    public:
        static constexpr std::size_t command_bytes = Core::max_line;
        static constexpr std::size_t history_count = 32, history_bytes = 32768;
        static constexpr std::size_t output_bytes = 65536;
        static constexpr std::size_t suggestion_count = 12, suggestion_bytes = 4096;

        CE_CONSOLE_API explicit Model(std::shared_ptr<Connection> connection);
        CE_CONSOLE_API virtual ~Model();
        Model(const Model&) = delete;
        Model& operator=(const Model&) = delete;
        /** Retain an optional startup/history destination; call on the Model owner. */
        CE_CONSOLE_API void set_log_buffer(std::shared_ptr<CE::Logging::RecordBuffer> buffer);
        /** Retain a future command-output destination; empty disconnects it. */
        CE_CONSOLE_API void set_output_sink(std::function<void(std::string_view text, bool error)> sink);
        /** Case-insensitive logger substrings; empty matches all/none respectively.
         * Invalid levels, UTF-8 or strings over Core::max_text leave the filter unchanged.
         */
        CE_CONSOLE_API bool set_log_filter(LogFilter filter);
        CE_CONSOLE_API const LogFilter& log_filter() const noexcept;
        CE_CONSOLE_API bool submit(std::string_view line);
        CE_CONSOLE_API void pump();
        CE_CONSOLE_API void close() noexcept;
        CE_CONSOLE_API void
        handle_bindings(std::span<const CE::Input::Events::Record> records, bool admitted, bool console_selected = false);
        CE_CONSOLE_API void configure_toggle(std::optional<CE::Input::KeyboardKey> key);
        CE_CONSOLE_API std::vector<std::uint64_t>
        prepare_bindings(std::span<const CE::Input::Events::Record> records, bool admitted, bool console_selected = false);
        CE_CONSOLE_API void release_bindings();
        CE_CONSOLE_API std::uint64_t console_toggles() const noexcept;
        CE_CONSOLE_API std::string configuration() const;
        CE_CONSOLE_API bool restore_configuration(std::string_view text);
        CE_CONSOLE_API void help(std::string_view command = {});
        CE_CONSOLE_API std::vector<std::string> suggestions(std::string_view line);
        CE_CONSOLE_API std::string complete(std::string_view line);
        CE_CONSOLE_API std::string complete(std::string_view line, std::string_view candidate);
        CE_CONSOLE_API std::string previous(std::string_view current);
        CE_CONSOLE_API std::string next();
        CE_CONSOLE_API std::string text() const;
        std::string_view scope() const noexcept { return scope_; }
        std::span<const Entry> entries() const noexcept { return entries_; }
        std::span<const std::string> history() const noexcept { return history_; }
        const std::optional<Core::Failure>& failure() const noexcept { return failure_; }
        CE_CONSOLE_API bool accepting() const noexcept;
    };

    CE_CONSOLE_API std::string escaped(std::string_view text);
    CE_CONSOLE_API std::string display_text(std::string_view text);
    CE_CONSOLE_API std::string_view stage_name(Core::Stage stage) noexcept;
    CE_CONSOLE_API std::string_view code_name(Core::Code code) noexcept;
}

/**
 * @fn void CE::Tools::Console::Presentation::Model::set_output_sink(std::function<void(std::string_view text, bool error)> sink)
 * @details Call on the Model owner. The retained callback runs synchronously on
 * that owner for future command echoes, help, refusals and completed results;
 * error is true for refusals and unsuccessful results. Logger and captured stdio
 * records are never forwarded. Attaching a sink does not replay retained output.
 * The text view is valid only for the callback. Borrowed captures must outlive the
 * Model or be disconnected first. A thrown exception disables the sink without
 * escaping into the caller. Nested emission is suppressed; submit and pump reject
 * callback reentry. The callback may replace/disconnect the sink or request close,
 * but must not otherwise reenter or destroy the Model.
 */
