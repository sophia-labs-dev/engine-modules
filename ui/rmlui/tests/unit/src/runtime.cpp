#include <ui/rmlui/session.h>
#include <ui/rmlui/scene.h>
#include <core/controls/input-interface.h>
#include <core/display/display-system-interface.h>
#include <core/engine/engine-context.h>
#include <core/game-framework/abstract-game.h>
#include <core/game-framework/game-runtime.h>
#include <core/rendering/presentation-surface.h>
#include <core/rendering/renderer.h>
#include <testing/material-builder.h>

#include "../../support/document.h"
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/StringUtilities.h>
#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <initializer_list>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(GL_VERSION_3_3) || defined(GLFW_VERSION_MAJOR)
#error RmlUi runtime checks must not acquire native or graphics SDK headers.
#endif

namespace {
    using namespace CE::UI::RmlUi;

    struct RuntimeState {
        const std::thread::id platform = std::this_thread::get_id();
        std::thread::id simulation;
        std::atomic<bool> red_seen{false};
        std::atomic<bool> blue_seen{false};
        CE::Rendering::Frame red_frame;
        CE::Rendering::Frame blue_frame;
        std::vector<std::weak_ptr<const CE::Rendering::Resources::Image>> images;
        std::vector<std::weak_ptr<const CE::Rendering::Geometry::Buffer2D>> geometry;
        bool input_attached = false;
        bool game_stopped = false;
        bool renderer_stopped = false;
        unsigned presentations = 0;
        std::string clipboard = "seed";
        std::vector<std::string> clipboard_operations;
        unsigned clipboard_reads = 0, clipboard_writes = 0;
        bool clipboard_read_failure = false, clipboard_write_failure = false;
        bool clipboard_done = false;
        std::string clipboard_final_value;
    };

    class Window final : public CE::Platform::Window {
        const std::thread::id owner_ = std::this_thread::get_id();
        const std::chrono::steady_clock::time_point deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        RuntimeState* state_ = nullptr;

    public:
        explicit Window(RuntimeState* state = nullptr) : state_(state) {}
        CE::Platform::Dimensions<int> logical_size() const override {
            EXPECT_EQ(std::this_thread::get_id(), owner_);
            return {320, 240};
        }
        CE::Platform::FramebufferSize framebuffer_size() const override {
            EXPECT_EQ(std::this_thread::get_id(), owner_);
            return {640, 480};
        }
        CE::Platform::WindowMode mode() const override { return CE::Platform::WindowMode::NORMAL; }
        bool should_close() const override { return std::chrono::steady_clock::now() >= deadline_; }
        void resize(int, int) override {}
        void set_mode(CE::Platform::WindowMode) override {}
        void hide_cursor(bool) const override {}
        bool supports_clipboard() const noexcept override { return state_ != nullptr; }
        std::string clipboard_text() const override {
            EXPECT_EQ(std::this_thread::get_id(), owner_);
            if (!state_)
                throw std::logic_error("Clipboard fixture is unavailable");
            ++state_->clipboard_reads;
            state_->clipboard_operations.push_back("read:" + state_->clipboard);
            if (state_->clipboard_read_failure)
                throw std::runtime_error("Controlled clipboard read failure");
            return state_->clipboard;
        }
        void set_clipboard_text(const std::string& text) override {
            EXPECT_EQ(std::this_thread::get_id(), owner_);
            if (!state_)
                throw std::logic_error("Clipboard fixture is unavailable");
            ++state_->clipboard_writes;
            state_->clipboard_operations.push_back("write:" + text);
            if (state_->clipboard_write_failure)
                throw std::runtime_error("Controlled clipboard write failure");
            state_->clipboard = text;
        }
    };

    class Display final : public CE::Platform::DisplaySystem {
        std::vector<CE::Platform::Monitor> monitors_{{1, 640, 480}};
        Window window_;

