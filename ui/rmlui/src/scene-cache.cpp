#include <ui/rmlui/scene-cache.h>

#include <algorithm>
#include <list>
#include <utility>

namespace CE::UI::RmlUi {

    bool SceneCache::equivalent(const RecordedScene& a, const RecordedScene& b) noexcept {
        if (a.width() != b.width() || a.height() != b.height() || a.draws().size() != b.draws().size())
            return false;
        const auto left = a.draws(), right = b.draws();
        for (std::size_t index = 0; index < left.size(); ++index) {
            const auto& first = left[index];
            const auto& second = right[index];
            // Ownership identity distinguishes immutable texture generations even
            // for aliasing shared_ptr handles; neither pixels nor struct padding
            // are compared. Retaining the generation also prevents address reuse.
            if (first.vertices.size() != second.vertices.size() || first.clip != second.clip ||
                first.texture.get() != second.texture.get() || first.texture.owner_before(second.texture) ||
                second.texture.owner_before(first.texture))
                return false;
            for (std::size_t vertex = 0; vertex < first.vertices.size(); ++vertex) {
                const auto& x = first.vertices[vertex];
                const auto& y = second.vertices[vertex];
                if (x.x != y.x || x.y != y.y || x.z != y.z || x.u != y.u || x.v != y.v || x.r != y.r || x.g != y.g || x.b != y.b ||
                    x.a != y.a)
                    return false;
            }
        }
        return true;
    }

    namespace {
        std::size_t vertex_bytes(const RecordedScene& recording, const std::size_t budget) {
            constexpr auto element = sizeof(CE::Rendering::Geometry::Vertex2DColor);
            std::size_t result = 0;
            for (const auto& draw : recording.draws()) {
                if (draw.vertices.capacity() > (budget - result) / element)
                    return budget + 1;
                result += draw.vertices.capacity() * element;
            }
            return result;
        }
    }

    struct SceneCache::State {
        struct Entry {
            std::shared_ptr<const RecordedScene> recording;
            CE::UI::RmlUi::Scene scene;
            std::size_t bytes;
        };
        State(const std::size_t count, const std::size_t budget)
        : limit(std::min(count, maximum_entries)), budget(std::min(budget, maximum_vertex_bytes)) {}
        std::size_t limit, budget, bytes = 0;
        std::list<Entry> entries;
    };

    SceneCache::SceneCache(const std::size_t max_entries, const std::size_t max_vertex_bytes)
    : state_(std::make_unique<State>(max_entries, max_vertex_bytes)) {}
    SceneCache::~SceneCache() = default;

    const CE::UI::RmlUi::Scene* SceneCache::find(const RecordedScene& recording) {
        const auto match = find_match(recording);
        return match ? match->scene : nullptr;
    }

    std::optional<SceneCache::Match> SceneCache::find_match(const RecordedScene& recording) {
        for (auto entry = state_->entries.begin(); entry != state_->entries.end(); ++entry) {
            if (!equivalent(*entry->recording, recording))
                continue;
            state_->entries.splice(state_->entries.begin(), state_->entries, entry);
            const auto& found = state_->entries.front();
            return Match{found.recording, &found.scene};
        }
        return {};
    }

    void SceneCache::remember(std::shared_ptr<const RecordedScene> recording, CE::UI::RmlUi::Scene scene) {
        if (!recording || !state_->limit)
            return;
        const auto bytes = vertex_bytes(*recording, state_->budget);
        if (bytes > state_->budget)
            return;
        for (auto entry = state_->entries.begin(); entry != state_->entries.end(); ++entry) {
            if (!equivalent(*entry->recording, *recording))
                continue;
            state_->bytes -= entry->bytes;
            entry->recording = std::move(recording);
            entry->scene = std::move(scene);
            entry->bytes = bytes;
            state_->bytes += bytes;
            state_->entries.splice(state_->entries.begin(), state_->entries, entry);
            // Equal content can arrive in a vector with a larger capacity.
            while (state_->bytes > state_->budget) {
                state_->bytes -= state_->entries.back().bytes;
                state_->entries.pop_back();
            }
            return;
        }
        // Allocate the new list node before changing existing cache residency.
        state_->entries.push_front({std::move(recording), std::move(scene), bytes});
        state_->bytes += bytes;
        while (state_->entries.size() > state_->limit || state_->bytes > state_->budget) {
            state_->bytes -= state_->entries.back().bytes;
            state_->entries.pop_back();
        }
    }

    std::size_t SceneCache::size() const noexcept {
        return state_->entries.size();
    }
    std::size_t SceneCache::resident_bytes() const noexcept {
        return state_->bytes;
    }
    void SceneCache::clear() noexcept {
        state_->entries.clear();
        state_->bytes = 0;
    }

}
