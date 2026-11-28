#pragma once

#include <cheryl/ui/rmlui/scene.h>

#include <cstddef>
#include <memory>
#include <optional>

namespace CE::UI::RmlUi {
    /** Bounded complete-scene reuse for one serialized owner, provider and fixed material
     * configuration. Recordings retain texture generations; scenes retain GPU handles.
     * Standalone users keep that binding fixed and clear before changing it. SceneUploader
     * enforces the binding for its default-material cache. The byte budget accounts for
     * retained CPU vertex capacity, not total live CPU or native GPU residency.
     */
    class SceneCache {
        struct State;
        std::unique_ptr<State> state_;

    public:
        static constexpr std::size_t maximum_entries = 8;
        static constexpr std::size_t maximum_vertex_bytes = 16 * 1024 * 1024;

        CE_UI_RMLUI_API explicit SceneCache(std::size_t max_entries = maximum_entries, std::size_t max_vertex_bytes = maximum_vertex_bytes);
        CE_UI_RMLUI_API ~SceneCache();
        SceneCache(const SceneCache&) = delete;
        SceneCache& operator=(const SceneCache&) = delete;

        [[nodiscard]] CE_UI_RMLUI_API static bool
        equivalent(const CE::UI::RmlUi::RecordedScene& first, const CE::UI::RmlUi::RecordedScene& second) noexcept;
        // Promotes an exact content match. The borrowed pointer survives find(),
        // and remains valid until remember()/clear() replaces or evicts its entry.
        [[nodiscard]] CE_UI_RMLUI_API const CE::UI::RmlUi::Scene* find(const CE::UI::RmlUi::RecordedScene& recording);
        struct Match {
            std::shared_ptr<const CE::UI::RmlUi::RecordedScene> recording;
            const CE::UI::RmlUi::Scene* scene;
        };
        // Reuse both generations on a hit. The recording remains owned by the
        // caller; the scene pointer has the same borrowed lifetime as find().
        [[nodiscard]] CE_UI_RMLUI_API std::optional<Match> find_match(const CE::UI::RmlUi::RecordedScene& recording);
        // Call on the serialized cache owner after a complete upload.
        // Null/oversized recordings are skipped. Limits can be lowered, not raised.
        CE_UI_RMLUI_API void remember(std::shared_ptr<const CE::UI::RmlUi::RecordedScene> recording, CE::UI::RmlUi::Scene scene);
        [[nodiscard]] CE_UI_RMLUI_API std::size_t size() const noexcept;
        // Retained CPU vertex allocation bytes (textures are shared immutable assets).
        [[nodiscard]] CE_UI_RMLUI_API std::size_t resident_bytes() const noexcept;
        CE_UI_RMLUI_API void clear() noexcept;
    };

}