    public:
        explicit Display(RuntimeState* state = nullptr) : window_(state) {}
        const std::vector<CE::Platform::Monitor>& monitors() const override { return monitors_; }
        int monitor_count() const override { return 1; }
        const CE::Platform::Monitor& primary_monitor() const override { return monitors_.front(); }
        CE::Platform::Window* active_window() const override { return const_cast<Window*>(&window_); }
        std::pair<float, float> content_scale(const CE::Platform::Monitor&) const override { return {2, 2}; }
        CE::Platform::Window* create_window(const CE::Platform::Monitor&, CE::Platform::WindowMode, int, int) override { return &window_; }
        void activate_window(CE::Platform::Window&) override {}
    };

    class Input final : public CE::Input::System {
        RuntimeState& state_;
        CE::Input::Actions::Bindings bindings_;

    public:
        explicit Input(RuntimeState& state)
        : state_(state) {}
        void initialize(CE::Platform::Window&) override { state_.input_attached = true; }
        void deinitialize() override {
            discard_captured_input();
            state_.input_attached = false;
        }
        void poll() override {
            EXPECT_EQ(std::this_thread::get_id(), state_.platform);
            begin_input_poll();
            (void)publish_input();
        }
        CE::Input::Actions::Bindings& bindings() override { return bindings_; }
        CE::Input::DeviceId keyboard_id() const override { return 1; }
        CE::Input::DeviceId mouse_id() const override { return 2; }
        CE::Input::DeviceId gamepad_id() const override { return 3; }
        bool supports(CE::Input::Capture::Channel) const override { return true; }
        bool supports_focus() const override { return true; }
    };

    struct MemoryImage final : CE::Rendering::Resources::Image {
        CE::Assets::Images::Decoded pixels;

        explicit MemoryImage(CE::Assets::Images::Decoded data)
        : pixels(std::move(data)) {}
        CE::Rendering::Geometry::PixelSize pixel_size() const override { return pixels.size; }
        void bind(std::uint32_t) const override {}
    };

    struct MemoryGeometry final : CE::Rendering::Geometry::Buffer2D {
        std::vector<CE::Rendering::Geometry::Vertex2DColor> vertices;

        explicit MemoryGeometry(const std::span<const CE::Rendering::Geometry::Vertex2DColor> data)
        : vertices(data.begin(), data.end()) {}
        CE::Rendering::Geometry::Layout2D vertex_layout() const noexcept override {
            return CE::Rendering::Geometry::Layout2D::Position3UV2Color4;
        }
        CE::Rendering::Geometry::Topology topology() const noexcept override { return CE::Rendering::Geometry::Topology::Triangles; }
        std::size_t vertex_count() const noexcept override { return vertices.size(); }
        void bind() const override {}
        void draw(std::size_t, std::size_t) const override {}
    };

    Materials materials();

    class Resources final : public CE::Rendering::Resources::Provider {
        RuntimeState& state_;
        CE::Testing::MaterialBuilder builder_;

    public:
        explicit Resources(RuntimeState& state)
        : state_(state) {
            const auto supplied = materials();
            builder_.values = {
                {CE::Rendering::Materials::Builtin2D::SolidColor, supplied.solid},
                {CE::Rendering::Materials::Builtin2D::TexturedColor, supplied.textured}
            };
        }
        CE::Assets::Shaders::Builder* shader_asset_builder() noexcept override { return &builder_; }
        std::shared_ptr<CE::Rendering::Resources::Image> create_image(const CE::Assets::Images::Decoded& data) override {
            EXPECT_EQ(std::this_thread::get_id(), state_.platform);
            auto image = std::make_shared<MemoryImage>(data);
            state_.images.push_back(image);
            return image;
        }
        std::shared_ptr<CE::Rendering::Resources::Image>
        create_font_atlas(std::span<const unsigned char>, CE::Rendering::Geometry::PixelSize) override {
            throw std::logic_error("RmlUi uploads RGBA font images");
        }
        std::shared_ptr<CE::Rendering::Geometry::Buffer2D>
        upload_geometry(std::span<const CE::Rendering::Geometry::Vertex2D>, CE::Rendering::Geometry::Topology) override {
            throw std::logic_error("RmlUi needs colored vertices");
        }
        std::shared_ptr<CE::Rendering::Geometry::Buffer2D> upload_geometry(
            const std::span<const CE::Rendering::Geometry::Vertex2DColor> vertices,
            const CE::Rendering::Geometry::Topology topology
        ) override {
            EXPECT_EQ(std::this_thread::get_id(), state_.platform);
            EXPECT_EQ(topology, CE::Rendering::Geometry::Topology::Triangles);
            auto geometry = std::make_shared<MemoryGeometry>(vertices);
            state_.geometry.push_back(geometry);
            return geometry;
        }
        std::shared_ptr<CE::Rendering::Resources::Program> link_program(const std::vector<std::filesystem::path>&) override { return {}; }
    };

