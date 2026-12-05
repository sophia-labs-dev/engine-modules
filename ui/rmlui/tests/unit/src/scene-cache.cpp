#include <gtest/gtest.h>

#include <cheryl/ui/rmlui/scene-cache.h>

#include <array>
#include <memory>
#include <vector>

namespace {
    using namespace CE::UI::RmlUi;

    class Fixture {
    public:
        RenderTarget renderer;
        Rml::CompiledGeometryHandle geometry = 0;
        Rml::TextureHandle texture = 0;

        Fixture() { set_geometry(); }
        void set_geometry(const unsigned component = 99) {
            std::array<Rml::Vertex, 3> vertices{
                Rml::Vertex{{0, 0}, {128, 0, 0, 128}, {0, 0}}, Rml::Vertex{{20, 0}, {0, 255, 0, 255}, {1, 0}},
                Rml::Vertex{{0, 20}, {0, 0, 128, 128}, {0, 1}}
            };
            switch (component) {
                case 0:
                    vertices[0].position.x = 1;
                    break;
                case 1:
                    vertices[0].position.y = 1;
                    break;
                case 2:
                    vertices[0].tex_coord.x = .2f;
                    break;
                case 3:
                    vertices[0].tex_coord.y = .2f;
                    break;
                case 4:
                    vertices[0].colour.red = 120;
                    break;
                case 5:
                    vertices[0].colour.green = 20;
                    break;
                case 6:
                    vertices[0].colour.blue = 20;
                    break;
                case 7:
                    vertices[0].colour.alpha = 120;
                    break;
            }
            constexpr std::array<int, 3> indices{0, 1, 2};
            if (geometry)
                renderer.ReleaseGeometry(geometry);
            geometry = renderer.CompileGeometry({vertices.data(), vertices.size()}, {indices.data(), indices.size()});
        }
        void set_texture(const unsigned char value = 128) {
            if (texture)
                renderer.ReleaseTexture(texture);
            const std::array<unsigned char, 4> pixels{value, 0, 0, 255};
            texture = renderer.GenerateTexture({pixels.data(), pixels.size()}, {1, 1});
        }
        std::shared_ptr<const RecordedScene> record(
            const int width = 320,
            const int height = 240,
            const bool clip = false,
            const bool reversed = false,
            const unsigned count = 2,
            const Rml::Vector2f translation = {}
        ) {
            renderer.set_view({width, height});
            renderer.begin_recording();
            renderer.EnableScissorRegion(clip);
            if (clip)
                renderer.SetScissorRegion(Rml::Rectanglei::FromCorners({1, 2}, {100, 80}));
            for (unsigned draw = 0; draw < count; ++draw) {
                const auto offset = static_cast<float>(reversed ? count - draw - 1 : draw);
                renderer.RenderGeometry(geometry, {translation.x + offset, translation.y}, texture);
            }
            return std::make_shared<const RecordedScene>(renderer.finish_recording());
        }
    };

    std::size_t bytes(const RecordedScene& scene) {
        std::size_t result = 0;
        for (const auto& draw : scene.draws())
            result += draw.vertices.capacity() * sizeof(draw.vertices[0]);
        return result;
    }

    TEST(RmlUiSceneCache, ExactRecording) {
        Fixture fixture;
        SceneCache cache;
        const auto original = fixture.record();
        ASSERT_TRUE(!cache.find(*original)) << "An empty cache returned an uploaded scene";
        cache.remember(original, Scene{});
        const auto* uploaded = cache.find(*original);
        ASSERT_TRUE(uploaded && cache.find(*fixture.record()) == uploaded)
            << "Equivalent independent CPU recordings did not reuse the complete uploaded scene";
        ASSERT_TRUE(cache.size() == 1 && cache.resident_bytes() == bytes(*original))
            << "Cache did not account for retained vertex allocations";
        ASSERT_TRUE(!cache.find(*fixture.record(321))) << "Logical width change reused stale projection";
        ASSERT_TRUE(!cache.find(*fixture.record(320, 241))) << "Logical height change reused stale projection";
        ASSERT_TRUE(!cache.find(*fixture.record(320, 240, true))) << "Clip change reused stale scissor state";
        ASSERT_TRUE(!cache.find(*fixture.record(320, 240, false, true))) << "Changed authored draw order reused stale packets";
        ASSERT_TRUE(!cache.find(*fixture.record(320, 240, false, false, 1))) << "A missing draw reused stale packets";
        ASSERT_TRUE(!cache.find(*fixture.record(320, 240, false, false, 2, {.25f, .5f}))) << "Translated geometry reused stale vertices";
        for (unsigned component = 0; component < 8; ++component) {
            fixture.set_geometry(component);
            ASSERT_TRUE(!cache.find(*fixture.record())) << "Changed vertex position, UV or RGBA reused stale geometry";
        }
        fixture.set_geometry();
        ASSERT_TRUE(cache.find(*fixture.record()) == uploaded) << "Returning to the original geometry lost a retained scene";
        auto depth_changed = *original;
        const_cast<RecordedDraw&>(depth_changed.draws()[0]).vertices[0].z = .5f;
        ASSERT_TRUE(!SceneCache::equivalent(*original, depth_changed)) << "Changed vertex depth reused stale geometry";
        auto clip_extent_changed = *original;
        const_cast<RecordedDraw&>(clip_extent_changed.draws()[0]).clip.logical_width += 1;
        ASSERT_TRUE(!SceneCache::equivalent(*original, clip_extent_changed)) << "Changed clip reference extent reused stale scissor state";
        cache.remember(fixture.record(), Scene{});
        ASSERT_TRUE(cache.size() == 1) << "Remembering equal content created duplicate cache entries";
    }

