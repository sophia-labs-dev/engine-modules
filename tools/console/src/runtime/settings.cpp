#include <cheryl/tools/console/runtime/settings.h>

#include <cheryl/core/display/window-interface.h>
#include <cheryl/core/engine/engine-context.h>
#include <internals/exceptions.h>

#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <new>
#include <stdexcept>

namespace CE::Tools::Console::Runtime {
    namespace {
        using Active = std::shared_ptr<std::atomic_bool>;
        using PlatformOperation = std::function<Value(CE::Runtime::Context&)>;
        using Clock = CE::Runtime::Simulation::Clock;

        Schema scalar(const char* unit) {
            Schema result;
            result.type = Type::Scalar;
            result.unit = unit;
            result.unit_optional = true;
            return result;
        }
        Schema enumeration(std::vector<std::string> choices) {
            Schema result;
            result.type = Type::Enumeration;
            result.choices = std::move(choices);
            return result;
        }
        Schema count(std::uint64_t maximum) {
            Schema result;
            result.type = Type::Unsigned;
            result.unsigned_max = maximum;
            return result;
        }
        void require_active(const Active& active) {
            if (!active->load())
                throw CE::Exceptions::failed_operation(CE_HERE, "Engine settings registration was retired");
        }
        void fail(Work& work) noexcept {
            try {
                throw;
            } catch (const CE::Exceptions::invalid_args&) {
                work.result.stage = Stage::Refused;
                work.result.failure = {Code::Range};
            } catch (const std::bad_alloc&) {
                work.result.stage = Stage::Failed;
                work.result.failure = {Code::Allocation};
            } catch (...) {
                work.result.stage = Stage::Failed;
                work.result.failure = {Code::Owner};
            }
        }
        class PolicyWork final : public Work {
            Active active_;
            std::function<Value()> operation_;
        public:
            PolicyWork(Active active, std::function<Value()> operation, Value initial)
            : active_(std::move(active)), operation_(std::move(operation)) {
                result.value = std::move(initial);
            }
            void step() noexcept override {
                if (terminal(result.stage))
                    return;
                try {
                    require_active(active_);
                    result.value = operation_();
                    result.stage = Stage::Succeeded;
                } catch (...) {
                    fail(*this);
                }
            }
            void close() noexcept override {
                if (!terminal(result.stage)) {
                    result.stage = Stage::Cancelled;
                    result.failure = {Code::Cancelled};
                }
            }
        };
        class WindowWork final : public Work {
            Active active_;
            Active cancelled_ = std::make_shared<std::atomic_bool>(false);
            CE::Runtime::PlatformDispatcher::Submission submission_;
            PlatformOperation operation_;
            std::function<void()> validate_;
            std::future<Value> completion_;
        public:
            WindowWork(
                Active active,
                CE::Runtime::PlatformDispatcher::Submission submission,
                PlatformOperation operation,
                Value initial,
                std::function<void()> validate
            )
            : active_(std::move(active)),
              submission_(std::move(submission)),
              operation_(std::move(operation)),
              validate_(std::move(validate)) {
                result.value = std::move(initial);
            }
            void step() noexcept override {
                if (terminal(result.stage))
                    return;
                try {
                    require_active(active_);
                    if (!completion_.valid()) {
                        if (validate_)
                            validate_();
                        completion_ = submission_.submit([active = active_, cancelled = cancelled_,
                                                          operation = operation_](CE::Runtime::Context& engine) {
                            require_active(active);
                            if (cancelled->load())
                                throw CE::Exceptions::failed_operation(CE_HERE, "Window setting request was cancelled");
                            return operation(engine);
                        });
                    }
                    if (completion_.wait_for(std::chrono::seconds{0}) != std::future_status::ready) {
                        result.stage = Stage::Pending;
                        return;
                    }
                    result.value = completion_.get();
                    result.stage = Stage::Succeeded;
                } catch (...) {
                    fail(*this);
                }
            }
            void close() noexcept override {
                cancelled_->store(true);
                if (!terminal(result.stage)) {
                    result.stage = Stage::Cancelled;
                    result.failure = {Code::Cancelled};
                }
            }
        };
        Clock::duration milliseconds(double value, bool positive) {
            if (!std::isfinite(value) || value < 0 || (positive && value == 0))
                throw CE::Exceptions::invalid_args(CE_HERE, "Simulation milliseconds are outside the valid range");
            const auto ticks =
                std::chrono::duration<long double, Clock::period>(std::chrono::duration<long double, std::milli>{value}).count();
            if (ticks >= static_cast<long double>(Clock::duration::max().count()) || (positive && ticks < 1))
                throw CE::Exceptions::invalid_args(CE_HERE, "Simulation milliseconds exceed the clock range");
            return Clock::duration{static_cast<Clock::rep>(ticks)};
        }
        Value window_size(CE::Runtime::Context& engine) {
            const auto logical = engine.window().logical_size();
            const auto pixels = engine.window().framebuffer_size();
            return Value::record(
                {Value::integer(logical.width), Value::integer(logical.height), Value::integer(pixels.width), Value::integer(pixels.height)}
            );
        }
        constexpr std::array window_modes{
            CE::Platform::WindowMode::NORMAL, CE::Platform::WindowMode::FULLSCREEN, CE::Platform::WindowMode::BORDERLESS
        };
        Value window_mode(CE::Runtime::Context& engine) {
            const auto mode = engine.window().mode();
            for (std::uint32_t i = 0; i < window_modes.size(); ++i)
                if (mode == window_modes[i])
                    return Value::enumeration(i);
            throw CE::Exceptions::failed_operation(CE_HERE, "Window reported an unknown mode");
        }
    }