    class MemoryPipeline final : public CE::Rendering::Resources::Pipeline {
    public:
        explicit MemoryPipeline(CE::Rendering::Pipelines::Definition definition)
        : CE::Rendering::Resources::Pipeline(std::move(definition)) {}
    };

    Materials materials() {
        CE::Rendering::Pipelines::Definition definition;
        definition.program_sources = {"controlled-ui"};
        definition.vertex_layout = CE::Rendering::Geometry::Layout2D::Position3UV2Color4;
        definition.state.blend = CE::Rendering::Pipelines::Blend::PremultipliedAlpha;
        definition.parameters = {
            {"projection", CE::Rendering::Parameters::Type::Mat4, true, CE::Rendering::Parameters::Semantic::Projection}
        };
        Materials result;
        result.solid = std::make_shared<CE::Rendering::Resources::Material>(
            CE::Rendering::Materials::Definition{std::make_shared<MemoryPipeline>(definition), {}}
        );
        definition.parameters.push_back({"image", CE::Rendering::Parameters::Type::Sampler2D});
        result.textured = std::make_shared<CE::Rendering::Resources::Material>(
            CE::Rendering::Materials::Definition{std::make_shared<MemoryPipeline>(std::move(definition)), {}}
        );
        return result;
    }

    std::shared_ptr<const MemoryImage> picture_image(const CE::Rendering::Frame& frame) {
        for (const auto& pass : frame.passes())
            for (const auto& draw : pass.draws) {
                const auto found = draw.parameters.find("image");
                if (found == draw.parameters.end())
                    continue;
                const auto& binding = std::get<CE::Rendering::Parameters::ImageBinding>(found->second);
                auto image = std::dynamic_pointer_cast<const MemoryImage>(binding.image);
                if (image && image->pixels.size.width == 1 && image->pixels.size.height == 2)
                    return image;
            }
        return {};
    }

    // Runtime slots are borrowed. Copy published packets into an owned frame,
    // rather than retaining a pointer to a slot the runtime will recycle.
    void retain_frame(const CE::Rendering::Frame& source, CE::Rendering::Frame& retained) {
        CE::Rendering::FrameWriter writer(retained);
        for (const auto& pass : source.passes()) {
            auto output = writer.begin_pass(pass.projection, pass.view, pass.constraints, pass.parameters);
            for (const auto& draw : pass.draws)
                output.add(draw);
        }
    }

    class Renderer final : public CE::Rendering::Renderer {
        RuntimeState& state_;

