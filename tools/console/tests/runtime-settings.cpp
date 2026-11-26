#include <cheryl/tools/console/runtime/settings.h>
#include <cheryl/tools/console/parser.h>
#include <cheryl/tools/console/session.h>

#include <cheryl/assets/resources/resource-provider.h>
#include <cheryl/core/controls/input-interface.h>
#include <cheryl/core/display/display-system-interface.h>
#include <cheryl/core/engine/engine-context.h>
#include <cheryl/core/game-framework/abstract-game.h>
#include <cheryl/core/game-framework/game-runtime.h>
#include <cheryl/core/rendering/presentation-surface.h>
#include <cheryl/core/rendering/renderer.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace CE::Tools::Console {
    namespace {
        namespace Engine = CE::Runtime;

        struct Window final : CE::Platform::Window {
            const std::thread::id owner = std::this_thread::get_id();
            const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
            CE::Platform::Dimensions<int> logical{640, 480};
            CE::Platform::WindowMode selected_mode = CE::Platform::WindowMode::NORMAL;
            std::atomic<unsigned> resizes{0}, mode_changes{0};
            bool fail_resize = false;

            CE::Platform::Dimensions<int> logical_size() const override {
                EXPECT_EQ(std::this_thread::get_id(), owner);
                return logical;
            }
            CE::Platform::FramebufferSize framebuffer_size() const override {
                EXPECT_EQ(std::this_thread::get_id(), owner);
                return {logical.width * 2, logical.height * 2};
            }
            CE::Platform::WindowMode mode() const override {
                EXPECT_EQ(std::this_thread::get_id(), owner);
                return selected_mode;
            }
            bool should_close() const override { return std::chrono::steady_clock::now() >= deadline; }
            void resize(int width, int height) override {
                EXPECT_EQ(std::this_thread::get_id(), owner);
                ++resizes;
                if (fail_resize)
                    throw std::runtime_error("Controlled resize failure");
                logical = {width - width % 2, height - height % 2};
            }
            void set_mode(CE::Platform::WindowMode value) override {
                EXPECT_EQ(std::this_thread::get_id(), owner);
                ++mode_changes;
                selected_mode = value;
            }
            void hide_cursor(bool) const override {}
        };

        struct Display final : CE::Platform::DisplaySystem {
            std::vector<CE::Platform::Monitor> inventory{{1, 1280, 960}};
            mutable Window window;
            const std::vector<CE::Platform::Monitor>& monitors() const override { return inventory; }
            int monitor_count() const override { return 1; }
            const CE::Platform::Monitor& primary_monitor() const override { return inventory.front(); }
            CE::Platform::Window* active_window() const override { return &window; }
            std::pair<float, float> content_scale(const CE::Platform::Monitor&) const override { return {2, 2}; }
            CE::Platform::Window* create_window(const CE::Platform::Monitor&, CE::Platform::WindowMode, int, int) override {
                return &window;
            }
            void activate_window(CE::Platform::Window&) override {}
        };

        struct Input final : CE::Input::System {
            CE::Input::Actions::Bindings actions;
            void initialize(CE::Platform::Window&) override {}
            void deinitialize() override {}
            void poll() override { static_cast<void>(actions.publish_actions()); }
            CE::Input::Actions::Bindings& bindings() override { return actions; }
            CE::Input::DeviceId keyboard_id() const override { return 1; }
            CE::Input::DeviceId mouse_id() const override { return 2; }
            CE::Input::DeviceId gamepad_id() const override { return 3; }
        };

        struct Surface final : CE::Rendering::PresentationSurface {
            void present() override {}
        };

        struct Renderer final : CE::Rendering::Renderer {
            void initialize() override {}
            void deinitialize() override {}
            void maintain_resources() override {}
            void render(const CE::Rendering::Frame&) override {}
            void clear() override {}
            void set_viewport(CE::Platform::FramebufferSize) override {}
            void set_depth_test(bool) override {}
            void set_clear_colour(float, float, float, float) override {}
            void set_camera_matrices(const glm::mat4&, const glm::mat4&) override {}
        };

        struct Resources final : CE::Rendering::Resources::Provider {
            std::shared_ptr<CE::Rendering::Resources::Image> create_image(const CE::Assets::Images::Decoded&) override {
                throw std::logic_error("Runtime settings must not upload images");
            }
            std::shared_ptr<CE::Rendering::Resources::Image>
            create_font_atlas(std::span<const unsigned char>, CE::Rendering::Geometry::PixelSize) override {
                throw std::logic_error("Runtime settings must not upload fonts");
            }
            std::shared_ptr<CE::Rendering::Geometry::Buffer2D>
            upload_geometry(std::span<const CE::Rendering::Geometry::Vertex2D>, CE::Rendering::Geometry::Topology) override {
                throw std::logic_error("Runtime settings must not upload geometry");
            }
            std::shared_ptr<CE::Rendering::Resources::Program> link_program(const std::vector<std::filesystem::path>&) override {
                throw std::logic_error("Runtime settings must not link shaders");
            }
        };

        struct Host {
            Display* display;
            Engine::Context engine;

            Host()
            : Host(std::make_unique<Display>()) {}
            explicit Host(std::unique_ptr<Display> value)
            : display(value.get()),
              engine(
                  std::move(value),
                  std::make_unique<Surface>(),
                  std::make_unique<Renderer>(),
                  std::make_unique<Resources>(),
                  std::make_unique<Input>()
              ) {}
        };

        struct Game final : CE::Game::AbstractGame {
            std::function<void()> initialize;
            std::function<void(const CE::Game::TickContext&)> advance;
            void init_platform() override {
                if (initialize)
                    initialize();
            }
            void update(const CE::Game::TickContext& tick) override {
                if (advance)
                    advance(tick);
                else
                    tick.request_stop();
            }
            void prepare_render_frame(CE::Rendering::FrameWriter&) const override {}
        };

        struct Console {
            Authority authority;
            Context context = authority.issue(6);
            Registry registry;
            Session session{context};
            std::uint64_t next = 1;

            Result execute(std::string_view line) {
                const auto request = bind_text(registry, context, line);
                EXPECT_TRUE(request) << line;
                if (!request)
                    return {Stage::Failed, request.error(), {}};
                const auto id = next++;
                const auto submitted = session.submit(id, *request);
                EXPECT_TRUE(submitted) << line;
                if (!submitted)
                    return {Stage::Failed, submitted.error(), {}};
                EXPECT_TRUE(session.pump_request(id));
                const auto result = session.lookup(id);
                EXPECT_TRUE(result);
                return result ? **result : Result{Stage::Failed, {Code::Owner}, {}};
            }
            void rejects(std::string_view line) {
                const auto request = bind_text(registry, context, line);
                if (!request) {
                    EXPECT_EQ(request.error().code, Code::Range) << line;
                    return;
                }
                const auto id = next++;
                ASSERT_TRUE(session.submit(id, *request)) << line;
                ASSERT_TRUE(session.pump_request(id));
                const auto result = session.lookup(id);
                ASSERT_TRUE(result);
                EXPECT_EQ((*result)->stage, Stage::Refused) << line;
                EXPECT_EQ((*result)->failure.code, Code::Range) << line;
            }
        };

        std::int64_t field(const Result& result, std::size_t index) {
            return std::get<std::int64_t>(std::get<Value::Children>(result.value.data).at(index).data);
        }
    }

    TEST(ConsoleRuntimeSettings, RequestedValuesAndRetry) {
        Host host;
        Game game;
        Engine::GameRuntime runtime(host.engine, game);
        const auto settings = runtime.settings();
        Console console;
        Runtime::EngineSettings commands(console.registry, settings, host.engine.platform_dispatcher().submission(), 2, 4);

        EXPECT_EQ(console.registry.commands(console.context).size(), 14u);
        auto result = console.execute("engine.fps_max.read");
        ASSERT_EQ(result.stage, Stage::Succeeded);
        EXPECT_EQ(std::get<double>(result.value.data), 0);
        const auto text = bind_text(console.registry, console.context, "engine.fps_max.set 120");
        const auto typed = console.registry.bind("engine.fps_max.set", {Value::scalar(120)}, console.context);
        ASSERT_TRUE(text);
        ASSERT_TRUE(typed);
        EXPECT_TRUE(text->same_body(*typed));
        const auto previous = settings.snapshot();
        ASSERT_TRUE(console.session.submit(20, *typed));
        EXPECT_EQ(settings.snapshot().frame_pacing_revision, previous.frame_pacing_revision);
        ASSERT_TRUE(console.session.pump_request(20));
        ASSERT_TRUE(console.session.submit(20, *text));
        ASSERT_TRUE(console.session.pump_request(20));
        const auto capped = settings.snapshot();
        EXPECT_TRUE(capped.frame_pacing.enabled);
        EXPECT_DOUBLE_EQ(capped.frame_pacing.target_fps, 120);
        EXPECT_EQ(capped.frame_pacing_revision, previous.frame_pacing_revision + 1);
        result = console.execute("engine.fps_max.set 0");
        EXPECT_EQ(result.stage, Stage::Succeeded);
        EXPECT_FALSE(settings.snapshot().frame_pacing.enabled);

        result = console.execute("engine.simulation.step_ms.set 8");
        EXPECT_EQ(result.stage, Stage::Succeeded);
        EXPECT_EQ(settings.snapshot().timing.fixed_step, std::chrono::milliseconds{8});
        result = console.execute("engine.simulation.interval_ms.set 0");
        EXPECT_EQ(result.stage, Stage::Succeeded);
        EXPECT_EQ(settings.snapshot().timing.variable_interval, Engine::Simulation::Clock::duration::zero());
        result = console.execute("engine.simulation.max_updates.set 4");
        EXPECT_EQ(result.stage, Stage::Succeeded);
        EXPECT_EQ(settings.snapshot().timing.max_fixed_updates, 4u);
        result = console.execute("engine.simulation.mode.set fixed");
        EXPECT_EQ(result.stage, Stage::Succeeded);
        EXPECT_EQ(settings.snapshot().timing.mode, Engine::Simulation::Mode::Fixed);

        result = console.execute("engine.simulation.step_ms.read");
        ASSERT_EQ(result.stage, Stage::Succeeded);
        EXPECT_DOUBLE_EQ(std::get<double>(result.value.data), 8);
        result = console.execute("engine.simulation.interval_ms.read");
        ASSERT_EQ(result.stage, Stage::Succeeded);
        EXPECT_DOUBLE_EQ(std::get<double>(result.value.data), 0);
        result = console.execute("engine.simulation.max_updates.read");
        ASSERT_EQ(result.stage, Stage::Succeeded);
        EXPECT_EQ(std::get<std::uint64_t>(result.value.data), 4u);
        result = console.execute("engine.simulation.mode.read");
        ASSERT_EQ(result.stage, Stage::Succeeded);
        EXPECT_EQ(std::get<Enum>(result.value.data).index, 1u);
        result = console.execute("engine.simulation.mode.set variable");
        EXPECT_EQ(result.stage, Stage::Succeeded);
        EXPECT_EQ(settings.snapshot().timing.mode, Engine::Simulation::Mode::Variable);
    }

    TEST(ConsoleRuntimeSettings, InvalidAndUnauthorized) {
        Host host;
        Game game;
        Engine::GameRuntime runtime(host.engine, game);
        const auto settings = runtime.settings();
        Console console;
        Runtime::EngineSettings commands(console.registry, settings, host.engine.platform_dispatcher().submission(), 2, 4);
        const auto observer = console.authority.issue(2);
        const auto unrelated = console.authority.issue(1);
        EXPECT_EQ(console.registry.commands(observer).size(), 7u);
        EXPECT_TRUE(console.registry.describe("engine.window.size.read", observer));
        EXPECT_FALSE(bind_text(console.registry, observer, "engine.fps_max.set 120"));
        EXPECT_FALSE(bind_text(console.registry, observer, "engine.window.size.set 800 600"));
        EXPECT_TRUE(console.registry.commands(unrelated).empty());

        const auto previous = settings.snapshot();
        for (const auto* line :
             {"engine.fps_max.set -1", "engine.simulation.step_ms.set 0", "engine.simulation.step_ms.set -1",
              "engine.simulation.interval_ms.set -1", "engine.simulation.step_ms.set 1e300", "engine.simulation.interval_ms.set 1e300",
              "engine.simulation.step_ms.set 1e-30", "engine.fps_max.set 1e-300", "engine.simulation.max_updates.set 0",
              "engine.window.size.set 0 600", "engine.window.size.set 800 0", "engine.window.size.set 2147483648 600"}) {
            SCOPED_TRACE(line);
            console.rejects(line);
        }
        for (const auto value : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
            const auto request = console.registry.bind("engine.fps_max.set", {Value::scalar(value)}, console.context);
            ASSERT_FALSE(request);
            EXPECT_EQ(request.error().code, Code::Range);
        }
        EXPECT_FALSE(bind_text(console.registry, console.context, "engine.simulation.mode.set unsupported"));
        EXPECT_FALSE(bind_text(console.registry, console.context, "engine.window.mode.set unsupported"));
        EXPECT_EQ(settings.snapshot().frame_pacing_revision, previous.frame_pacing_revision);
        EXPECT_EQ(settings.snapshot().timing_revision, previous.timing_revision);
        EXPECT_EQ(host.display->window.resizes, 0u);
        EXPECT_EQ(host.display->window.mode_changes, 0u);
    }

    TEST(ConsoleRuntimeSettings, ClosedAndRetired) {
        Host host;
        Game game;
        auto runtime = std::make_unique<Engine::GameRuntime>(host.engine, game);
        const auto settings = runtime->settings();
        Console console;
        auto commands =
            std::make_unique<Runtime::EngineSettings>(console.registry, settings, host.engine.platform_dispatcher().submission(), 2, 4);
        auto request = bind_text(console.registry, console.context, "engine.fps_max.set 120");
        ASSERT_TRUE(request);
        commands.reset();
        const auto retired = console.session.submit(1, *request);
        ASSERT_FALSE(retired);
        EXPECT_EQ(retired.error().code, Code::Unregistered);
        commands =
            std::make_unique<Runtime::EngineSettings>(console.registry, settings, host.engine.platform_dispatcher().submission(), 2, 4);
        request = bind_text(console.registry, console.context, "engine.fps_max.set 120");
        ASSERT_TRUE(request);
        ASSERT_TRUE(console.session.submit(20, *request));
        runtime.reset();
        EXPECT_TRUE(settings.snapshot().closed);
        ASSERT_TRUE(console.session.pump_request(20));
        const auto closed = console.session.lookup(20);
        ASSERT_TRUE(closed);
        EXPECT_EQ((*closed)->stage, Stage::Failed);
        EXPECT_EQ((*closed)->failure.code, Code::Owner);
        const auto result = console.execute("engine.fps_max.read");
        EXPECT_EQ(result.stage, Stage::Succeeded);
        EXPECT_DOUBLE_EQ(std::get<double>(result.value.data), 0);
    }

    TEST(ConsoleRuntimeSettings, WindowOwnerAndObservedValues) {
        for (const auto mode : {Engine::RunMode::Sequential, Engine::RunMode::Concurrent}) {
            SCOPED_TRACE(mode == Engine::RunMode::Sequential ? "sequential" : "concurrent");
            Host host;
            Game game;
            Engine::Simulation::TimingOptions timing;
            timing.variable_interval = std::chrono::milliseconds{1};
            Engine::GameRuntime runtime(host.engine, game, mode, {}, timing);
            Console console;
            Runtime::EngineSettings commands(console.registry, runtime.settings(), host.engine.platform_dispatcher().submission(), 2, 4);
            const auto resize = bind_text(console.registry, console.context, "engine.window.size.set 801 603");
            const auto fullscreen = bind_text(console.registry, console.context, "engine.window.mode.set fullscreen");
            const auto borderless = bind_text(console.registry, console.context, "engine.window.mode.set borderless");
            const auto windowed = bind_text(console.registry, console.context, "engine.window.mode.set windowed");
            const auto read_size = bind_text(console.registry, console.context, "engine.window.size.read");
            const auto read_mode = bind_text(console.registry, console.context, "engine.window.mode.read");
            ASSERT_TRUE(resize);
            ASSERT_TRUE(fullscreen);
            ASSERT_TRUE(borderless);
            ASSERT_TRUE(windowed);
            ASSERT_TRUE(read_size);
            ASSERT_TRUE(read_mode);
            const auto descriptor = console.registry.describe("engine.window.size.set", console.context);
            ASSERT_TRUE(descriptor);
            EXPECT_EQ(descriptor->timing, Timing::OwnerProgress);
            unsigned completed = 0;
            unsigned phase = 0;
            game.initialize = [&] {
                ASSERT_TRUE(console.session.submit(1, *resize));
                ASSERT_TRUE(console.session.submit(2, *fullscreen));
                EXPECT_EQ(host.display->window.resizes, 0u);
                ASSERT_TRUE(console.session.pump());
                EXPECT_EQ(host.display->window.resizes, 0u);
                EXPECT_EQ(host.display->window.mode_changes, 0u);
                EXPECT_EQ((*console.session.lookup(1))->stage, Stage::Pending);
                EXPECT_EQ((*console.session.lookup(2))->stage, Stage::Pending);
            };
            game.advance = [&](const CE::Game::TickContext& tick) {
                ASSERT_TRUE(console.session.pump());
                if (phase == 0) {
                    const auto size = console.session.lookup(1);
                    const auto selected = console.session.lookup(2);
                    ASSERT_TRUE(size);
                    ASSERT_TRUE(selected);
                    if (!terminal((*size)->stage) || !terminal((*selected)->stage))
                        return;
                    ASSERT_EQ((*size)->stage, Stage::Succeeded);
                    ASSERT_EQ((*selected)->stage, Stage::Succeeded);
                    EXPECT_EQ(field(**size, 0), 800);
                    EXPECT_EQ(field(**size, 1), 602);
                    EXPECT_EQ(field(**size, 2), 1600);
                    EXPECT_EQ(field(**size, 3), 1204);
                    EXPECT_EQ(std::get<Enum>((*selected)->value.data).index, 1u);
                    ASSERT_TRUE(console.session.submit(1, *resize));
                    EXPECT_EQ(host.display->window.resizes, 1u);
                    ASSERT_TRUE(console.session.submit(3, *borderless));
                    ++phase;
                } else if (phase == 1) {
                    const auto selected = console.session.lookup(3);
                    ASSERT_TRUE(selected);
                    if (!terminal((*selected)->stage))
                        return;
                    ASSERT_EQ((*selected)->stage, Stage::Succeeded);
                    EXPECT_EQ(std::get<Enum>((*selected)->value.data).index, 2u);
                    ASSERT_TRUE(console.session.submit(4, *windowed));
                    ++phase;
                } else if (phase == 2) {
                    const auto selected = console.session.lookup(4);
                    ASSERT_TRUE(selected);
                    if (!terminal((*selected)->stage))
                        return;
                    ASSERT_EQ((*selected)->stage, Stage::Succeeded);
                    EXPECT_EQ(std::get<Enum>((*selected)->value.data).index, 0u);
                    ASSERT_TRUE(console.session.submit(5, *read_size));
                    ASSERT_TRUE(console.session.submit(6, *read_mode));
                    ++phase;
                } else {
                    const auto size = console.session.lookup(5);
                    const auto selected = console.session.lookup(6);
                    ASSERT_TRUE(size);
                    ASSERT_TRUE(selected);
                    if (!terminal((*size)->stage) || !terminal((*selected)->stage))
                        return;
                    ASSERT_EQ((*size)->stage, Stage::Succeeded);
                    ASSERT_EQ((*selected)->stage, Stage::Succeeded);
                    EXPECT_EQ(field(**size, 0), 800);
                    EXPECT_EQ(field(**size, 1), 602);
                    EXPECT_EQ(std::get<Enum>((*selected)->value.data).index, 0u);
                    ++completed;
                    tick.request_stop();
                }
            };
            runtime.run();
            EXPECT_EQ(completed, 1u);
            EXPECT_EQ(host.display->window.resizes, 1u);
            EXPECT_EQ(host.display->window.mode_changes, 3u);
            EXPECT_EQ(host.display->window.selected_mode, CE::Platform::WindowMode::NORMAL);
        }
    }

    TEST(ConsoleRuntimeSettings, PlatformFailureIsRetained) {
        Host host;
        host.display->window.fail_resize = true;
        Game game;
        Engine::GameRuntime runtime(host.engine, game);
        Console console;
        Runtime::EngineSettings commands(console.registry, runtime.settings(), host.engine.platform_dispatcher().submission(), 2, 4);
        const auto resize = bind_text(console.registry, console.context, "engine.window.size.set 800 600");
        ASSERT_TRUE(resize);
        unsigned completed = 0;
        game.initialize = [&] { ASSERT_TRUE(console.session.submit(1, *resize)); };
        game.advance = [&](const CE::Game::TickContext& tick) {
            ASSERT_TRUE(console.session.pump());
            const auto result = console.session.lookup(1);
            ASSERT_TRUE(result);
            if (!terminal((*result)->stage))
                return;
            EXPECT_EQ((*result)->stage, Stage::Failed);
            EXPECT_EQ((*result)->failure.code, Code::Owner);
            ASSERT_TRUE(console.session.submit(1, *resize));
            EXPECT_EQ(host.display->window.resizes, 1u);
            ++completed;
            tick.request_stop();
        };
        runtime.run();
        EXPECT_EQ(completed, 1u);
        EXPECT_EQ(host.display->window.logical.width, 640);
        EXPECT_EQ(host.display->window.logical.height, 480);
    }

    TEST(ConsoleRuntimeSettings, QueuedWindowCancels) {
        for (const bool retire : {false, true}) {
            SCOPED_TRACE(retire ? "registration retirement" : "session closure");
            Host host;
            Game game;
            Engine::GameRuntime runtime(host.engine, game);
            Console console;
            auto commands = std::make_unique<Runtime::EngineSettings>(
                console.registry, runtime.settings(), host.engine.platform_dispatcher().submission(), 2, 4
            );
            const auto resize = bind_text(console.registry, console.context, "engine.window.size.set 800 600");
            ASSERT_TRUE(resize);
            game.initialize = [&] {
                ASSERT_TRUE(console.session.submit(1, *resize));
                ASSERT_TRUE(console.session.pump_request(1));
                EXPECT_EQ((*console.session.lookup(1))->stage, Stage::Pending);
                EXPECT_EQ(host.display->window.resizes, 0u);
                if (retire)
                    commands.reset();
                else
                    console.session.close();
            };
            unsigned completed = 0;
            game.advance = [&](const CE::Game::TickContext& tick) {
                ASSERT_TRUE(console.session.pump());
                const auto result = console.session.lookup(1);
                ASSERT_TRUE(result);
                EXPECT_TRUE(terminal((*result)->stage));
                EXPECT_EQ((*result)->stage, retire ? Stage::Failed : Stage::Cancelled);
                EXPECT_EQ((*result)->failure.code, retire ? Code::Owner : Code::Cancelled);
                ++completed;
                tick.request_stop();
            };
            runtime.run();
            EXPECT_EQ(completed, 1u);
            EXPECT_EQ(host.display->window.resizes, 0u);
            EXPECT_EQ(host.display->window.logical.width, 640);
            EXPECT_EQ(host.display->window.logical.height, 480);
        }
    }
}