    EngineSettings::EngineSettings(
        Registry& registry,
        CE::Runtime::RuntimeSettings settings,
        CE::Runtime::PlatformDispatcher::Submission submission,
        Rights read_rights,
        Rights write_rights
    ) {
        const auto retain = [this](Checked<Registration> added) {
            if (!added)
                throw std::runtime_error("Cannot register engine setting");
            registrations_.push_back(std::move(*added));
        };
        const auto descriptor = [=](std::string name, std::string help, Schema schema, bool write, Timing timing = Timing::OwnerImmediate) {
            Descriptor result;
            result.name = std::move(name);
            result.help = std::move(help);
            result.domain = "engine-setting";
            result.kind = write ? Kind::Setting : Kind::Query;
            result.timing = timing;
            result.rights = write ? write_rights : read_rights;
            result.result = std::move(schema);
            return result;
        };
        const auto policy = [active = active_](std::function<Value()> operation, Value initial) {
            return std::make_shared<PolicyWork>(active, std::move(operation), std::move(initial));
        };
        const auto window = [active = active_,
                             submission](PlatformOperation operation, Value initial, std::function<void()> validate = {}) {
            return std::make_shared<WindowWork>(active, submission, std::move(operation), std::move(initial), std::move(validate));
        };

        const auto fps = scalar("fps");
        const auto read_fps = [settings] {
            const auto value = settings.snapshot().frame_pacing;
            return Value::scalar(value.enabled ? value.target_fps : 0.0);
        };
        retain(
            registry.add<>(descriptor("engine.fps_max.read", "Requested render FPS cap; 0 is uncapped", fps, false), [=](const Context&) {
                return policy(read_fps, Value::scalar(0));
            })
        );
        auto set_fps = descriptor("engine.fps_max.set", "Request FPS cap for next render pass; 0 disables it", fps, true);
        set_fps.arguments = {{"fps", fps}};
        retain(registry.add<double>(std::move(set_fps), [=](const Context&, double value) {
            return policy(
                [=] {
                    if (value < 0)
                        throw CE::Exceptions::invalid_args(CE_HERE, "FPS cap must be nonnegative");
                    auto options = settings.snapshot().frame_pacing;
                    options.enabled = value != 0;
                    if (options.enabled)
                        options.target_fps = value;
                    settings.set_frame_pacing(options);
                    return read_fps();
                },
                Value::scalar(0)
            );
        }));

        const auto simulation_mode = enumeration({"variable", "fixed"});
        const auto read_mode = [settings] {
            return Value::enumeration(settings.snapshot().timing.mode == CE::Runtime::Simulation::Mode::Variable ? 0 : 1);
        };
        retain(registry.add<>(
            descriptor("engine.simulation.mode.read", "Requested simulation timing mode", simulation_mode, false),
            [=](const Context&) { return policy(read_mode, Value::enumeration(0)); }
        ));
        auto set_mode =
            descriptor("engine.simulation.mode.set", "Request variable/fixed timing; rebases the next batch", simulation_mode, true);
        set_mode.arguments = {{"mode", simulation_mode}};
        retain(registry.add<Enum>(std::move(set_mode), [=](const Context&, Enum value) {
            return policy(
                [=] {
                    auto options = settings.snapshot().timing;
                    options.mode = value.index == 0 ? CE::Runtime::Simulation::Mode::Variable : CE::Runtime::Simulation::Mode::Fixed;
                    settings.set_timing(options);
                    return read_mode();
                },
                Value::enumeration(0)
            );
        }));

        for (const bool fixed : {true, false}) {
            const auto name = fixed ? "engine.simulation.step_ms" : "engine.simulation.interval_ms";
            const auto help =
                fixed ? "Positive step in ms for fixed mode; rebases the next batch; long steps slow simulation-owned UI"
                      : "Variable interval in ms; 0 is unpaced; rebases the next batch; long intervals slow simulation-owned UI";
            const auto duration_schema = scalar("ms");
            const auto read_duration = [settings, fixed] {
                const auto options = settings.snapshot().timing;
                return Value::scalar(
                    std::chrono::duration<double, std::milli>(fixed ? options.fixed_step : options.variable_interval).count()
                );
            };
            retain(registry.add<>(descriptor(std::string(name) + ".read", help, duration_schema, false), [=](const Context&) {
                return policy(read_duration, Value::scalar(0));
            }));
            auto set_duration = descriptor(std::string(name) + ".set", help, duration_schema, true);
            set_duration.arguments = {{"ms", duration_schema}};
            retain(registry.add<double>(std::move(set_duration), [=](const Context&, double value) {
                return policy(
                    [=] {
                        auto options = settings.snapshot().timing;
                        const auto duration = milliseconds(value, fixed);
                        if (fixed)
                            options.fixed_step = duration;
                        else
                            options.variable_interval = duration;
                        settings.set_timing(options);
                        return read_duration();
                    },
                    Value::scalar(0)
                );
            }));
        }
        const auto updates = count(std::numeric_limits<std::size_t>::max());
        const auto read_updates = [settings] { return Value::unsigned_integer(settings.snapshot().timing.max_fixed_updates); };
        retain(registry.add<>(
            descriptor("engine.simulation.max_updates.read", "Requested fixed-update budget per batch", updates, false),
            [=](const Context&) { return policy(read_updates, Value::unsigned_integer(0)); }
        ));
        auto set_updates = descriptor(
            "engine.simulation.max_updates.set", "Positive fixed-update budget; must accommodate recovery prefix", updates, true
        );
        set_updates.arguments = {{"count", updates}};
        retain(registry.add<std::uint64_t>(std::move(set_updates), [=](const Context&, std::uint64_t value) {
            return policy(
                [=] {
                    auto options = settings.snapshot().timing;
                    options.max_fixed_updates = static_cast<std::size_t>(value);
                    settings.set_timing(options);
                    return read_updates();
                },
                Value::unsigned_integer(0)
            );
        }));

        Schema dimensions;
        dimensions.type = Type::Record;
        dimensions.fields = {"width", "height", "framebuffer_width", "framebuffer_height"};
        Schema integer;
        integer.type = Type::Integer;
        dimensions.children.assign(4, integer);
        const auto empty_size = Value::record({Value::integer(0), Value::integer(0), Value::integer(0), Value::integer(0)});
        retain(registry.add<>(
            descriptor(
                "engine.window.size.read", "Observe logical window size and drawable pixel size on platform owner", dimensions, false,
                Timing::OwnerProgress
            ),
            [=](const Context&) { return window(window_size, empty_size); }
        ));
        auto set_size = descriptor(
            "engine.window.size.set", "Request positive logical dimensions; returns platform-observed size and pixels", dimensions, true,
            Timing::OwnerProgress
        );
        const auto dimension = count(std::numeric_limits<int>::max());
        set_size.arguments = {{"width", dimension}, {"height", dimension}};
        retain(
            registry.add<std::uint64_t, std::uint64_t>(std::move(set_size), [=](const Context&, std::uint64_t width, std::uint64_t height) {
                return window(
                    [=](CE::Runtime::Context& engine) {
                        engine.window().resize(static_cast<int>(width), static_cast<int>(height));
                        return window_size(engine);
                    },
                    empty_size,
                    [=] {
                        if (!width || !height)
                            throw CE::Exceptions::invalid_args(CE_HERE, "Window dimensions must be positive");
                    }
                );
            })
        );
        const auto mode = enumeration({"windowed", "fullscreen", "borderless"});
        retain(registry.add<>(
            descriptor("engine.window.mode.read", "Observe the window mode on platform owner", mode, false, Timing::OwnerProgress),
            [=](const Context&) { return window(window_mode, Value::enumeration(0)); }
        ));
        auto set_window_mode =
            descriptor("engine.window.mode.set", "Request a backend-supported mode on platform owner", mode, true, Timing::OwnerProgress);
        set_window_mode.arguments = {{"mode", mode}};
        retain(registry.add<Enum>(std::move(set_window_mode), [=](const Context&, Enum value) {
            return window(
                [=](CE::Runtime::Context& engine) {
                    engine.window().set_mode(window_modes[value.index]);
                    return window_mode(engine);
                },
                Value::enumeration(0)
            );
        }));
    }

    EngineSettings::~EngineSettings() {
        active_->store(false);
    }
}