    public:
        explicit Renderer(RuntimeState& state)
        : state_(state) {}
        void initialize() override {}
        void deinitialize() override {
            EXPECT_EQ(std::this_thread::get_id(), state_.platform);
            EXPECT_TRUE(state_.game_stopped);
            EXPECT_EQ(Rml::GetSystemInterface(), nullptr);
            state_.renderer_stopped = true;
        }
        void maintain_resources() override {}
        void render(const CE::Rendering::Frame& frame) override {
            EXPECT_EQ(std::this_thread::get_id(), state_.platform);
            const auto image = picture_image(frame);
            if (!image)
                return;
            if (image->pixels.rgba[0] == 128 && !state_.red_seen.load()) {
                retain_frame(frame, state_.red_frame);
                state_.red_seen.store(true);
            } else if (image->pixels.rgba[2] == 128 && !state_.blue_seen.load()) {
                retain_frame(frame, state_.blue_frame);
                state_.blue_seen.store(true);
            }
        }
        void clear() override {}
        void set_viewport(CE::Platform::FramebufferSize size) override { EXPECT_EQ(size, (CE::Platform::FramebufferSize{640, 480})); }
        void set_depth_test(bool) override {}
        void set_clear_colour(float, float, float, float) override {}
        void set_camera_matrices(const glm::mat4&, const glm::mat4&) override {}
    };

    class Surface final : public CE::Rendering::PresentationSurface {
        RuntimeState& state_;

    public:
        explicit Surface(RuntimeState& state)
        : state_(state) {}
        void present() override {
            EXPECT_EQ(std::this_thread::get_id(), state_.platform);
            ++state_.presentations;
        }
    };

    class Game final : public CE::Game::AbstractGame {
        CE::Runtime::Context& engine_;
        RuntimeState& state_;
        SceneUploader uploader_;
        std::unique_ptr<Session> session_;
        Rml::Element* picture_ = nullptr;
        Scene current_;
        std::future<Scene> pending_;
        bool blue_submitted_ = false;
        bool automatic_time_ = false;

    public:
        Game(CE::Runtime::Context& engine, RuntimeState& state, bool automatic_time = false)
        : engine_(engine), state_(state), uploader_(engine.resources()), automatic_time_(automatic_time) {}
        void init_platform() override {}
        void deinit_platform() override {
            EXPECT_EQ(std::this_thread::get_id(), state_.platform);
            picture_ = nullptr;
            session_.reset(); // The runtime has joined simulation before this hook.
            current_ = {};
            pending_ = {};
            state_.game_stopped = true;
        }
        void init_simulation() override {
            state_.simulation = std::this_thread::get_id();
            if (automatic_time_)
                session_ = std::make_unique<Session>(engine_, 7, SessionOptions{.automatic_view = true, .automatic_time = true});
            else {
                session_ = std::make_unique<Session>(engine_.input(), 7);
                session_->follow_view(engine_.simulation_view());
            }
            const std::filesystem::path image_path{CHERYL_RMLUI_TEST_IMAGE};
            // RmlUi strips the leading slash from absolute image URLs.
            // Anchor the document at the fixtures and use relative names.
            // Its URL parser uses '|' for Windows drive separators.
            const auto document_url = Rml::StringUtilities::Replace(
                (image_path.parent_path() / "runtime.rml").generic_string(), ':', '|'
            );
            auto& document = RmlUiTests::document(*session_, document_url,
                automatic_time_ ? RmlUiTests::DocumentSetup::Runtime : RmlUiTests::DocumentSetup::Manual);
            document.SetInnerRML(
                "<div>Queued RmlUi</div><img id='picture' src='" + image_path.filename().generic_string() +
                "' style='width:20px; height:20px;' />"
            );
            picture_ = document.GetElementById("picture");
            if (!picture_)
                throw std::runtime_error("Missing runtime image");
            auto recording = session_->record();
            // Change the native image before the queued upload sees its old pixels.
            picture_->SetAttribute("src", std::filesystem::path{CHERYL_RMLUI_TEST_BLUE_IMAGE}.filename().generic_string());
            pending_ = uploader_.submit(engine_.platform_dispatcher().submission(), std::move(recording));
        }
        void update(const CE::Game::TickContext& tick) override {
            EXPECT_EQ(tick.logical_size.width, 320);
            EXPECT_EQ(tick.logical_size.height, 240);
            EXPECT_EQ(tick.framebuffer_size, (CE::Platform::FramebufferSize{640, 480}));
            EXPECT_EQ(std::this_thread::get_id(), state_.simulation);
            (void)adopt_scene(pending_, current_);
            if (state_.red_seen.load() && !blue_submitted_) {
                pending_ = uploader_.submit(engine_.platform_dispatcher().submission(), session_->record());
                blue_submitted_ = true;
            }
            if (state_.blue_seen.load())
                tick.request_stop();
            if (!automatic_time_)
                session_->update_time(tick.delta_seconds);
            session_->handle_input(tick.input.records(), true);
        }
        void prepare_render_frame(CE::Rendering::FrameWriter& frame) const override {
            EXPECT_EQ(std::this_thread::get_id(), state_.simulation);
            current_.write(frame);
        }
    };

