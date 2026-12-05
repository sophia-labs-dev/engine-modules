#include <cheryl/tools/console/runtime/service.h>
#include <cheryl/tools/console/runtime/settings.h>

#include <cheryl/core/engine/engine-context.h>
#include <cheryl/core/game-framework/game-runtime.h>

#include <algorithm>
#include <stdexcept>
#include <utility>
#include <vector>

namespace CE::Tools::Console::Runtime {
    struct Service::State {
        struct Gate {
            Context issued;
            bool accepting = true;

            explicit Gate(Context context)
            : issued(std::move(context)) {}
        };
        ServiceOptions options;
        Authority authority;
        Context context;
        std::shared_ptr<Gate> gate;
        Registry registry;
        std::unique_ptr<EngineSettings> engine_settings;
        std::vector<std::weak_ptr<Client>> clients;

        explicit State(ServiceOptions selected)
        : options(std::move(selected)),
          context(authority.issue(options.read_rights | options.write_rights)),
          gate(std::make_shared<Gate>(context)),
          registry([gate = gate](const Context& candidate) {
              return gate->accepting && gate->issued.live() && candidate.same_scope(gate->issued);
          }) {}
    };

    struct Service::Client final : Presentation::Connection {
        std::shared_ptr<State> state;
        Session requests;
        bool closed = false;

        explicit Client(std::shared_ptr<State> retained)
        : state(std::move(retained)), requests(state->context) {}

        ~Client() override { close(); }
        Registry& registry() noexcept override { return state->registry; }
        Context context() const noexcept override { return state->context; }
        Session& session() noexcept override { return requests; }
        std::string scope() const override { return state->options.scope; }
        void close() noexcept override {
            if (closed)
                return;
            closed = true;
            requests.close();
        }
    };

    Service::Service(ServiceOptions options)
    : state_(std::make_shared<State>(std::move(options))) {}

    Service::Service(CE::Runtime::GameRuntime& runtime, CE::Runtime::Context& engine, ServiceOptions options)
    : Service(std::move(options)) {
        attach(runtime, engine);
    }

    Service::~Service() {
        close();
    }

    void Service::attach(CE::Runtime::GameRuntime& runtime, CE::Runtime::Context& engine) {
        if (!state_->gate->accepting)
            throw std::logic_error("Cannot attach engine commands to a closed console service");
        if (state_->engine_settings)
            throw std::logic_error("Console service already has engine commands");
        for (const auto& weak : state_->clients) {
            if (const auto client = weak.lock(); client && !client->closed) {
                if (client->requests.retained() != 0 || !client->requests.accepting())
                    throw std::logic_error("Attach engine commands before retaining console requests");
            }
        }
        const auto settings = runtime.settings();
        if (settings.snapshot().closed)
            throw std::logic_error("Cannot attach a closed runtime to the console service");
        state_->engine_settings = std::make_unique<EngineSettings>(
            state_->registry, settings, engine.platform_dispatcher().submission(), state_->options.read_rights, state_->options.write_rights
        );
    }

    Registry& Service::registry() noexcept {
        return state_->registry;
    }

    Checked<Handle> Service::mint(std::string domain) {
        if (!state_->gate->accepting)
            return std::unexpected(Failure{Code::Expired});
        return state_->authority.mint(std::move(domain));
    }

    Checked<void> Service::alias(std::string name, Handle handle) {
        if (!state_->gate->accepting)
            return std::unexpected(Failure{Code::Expired});
        return state_->authority.alias(state_->context, std::move(name), std::move(handle));
    }

    std::shared_ptr<Presentation::Connection> Service::connect() {
        if (!state_->gate->accepting)
            throw std::logic_error("Cannot connect to a closed console service");
        auto client = std::make_shared<Client>(state_);
        std::erase_if(state_->clients, [](const auto& weak) { return weak.expired(); });
        state_->clients.push_back(client);
        return client;
    }

    void Service::close() noexcept {
        if (!state_->gate->accepting)
            return;
        state_->gate->accepting = false;
        state_->engine_settings.reset();
        for (const auto& weak : state_->clients)
            if (const auto client = weak.lock())
                client->close();
        state_->authority.expire();
    }
}
