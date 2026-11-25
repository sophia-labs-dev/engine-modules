#include <cheryl/tools/console/button.h>

#include <new>
#include <set>
#include <stdexcept>

namespace CE::Tools::Console {
    namespace Detail {
        struct ButtonState {
            std::function<bool(bool)> apply;
            std::set<std::uint64_t> sources;
            bool active = true;
            bool applying = false;

            explicit ButtonState(std::function<bool(bool)> callback)
            : apply(std::move(callback)) {}
            bool held() const noexcept { return !sources.empty(); }
            void release_closed() noexcept {
                if (active || applying || sources.empty())
                    return;
                sources.clear();
                try {
                    static_cast<void>(apply(false));
                } catch (...) {}
            }
        };
    }

    namespace {
        class ButtonWork final : public Work {
            std::shared_ptr<Detail::ButtonState> owner_;
            std::uint64_t source_;
            bool pressed_;
        public:
            ButtonWork(std::shared_ptr<Detail::ButtonState> owner, std::uint64_t source, bool pressed)
            : owner_(std::move(owner)), source_(source), pressed_(pressed) {
                result.value = Value::boolean(owner_->held());
            }
            void step() noexcept override {
                if (terminal(result.stage))
                    return;
                if (!owner_->active) {
                    close();
                    return;
                }
                if (owner_->applying) {
                    result.stage = Stage::Refused;
                    result.failure = {Code::Reentrant};
                    return;
                }
                if ((pressed_ && owner_->sources.contains(source_)) ||
                    (!pressed_ && (source_ ? !owner_->sources.contains(source_) : owner_->sources.empty()))) {
                    result.value.data = owner_->held();
                    result.stage = Stage::Succeeded;
                    return;
                }
                if (pressed_ && owner_->sources.size() == ButtonCommands::source_count) {
                    result.value.data = owner_->held();
                    result.stage = Stage::Refused;
                    result.failure = {Code::Capacity};
                    return;
                }
                try {
                    if ((pressed_ && owner_->held()) || (!pressed_ && source_ && owner_->sources.size() > 1)) {
                        if (pressed_)
                            owner_->sources.insert(source_);
                        else
                            owner_->sources.erase(source_);
                        result.value.data = true;
                        result.stage = Stage::Succeeded;
                        return;
                    }
                    auto proposed = owner_->sources;
                    if (pressed_)
                        proposed.insert(source_);
                    else if (source_ == 0)
                        proposed.clear();
                    else
                        proposed.erase(source_);
                    const bool next = !proposed.empty();
                    bool accepted = true;
                    if (next != owner_->held()) {
                        owner_->applying = true;
                        try {
                            accepted = owner_->apply(next);
                        } catch (...) {
                            owner_->applying = false;
                            owner_->release_closed();
                            throw;
                        }
                        owner_->applying = false;
                    }
                    if (accepted)
                        owner_->sources.swap(proposed);
                    owner_->release_closed();
                    result.value.data = owner_->held();
                    if (!owner_->active) {
                        close();
                        return;
                    }
                    result.stage = accepted ? Stage::Succeeded : Stage::Refused;
                    if (!accepted)
                        result.failure = {Code::Owner};
                } catch (const std::bad_alloc&) {
                    result.stage = Stage::Failed;
                    result.failure = {Code::Allocation};
                } catch (...) {
                    result.stage = Stage::Failed;
                    result.failure = {Code::Owner};
                }
            }
            void close() noexcept override {
                if (!terminal(result.stage)) {
                    result.stage = Stage::Cancelled;
                    result.failure = {Code::Cancelled};
                }
            }
        };
    }

    ButtonCommands::ButtonCommands(Registry& registry, std::string name, std::function<bool(bool)> apply, Rights rights)
    : state_(std::make_shared<Detail::ButtonState>(std::move(apply))) {
        if (!state_->apply)
            throw std::invalid_argument("Button commands require an owner callback");
        Schema source;
        source.type = Type::Unsigned;
        Schema output;
        output.type = Type::Boolean;
        Descriptor descriptor;
        descriptor.name = "+" + name;
        descriptor.help = "Holds the action for this input source.";
        descriptor.domain = "button";
        descriptor.kind = Kind::Action;
        descriptor.rights = rights;
        descriptor.arguments = {{"source", source}};
        descriptor.result = output;
        auto installed = registry.add<std::uint64_t>(descriptor, [owner = state_](const Context&, std::uint64_t selected) {
            return std::make_shared<ButtonWork>(owner, selected, true);
        });
        if (!installed)
            throw std::runtime_error("Cannot register button press");
        press_ = std::move(*installed);
        descriptor.name = "-" + name;
        descriptor.help = "Releases this input source; source zero releases all holders.";
        installed = registry.add<std::uint64_t>(std::move(descriptor), [owner = state_](const Context&, std::uint64_t selected) {
            return std::make_shared<ButtonWork>(owner, selected, false);
        });
        if (!installed)
            throw std::runtime_error("Cannot register button release");
        release_ = std::move(*installed);
    }
    ButtonCommands::~ButtonCommands() {
        close();
    }
    bool ButtonCommands::held() const noexcept {
        return state_->held();
    }
    void ButtonCommands::close() noexcept {
        press_.reset();
        release_.reset();
        state_->active = false;
        state_->release_closed();
    }
}