    enum class ClipboardScenario { Ordered, ReadFailure, WriteFailure, WidgetFocus, RoutedFocus, DocumentClosed, Shutdown };

    class ClipboardGame final : public CE::Game::AbstractGame {
        CE::Runtime::Context& engine_;
        RuntimeState& state_;
        ClipboardScenario scenario_;
        CE::Runtime::RunMode mode_;
        std::unique_ptr<Session> session_;
        Rml::ElementDocument* document_ = nullptr;
        Rml::ElementFormControlInput* field_ = nullptr;
        Rml::ElementFormControlInput* other_ = nullptr;
        CE::Input::Routing::Lease successor_;
        std::future<void> barrier_;
        std::uint64_t sequence_ = 0;
        bool started_ = false;

        static CE::Input::Events::Button key(
            const CE::Input::KeyboardKey identity,
            const CE::Input::Events::ButtonPhase phase = CE::Input::Events::ButtonPhase::Press,
            const CE::Input::Modifiers modifiers = CE::Input::Modifiers::Control
        ) {
            return {CE::Input::control_id(identity), phase, modifiers, -1, -1, identity};
        }

        void send(std::initializer_list<CE::Input::Events::Payload> payloads) {
            const auto focus = engine_.input().routing().current();
            std::vector<CE::Input::Events::Record> records;
            records.reserve(payloads.size());
            for (const auto& payload : payloads)
                records.push_back({++sequence_, {}, 1, CE::Input::DeviceKind::Keyboard, payload, focus->target, focus->epoch, false});
            session_->handle_input(records, false);
        }

        void finish(const CE::Game::TickContext& tick) {
            state_.clipboard_final_value = field_->GetValue();
            state_.clipboard_done = true;
            tick.request_stop();
        }

    public:
        ClipboardGame(CE::Runtime::Context& engine, RuntimeState& state, ClipboardScenario scenario, CE::Runtime::RunMode mode)
            : engine_(engine), state_(state), scenario_(scenario), mode_(mode) {}

