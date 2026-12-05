#include <cheryl/tools/console/runtime/deferred-work.h>
#include <cheryl/core/engine/engine-context.h>
#include <cheryl/core/game-framework/abstract-game.h>
#include <cheryl/core/game-framework/game-runtime.h>
#include <cheryl/core/controls/input-interface.h>
#include <cheryl/core/display/display-system-interface.h>
#include <cheryl/core/rendering/presentation-surface.h>
#include <cheryl/core/rendering/renderer.h>
#include <cheryl/assets/resources/resource-provider.h>

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace Core = CE::Tools::Console;
namespace Runtime = Core::Runtime;
namespace {
    void require(bool success, const char* message) {
        if (!success) throw std::runtime_error(message);
    }
    class MemoryWindow final : public CE::Platform::Window {
        const std::chrono::steady_clock::time_point deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    public:
        CE::Platform::Dimensions<int> logical_size() const override { return {16,12}; }
        CE::Platform::FramebufferSize framebuffer_size() const override { return {16,12}; }
        CE::Platform::WindowMode mode() const override { return CE::Platform::WindowMode::NORMAL; }
        bool should_close() const override { return std::chrono::steady_clock::now() >= deadline_; }
        bool supports_close_intent() const noexcept override { return true; }
        bool consume_close_intent() override { return should_close(); }
        void resize(int,int) override {}
        void set_mode(CE::Platform::WindowMode) override {}
        void hide_cursor(bool) const override {}
    };

    class MemoryDisplay final : public CE::Platform::DisplaySystem {
        std::vector<CE::Platform::Monitor> monitors_{{1,16,12}};
        mutable MemoryWindow window_;
    public:
        const std::vector<CE::Platform::Monitor>& monitors() const override { return monitors_; }
        int monitor_count() const override { return 1; }
        const CE::Platform::Monitor& primary_monitor() const override { return monitors_.front(); }
        CE::Platform::Window* active_window() const override { return &window_; }
        std::pair<float,float> content_scale(const CE::Platform::Monitor&) const override { return {1,1}; }
        CE::Platform::Window* create_window(const CE::Platform::Monitor&,CE::Platform::WindowMode,int,int) override { return &window_; }
        void activate_window(CE::Platform::Window&) override {}
    };

    class MemoryInput final : public CE::Input::System {
        CE::Input::Actions::Bindings bindings_;
    public:
        void initialize(CE::Platform::Window&) override {}
        void deinitialize() override {}
        void poll() override { static_cast<void>(bindings_.publish_actions()); }
        CE::Input::Actions::Bindings& bindings() override { return bindings_; }
        CE::Input::DeviceId keyboard_id() const override { return 1; }
        CE::Input::DeviceId mouse_id() const override { return 2; }
        CE::Input::DeviceId gamepad_id() const override { return 3; }
    };

    class MemorySurface final : public CE::Rendering::PresentationSurface {
    public:
        void present() override {}
    };

    class MemoryRenderer final : public CE::Rendering::Renderer {
    public:
        void initialize() override {}
        void deinitialize() override {}
        void maintain_resources() override {}
        void render(const CE::Rendering::Frame&) override {}
        void clear() override {}
        void set_viewport(CE::Platform::FramebufferSize) override {}
        void set_depth_test(bool) override {}
        void set_clear_colour(float,float,float,float) override {}
        void set_camera_matrices(const glm::mat4&,const glm::mat4&) override {}
    };

    class MemoryResources final : public CE::Rendering::Resources::Provider {
    public:
        std::shared_ptr<CE::Rendering::Resources::Image> create_image(const CE::Assets::Images::Decoded&) override {
            throw std::logic_error("Console command fixture must not upload images");
        }
        std::shared_ptr<CE::Rendering::Resources::Image> create_font_atlas(std::span<const unsigned char>,CE::Rendering::Geometry::PixelSize) override {
            throw std::logic_error("Console command fixture must not upload fonts");
        }
        std::shared_ptr<CE::Rendering::Geometry::Buffer2D> upload_geometry(std::span<const CE::Rendering::Geometry::Vertex2D>,CE::Rendering::Geometry::Topology) override {
            throw std::logic_error("Console command fixture must not upload geometry");
        }
        std::shared_ptr<CE::Rendering::Resources::Program> link_program(const std::vector<std::filesystem::path>&) override {
            throw std::logic_error("Console command fixture must not link shaders");
        }
    };