    TEST(RmlUiSceneCache, TextureGenerations) {
        Fixture fixture;
        SceneCache cache;
        fixture.set_texture();
        auto original = fixture.record();
        const std::weak_ptr<const CE::Assets::Images::Decoded> retained = original->draws()[0].texture;
        cache.remember(original, Scene{});
        ASSERT_TRUE(cache.find(*fixture.record())) << "The same retained texture generation missed the UI cache";
        auto aliased = *original;
        const auto pointer = original->draws()[0].texture.get();
        const_cast<RecordedDraw&>(aliased.draws()[0]).texture =
            std::shared_ptr<const CE::Assets::Images::Decoded>(pointer, [](const auto*) {});
        ASSERT_TRUE(!SceneCache::equivalent(*original, aliased)) << "Texture address equality hid a different ownership generation";
        fixture.set_texture(); // Identical pixels, new immutable recorder generation.
        ASSERT_TRUE(!cache.find(*fixture.record())) << "A replacement texture generation reused an old uploaded image";
        fixture.set_texture(64);
        ASSERT_TRUE(!cache.find(*fixture.record())) << "Changed texture pixels reused an old uploaded image";
        original.reset();
        ASSERT_TRUE(!retained.expired()) << "Cache failed to retain the recorded texture generation";
        aliased = RecordedScene{};
        cache.clear();
        ASSERT_TRUE(retained.expired()) << "Clearing the cache retained an obsolete texture generation";
        ASSERT_TRUE(cache.size() == 0 && cache.resident_bytes() == 0) << "Cache clear left residency accounting behind";
    }

    TEST(RmlUiSceneCache, MatchedOwnership) {
        Fixture fixture;
        SceneCache cache;
        auto original = fixture.record();
        const std::weak_ptr<const RecordedScene> retained = original;
        cache.remember(original, Scene{});
        auto independent = fixture.record();
        const std::weak_ptr<const RecordedScene> discarded = independent;
        auto match = cache.find_match(*independent);
        ASSERT_TRUE(match && match->recording == original && match->scene == cache.find(*original))
            << "A cache hit did not return the original recording and its matching uploaded scene";
        ASSERT_TRUE(
            match->recording->draws()[0].vertices.data() == original->draws()[0].vertices.data() &&
            match->recording->draws()[0].vertices.data() != independent->draws()[0].vertices.data()
        ) << "A cache hit duplicated vertices instead of sharing the retained recording";
        independent.reset();
        ASSERT_TRUE(discarded.expired()) << "A cache hit retained the redundant incoming recording";
        original.reset();
        cache.clear();
        ASSERT_TRUE(!retained.expired()) << "The caller lost its matched recording when the cache evicted it";
        match.reset();
        ASSERT_TRUE(retained.expired()) << "A released cache match leaked its recording";
    }

    TEST(RmlUiSceneCache, BoundedLru) {
        Fixture fixture;
        const auto a = fixture.record();
        const auto b = fixture.record(321);
        const auto c = fixture.record(322);
        SceneCache cache(2);
        cache.remember(a, Scene{});
        cache.remember(b, Scene{});
        ASSERT_TRUE(cache.find(*a)) << "LRU lookup failed to find a retained recording";
        cache.remember(c, Scene{});
        ASSERT_TRUE(cache.size() == 2 && cache.find(*a) && cache.find(*c) && !cache.find(*b))
            << "UI cache did not evict the least recently used complete scene";
        const auto one = bytes(*a);
        SceneCache budget(8, one);
        budget.remember(a, Scene{});
        budget.remember(b, Scene{});
        ASSERT_TRUE(budget.size() == 1 && budget.resident_bytes() <= one && !budget.find(*a) && budget.find(*b))
            << "Vertex memory budget did not evict prior uploaded scenes";
        const auto larger = fixture.record(320, 240, false, false, 3);
        budget.remember(larger, Scene{});
        ASSERT_TRUE(budget.size() == 1 && budget.find(*b) && !budget.find(*larger))
            << "Oversized recording displaced a usable cached scene or exceeded the vertex budget";
        SceneCache disabled(0);
        disabled.remember(a, Scene{});
        disabled.remember({}, Scene{});
        ASSERT_TRUE(disabled.size() == 0 && !disabled.find(*a)) << "Disabled UI cache retained an entry";
        SceneCache clamped(99, SceneCache::maximum_vertex_bytes * 2);
        std::vector<std::shared_ptr<const RecordedScene>> scenes;
        for (int index = 0; index < 12; ++index) {
            scenes.push_back(fixture.record(400 + index));
            clamped.remember(scenes.back(), Scene{});
        }
        ASSERT_TRUE(clamped.size() == SceneCache::maximum_entries && !clamped.find(*scenes.front()))
            << "Caller-supplied limits raised the absolute eight-scene cache bound";
    }
}