        void init_platform() override {}
        void deinit_platform() override {
            EXPECT_EQ(std::this_thread::get_id(), state_.platform);
            field_ = nullptr;
            other_ = nullptr;
            document_ = nullptr;
            successor_.reset();
            session_.reset();
            state_.game_stopped = true;
        }
        void init_simulation() override {
            state_.simulation = std::this_thread::get_id();
            session_ = std::make_unique<Session>(engine_, 7);
            EXPECT_TRUE(session_->capabilities().clipboard);
            document_ = &RmlUiTests::document(*session_);
            document_->SetInnerRML("<input id='field' type='text' /><input id='other' type='text' />");
            field_ = &RmlUiTests::field(*document_);
            other_ = dynamic_cast<Rml::ElementFormControlInput*>(document_->GetElementById("other"));
            if (!other_)
                throw std::runtime_error("Missing second clipboard field");
            other_->SetValue("other");
            field_->SetValue(scenario_ == ClipboardScenario::Ordered ? "left right" : "preserved");
            session_->update_time(0);
            session_->request_keyboard_focus();
            if (!field_->Focus())
                throw std::runtime_error("Cannot focus runtime clipboard field");
            if (scenario_ == ClipboardScenario::Ordered)
                field_->SetSelectionRange(5, 5);
            else
                field_->SetSelectionRange(1, 4);
        }
        void update(const CE::Game::TickContext& tick) override {
            using K = CE::Input::KeyboardKey;
            using M = CE::Input::Modifiers;
            constexpr auto release = CE::Input::Events::ButtonPhase::Release;
            EXPECT_EQ(std::this_thread::get_id(), state_.simulation);
            if (!started_) {
                started_ = true;
                if (scenario_ == ClipboardScenario::Ordered) {
                    send({key(K::V), key(K::V, release, M::None), CE::Input::Events::Text{U'!'},
                        key(K::A), key(K::A, release, M::None), key(K::C), key(K::C, release, M::None),
                        key(K::End), key(K::End, release, M::None), CE::Input::Events::Text{U'>'},
                        key(K::V), key(K::V, release, M::None)});
                    if (mode_ == CE::Runtime::RunMode::Sequential)
                        EXPECT_EQ(field_->GetValue(), "left right");
                    return;
                }
                if (scenario_ == ClipboardScenario::WriteFailure) {
                    send({key(K::C), key(K::C, release, M::None)});
                    field_->SetValue("later prompt");
                } else {
                    // Finish this batch at the paste request, before another toolkit
                    // delivery could consume a ready platform result.
                    send({key(K::V)});
                    if (scenario_ == ClipboardScenario::WidgetFocus) {
                        if (!other_->Focus())
                            throw std::runtime_error("Cannot transfer clipboard widget focus");
                    } else if (scenario_ == ClipboardScenario::RoutedFocus)
                        successor_ = engine_.input().routing().focus(99);
                    else if (scenario_ == ClipboardScenario::DocumentClosed) {
                        document_->Close();
                        if (!session_->context().Update())
                            throw std::runtime_error("Cannot retire clipboard document");
                        document_ = session_->context().LoadDocumentFromMemory(
                            "<rml><body><input id='field' type='text' /></body></rml>"
                        );
                        if (!document_)
                            throw std::runtime_error("Cannot load replacement clipboard document");
                        document_->Show();
                        field_ = &RmlUiTests::field(*document_);
                        other_ = nullptr;
                        field_->SetValue("replacement");
                        if (!field_->Focus())
                            throw std::runtime_error("Cannot focus replacement clipboard field");
                    } else if (scenario_ == ClipboardScenario::Shutdown) {
                        finish(tick);
                        return;
                    }
                }
                barrier_ = engine_.platform_dispatcher().submit([](CE::Runtime::Context&) {});
                return;
            }

            if (scenario_ == ClipboardScenario::Ordered) {
                // record() must also adopt ready clipboard results when no new
                // hardware input arrives, while retaining subsequent input order.
                static_cast<void>(session_->record());
                if (field_->GetValue() == "left seed!right>left seed!right")
                    finish(tick);
                return;
            }
            if (barrier_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
                return;
            barrier_.get();
            if (scenario_ == ClipboardScenario::WriteFailure)
                session_->handle_input({}, false);
            else
                static_cast<void>(session_->record());

            if (scenario_ == ClipboardScenario::DocumentClosed)
                EXPECT_EQ(field_->GetValue(), "replacement");
            else if (scenario_ == ClipboardScenario::WriteFailure)
                EXPECT_EQ(field_->GetValue(), "later prompt");
            else {
                EXPECT_EQ(field_->GetValue(), "preserved");
                if (scenario_ == ClipboardScenario::ReadFailure) {
                    Rml::String selection;
                    field_->GetSelection(nullptr, nullptr, &selection);
                    EXPECT_EQ(selection, "res");
                } else if (scenario_ == ClipboardScenario::WidgetFocus) {
                    EXPECT_EQ(other_->GetValue(), "other");
                    EXPECT_EQ(session_->context().GetFocusElement(), other_);
                } else if (scenario_ == ClipboardScenario::RoutedFocus)
                    EXPECT_TRUE(successor_.owns_focus());
            }
            finish(tick);
        }
        void prepare_render_frame(CE::Rendering::FrameWriter&) const override {}
    };