    void inline_and_rejected_work() {
        unsigned calls = 0, validations = 0;
        Runtime::DeferredWorkOptions options;
        options.initial = Core::Value::text("initial");
        options.validate = [&] { ++validations; };
        Runtime::DeferredWork direct([&] { ++calls; return Core::Value::text("complete"); }, options);
        direct.step(); direct.step();
        require(calls == 1 && validations == 1 && direct.result.stage == Core::Stage::Succeeded &&
                std::get<std::string>(direct.result.value.data) == "complete", "inline execution repeated or lost result");
        direct.close();
        require(direct.result.stage == Core::Stage::Succeeded, "close changed completed result");
        options.accepting = [] { return false; };
        Runtime::DeferredWork cancelled([&] { ++calls; return Core::Value::text("unexpected"); }, options);
        cancelled.step();
        require(cancelled.result.stage == Core::Stage::Cancelled && calls == 1, "closed gate entered operation");
        options.accepting = {};
        options.validate = [] { throw std::out_of_range("invalid request"); };
        options.map_failure = [](std::exception_ptr exception) {
            try { std::rethrow_exception(exception); }
            catch (const std::out_of_range&) { return Runtime::DeferredFailure{Core::Stage::Refused, {Core::Code::Range}}; }
            catch (...) { return Runtime::DeferredFailure{}; }
        };
        Runtime::DeferredWork invalid([&] { ++calls; return Core::Value::text("unexpected"); }, options);
        invalid.step();
        require(invalid.result.stage == Core::Stage::Refused && invalid.result.failure.code == Core::Code::Range && calls == 1,
                "validation did not retain refusal mapping");
        options.validate = {};
        options.map_failure = [](std::exception_ptr) -> Runtime::DeferredFailure { throw std::runtime_error("mapper failed"); };
        Runtime::DeferredWork exceptional([]() -> Core::Value { throw std::bad_alloc(); }, options);
        exceptional.step();
        require(exceptional.result.stage == Core::Stage::Failed && exceptional.result.failure.code == Core::Code::Owner,
                "throwing failure mapper escaped");
        CE::Runtime::SimulationDispatcher simulation;
        Runtime::DeferredWork rejected(simulation.submission(), [&] { ++calls; return Core::Value::text("unexpected"); });
        rejected.step();
        require(rejected.result.stage == Core::Stage::Failed && calls == 1, "closed simulation endpoint ran inline");
        CE::Runtime::PlatformDispatcher platform;
        Runtime::DeferredWork rejected_platform(platform.submission(), [&](CE::Runtime::Context&) {
            ++calls; return Core::Value::text("unexpected");
        });
        rejected_platform.step();
        require(rejected_platform.result.stage == Core::Stage::Failed && calls == 1, "closed platform endpoint ran inline");
    }