    void run_clipboard(const CE::Runtime::RunMode mode, const ClipboardScenario scenario) {
        SCOPED_TRACE(mode == CE::Runtime::RunMode::Sequential ? "Sequential" : "Concurrent");
        RuntimeState state;
        state.clipboard_read_failure = scenario == ClipboardScenario::ReadFailure;
        state.clipboard_write_failure = scenario == ClipboardScenario::WriteFailure;
        EXPECT_EQ(Rml::GetSystemInterface(), nullptr);
        CE::Runtime::Context engine(
            std::make_unique<Display>(&state), std::make_unique<Surface>(state), std::make_unique<Renderer>(state),
            std::make_unique<Resources>(state), std::make_unique<Input>(state)
        );
        ClipboardGame game(engine, state, scenario, mode);
        CE::Runtime::GameRuntime runtime(engine, game, mode);
        runtime.run();
        EXPECT_TRUE(state.clipboard_done);
        EXPECT_TRUE(state.game_stopped);
        EXPECT_TRUE(state.renderer_stopped);
        EXPECT_FALSE(state.input_attached);
        EXPECT_EQ(Rml::GetSystemInterface(), nullptr);
        EXPECT_EQ(state.simulation == state.platform, mode == CE::Runtime::RunMode::Sequential);
        if (scenario == ClipboardScenario::Ordered) {
            EXPECT_EQ(state.clipboard_final_value, "left seed!right>left seed!right");
            EXPECT_EQ(state.clipboard_operations,
                (std::vector<std::string>{"read:seed", "write:left seed!right", "read:left seed!right"}));
            EXPECT_EQ(state.clipboard_reads, 2u);
            EXPECT_EQ(state.clipboard_writes, 1u);
        } else if (scenario == ClipboardScenario::WriteFailure) {
            EXPECT_EQ(state.clipboard_operations, (std::vector<std::string>{"write:res"}));
            EXPECT_EQ(state.clipboard, "seed");
        } else if (scenario != ClipboardScenario::Shutdown) {
            EXPECT_EQ(state.clipboard_operations, (std::vector<std::string>{"read:seed"}));
            EXPECT_EQ(state.clipboard_writes, 0u);
        } else {
            EXPECT_EQ(state.clipboard_final_value, "preserved");
            EXPECT_LE(state.clipboard_reads, 1u);
            EXPECT_EQ(state.clipboard_writes, 0u);
        }
        const auto expected_failures = scenario == ClipboardScenario::ReadFailure || scenario == ClipboardScenario::WriteFailure ? 1u : 0u;
        EXPECT_EQ(engine.platform_dispatcher().diagnostics().failures, expected_failures);
    }

    void run_ui(const CE::Runtime::RunMode mode, bool automatic_time = false) {
        RuntimeState state;
        EXPECT_EQ(Rml::GetSystemInterface(), nullptr);
        {
            CE::Runtime::Context engine(
                std::make_unique<Display>(), std::make_unique<Surface>(state), std::make_unique<Renderer>(state),
                std::make_unique<Resources>(state), std::make_unique<Input>(state)
            );
            Game game(engine, state, automatic_time);
            CE::Runtime::GameRuntime runtime(engine, game, mode);
            runtime.run();
            const auto* builder = dynamic_cast<const CE::Testing::MaterialBuilder*>(engine.resources().shader_asset_builder());
            ASSERT_NE(builder, nullptr);
            EXPECT_EQ(builder->requests.size(), 2u);
            for (const auto owner : builder->owners)
                EXPECT_EQ(owner, state.platform);
            EXPECT_TRUE(state.red_seen.load());
            EXPECT_TRUE(state.blue_seen.load());
            EXPECT_TRUE(state.game_stopped);
            EXPECT_TRUE(state.renderer_stopped);
            EXPECT_FALSE(state.input_attached);
            EXPECT_EQ(Rml::GetSystemInterface(), nullptr);
            EXPECT_GE(state.presentations, 2u);
            if (mode == CE::Runtime::RunMode::Concurrent)
                EXPECT_NE(state.simulation, state.platform);
            else
                EXPECT_EQ(state.simulation, state.platform);

            const auto red = picture_image(state.red_frame);
            const auto blue = picture_image(state.blue_frame);
            ASSERT_TRUE(red);
            ASSERT_TRUE(blue);
            EXPECT_EQ(red->pixels.rgba, (std::vector<unsigned char>{128, 0, 0, 128, 0, 0, 255, 255}));
            EXPECT_EQ(blue->pixels.rgba, (std::vector<unsigned char>{0, 0, 128, 128, 255, 0, 0, 255}));
            EXPECT_NE(red, blue);
            EXPECT_FLOAT_EQ(state.blue_frame.passes()[0].projection[0][0], 2.0f / 320);
            EXPECT_FLOAT_EQ(state.blue_frame.passes()[0].projection[1][1], -2.0f / 240);
        }
        // Toolkit, game and provider are gone; published packets still own their
        // memory resources until the retaining consumer releases both frames.
        EXPECT_FALSE(state.images.empty());
        EXPECT_FALSE(state.geometry.empty());
        for (const auto& image : state.images)
            EXPECT_FALSE(image.expired());
        for (const auto& geometry : state.geometry)
            EXPECT_FALSE(geometry.expired());
        state.red_frame.recycle();
        state.blue_frame.recycle();
        for (const auto& image : state.images)
            EXPECT_TRUE(image.expired());
        for (const auto& geometry : state.geometry)
            EXPECT_TRUE(geometry.expired());
    }
}

TEST(ui_rmlui_runtime, sequential) {
    run_ui(CE::Runtime::RunMode::Sequential);
}

TEST(ui_rmlui_runtime, concurrent) {
    run_ui(CE::Runtime::RunMode::Concurrent);
}

TEST(ui_rmlui_runtime, automatic_time) {
    run_ui(CE::Runtime::RunMode::Sequential, true);
    run_ui(CE::Runtime::RunMode::Concurrent, true);
}

TEST(ui_rmlui_runtime, clipboard_ordered) {
    run_clipboard(CE::Runtime::RunMode::Sequential, ClipboardScenario::Ordered);
    run_clipboard(CE::Runtime::RunMode::Concurrent, ClipboardScenario::Ordered);
}

TEST(ui_rmlui_runtime, clipboard_failure) {
    for (const auto mode : {CE::Runtime::RunMode::Sequential, CE::Runtime::RunMode::Concurrent}) {
        run_clipboard(mode, ClipboardScenario::ReadFailure);
        run_clipboard(mode, ClipboardScenario::WriteFailure);
    }
}

TEST(ui_rmlui_runtime, clipboard_focus_cancellation) {
    for (const auto mode : {CE::Runtime::RunMode::Sequential, CE::Runtime::RunMode::Concurrent}) {
        run_clipboard(mode, ClipboardScenario::WidgetFocus);
        run_clipboard(mode, ClipboardScenario::RoutedFocus);
    }
}

TEST(ui_rmlui_runtime, clipboard_document_cancellation) {
    run_clipboard(CE::Runtime::RunMode::Sequential, ClipboardScenario::DocumentClosed);
    run_clipboard(CE::Runtime::RunMode::Concurrent, ClipboardScenario::DocumentClosed);
}

TEST(ui_rmlui_runtime, clipboard_shutdown) {
    run_clipboard(CE::Runtime::RunMode::Sequential, ClipboardScenario::Shutdown);
    run_clipboard(CE::Runtime::RunMode::Concurrent, ClipboardScenario::Shutdown);
}