    class DeferredGame final : public CE::Game::AbstractGame {
        const std::thread::id console_owner_ = std::this_thread::get_id();
        std::thread::id simulation_owner_;
        std::atomic_bool simulation_waiting_{false};
        std::promise<void> release_;
        std::shared_future<void> released_ = release_.get_future().share();
        bool released_gate_ = false;
        std::shared_ptr<std::atomic_bool> admitted_ = std::make_shared<std::atomic_bool>(true);
        std::unique_ptr<Runtime::DeferredWork> simulation_, platform_, cancelled_, retired_, exception_, destroyed_, late_failure_;
        std::atomic_uint simulation_calls_{0}, platform_calls_{0}, cancelled_calls_{0}, late_worker_admissions_{0};
        unsigned late_console_admissions_ = 0;
        std::shared_ptr<int> retained_capture_ = std::make_shared<int>(3);
        std::weak_ptr<int> queued_capture_;
    public:
        std::optional<CE::Runtime::SimulationDispatcher::Submission> simulation_submission;
        std::optional<CE::Runtime::PlatformDispatcher::Submission> platform_submission;
        bool passed = false;
        CE::Game::PresentationOptions presentation_options() const override {
            CE::Game::PresentationOptions result;
            result.enabled = true;
            result.interval = std::chrono::milliseconds(1);
            return result;
        }
        void init_platform() override {
            simulation_ = std::make_unique<Runtime::DeferredWork>(simulation_submission, [this] {
                require(std::this_thread::get_id() == simulation_owner_ && std::this_thread::get_id() != console_owner_,
                        "simulation callback used wrong execution owner");
                ++simulation_calls_;
                return Core::Value::text("simulation result");
            });
            platform_ = std::make_unique<Runtime::DeferredWork>(*platform_submission, [this](CE::Runtime::Context& context) {
                require(std::this_thread::get_id() == console_owner_ && context.window().logical_size().width == 16,
                        "platform callback used wrong execution owner/context");
                ++platform_calls_;
                return Core::Value::boolean(true);
            });
            cancelled_ = std::make_unique<Runtime::DeferredWork>(simulation_submission, [this] {
                ++cancelled_calls_; return Core::Value::boolean(false);
            });
            Runtime::DeferredWorkOptions retired;
            retired.accepting = [active = admitted_] { return active->load(); };
            retired_ = std::make_unique<Runtime::DeferredWork>(simulation_submission, [this] {
                ++cancelled_calls_; return Core::Value::boolean(false);
            }, retired);
            Runtime::DeferredWorkOptions mapped;
            mapped.initial = Core::Value::boolean(false);
            mapped.map_failure = [](std::exception_ptr exception) {
                try { std::rethrow_exception(exception); }
                catch (const std::bad_alloc&) { return Runtime::DeferredFailure{Core::Stage::Failed, {Core::Code::Allocation}}; }
                catch (...) { return Runtime::DeferredFailure{}; }
            };
            exception_ = std::make_unique<Runtime::DeferredWork>(simulation_submission,
                []() -> Core::Value { throw std::bad_alloc(); }, mapped);
            Runtime::DeferredWorkOptions late;
            late.admit = [this] {
                if (std::this_thread::get_id() == console_owner_) {
                    if (++late_console_admissions_ == 2) throw std::runtime_error("retired on console owner");
                } else ++late_worker_admissions_;
            };
            late_failure_ = std::make_unique<Runtime::DeferredWork>(simulation_submission, [this] {
                ++cancelled_calls_; return Core::Value::boolean(false);
            }, late);
            late_failure_->step();
            late_failure_->step();
            require(late_failure_->result.stage == Core::Stage::Failed, "later admission failure was not retained");
            queued_capture_ = retained_capture_;
            destroyed_ = std::make_unique<Runtime::DeferredWork>(simulation_submission, [this, retained = retained_capture_] {
                ++cancelled_calls_; return Core::Value::unsigned_integer(static_cast<std::uint64_t>(*retained));
            });
            simulation_->step(); platform_->step(); cancelled_->step(); retired_->step(); exception_->step(); destroyed_->step();
            require(simulation_->result.stage == Core::Stage::Pending, "simulation work did not remain pending before owner entry");
            cancelled_->close();
            admitted_->store(false);
            destroyed_.reset();
            retained_capture_.reset();
        }
        void init_simulation() override {
            simulation_owner_ = std::this_thread::get_id();
            simulation_waiting_.store(true);
            require(released_.wait_for(std::chrono::seconds(5)) == std::future_status::ready, "execution gate watchdog");
        }
        bool update_presentation(const CE::Game::PresentationContext& tick) override {
            require(std::this_thread::get_id() == console_owner_, "result publication left console owner");
            if (simulation_waiting_.load() && !released_gate_) {
                for (unsigned repeat = 0; repeat < 3; ++repeat) simulation_->step();
                require(simulation_->result.stage == Core::Stage::Pending && simulation_calls_.load() == 0,
                        "console polling blocked on or bypassed execution owner");
                released_gate_ = true;
                release_.set_value();
            }
            simulation_->step(); platform_->step(); retired_->step(); exception_->step();
            if (simulation_->result.stage == Core::Stage::Succeeded && platform_->result.stage == Core::Stage::Succeeded &&
                exception_->result.stage == Core::Stage::Failed && queued_capture_.expired()) {
                require(std::get<std::string>(simulation_->result.value.data) == "simulation result", "simulation delivery lost value");
                require(std::get<bool>(platform_->result.value.data), "platform delivery lost value");
                require(exception_->result.failure.code == Core::Code::Allocation && !std::get<bool>(exception_->result.value.data),
                        "future exception mapping/initial result changed");
                require(cancelled_->result.stage == Core::Stage::Cancelled && retired_->result.stage == Core::Stage::Cancelled &&
                        cancelled_calls_.load() == 0 && late_worker_admissions_.load() == 0,
                        "closed/destroyed/retired callback or admission hook entered");
                for (unsigned repeat = 0; repeat < 3; ++repeat) { simulation_->step(); platform_->step(); }
                require(simulation_calls_.load() == 1 && platform_calls_.load() == 1, "deferred callback executed twice");
                passed = true;
                tick.request_stop();
            }
            return true;
        }
        void update(const CE::Game::TickContext&) override {}
        void prepare_render_frame(CE::Rendering::FrameWriter&) const override {}
    };
    void execution_owners() {
        CE::Runtime::Context engine(std::make_unique<MemoryDisplay>(), std::make_unique<MemorySurface>(),
            std::make_unique<MemoryRenderer>(), std::make_unique<MemoryResources>(), std::make_unique<MemoryInput>());
        DeferredGame game;
        CE::Runtime::Simulation::TimingOptions timing;
        timing.variable_interval = std::chrono::milliseconds(1);
        CE::Runtime::GameRuntime runtime(engine, game, CE::Runtime::RunMode::Concurrent, {}, timing);
        game.simulation_submission = runtime.simulation_dispatcher().submission();
        game.platform_submission = engine.platform_dispatcher().submission();
        runtime.run();
        require(game.passed, "deferred owner fixture did not reach success");
    }
}
int main() {
    try {
        inline_and_rejected_work(); execution_owners();
        std::cout << "Deferred console work tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
