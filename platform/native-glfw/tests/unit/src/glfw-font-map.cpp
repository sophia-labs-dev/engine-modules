#include <core/display/glfw-font-map.h>
#include <gtest/gtest.h>

#if defined(__linux__)
#include <dlfcn.h>

struct _GObject;
struct _PangoFontFamily;

namespace {
    struct PangoApi {
        // Pango's Fontconfig initialization workers can outlive the font maps.
        // Keep this explicitly loaded fixture library resident until process exit.
        void* library = dlopen("libpangocairo-1.0.so.0", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
        _PangoFontMap* (*create)() = nullptr;
        _PangoFontMap* (*get_default)() = nullptr;
        void (*set_default)(_PangoCairoFontMap*) = nullptr;
        void* (*ref)(void*) = nullptr;
        void (*unref)(void*) = nullptr;
        void (*weak_ref)(_GObject*, void (*)(void*, _GObject*), void*) = nullptr;
        void (*list_families)(_PangoFontMap*, _PangoFontFamily***, int*) = nullptr;
        _PangoFontMap* previous = nullptr;

        PangoApi() {
            if (!library)
                return;
            create = reinterpret_cast<decltype(create)>(dlsym(library, "pango_cairo_font_map_new"));
            get_default = reinterpret_cast<decltype(get_default)>(dlsym(library, "pango_cairo_font_map_get_default"));
            set_default = reinterpret_cast<decltype(set_default)>(dlsym(library, "pango_cairo_font_map_set_default"));
            ref = reinterpret_cast<decltype(ref)>(dlsym(library, "g_object_ref"));
            unref = reinterpret_cast<decltype(unref)>(dlsym(library, "g_object_unref"));
            weak_ref = reinterpret_cast<decltype(weak_ref)>(dlsym(library, "g_object_weak_ref"));
            list_families = reinterpret_cast<decltype(list_families)>(dlsym(library, "pango_font_map_list_families"));
            if (available()) {
                previous = get_default();
                if (previous)
                    ref(previous);
            }
        }

        ~PangoApi() {
            if (previous) {
                set_default(reinterpret_cast<_PangoCairoFontMap*>(previous));
                unref(previous);
            }
            if (library)
                dlclose(library);
        }

        bool available() const { return create && get_default && set_default && ref && unref && weak_ref && list_families; }

        _PangoFontMap* install_host() const {
            auto* map = create();
            set_default(reinterpret_cast<_PangoCairoFontMap*>(map));
            unref(map);
            return map;
        }

        void observe_destruction(_PangoFontMap* map, bool& destroyed) const {
            weak_ref(reinterpret_cast<_GObject*>(map), [](void* result, _GObject*) { *static_cast<bool*>(result) = true; }, &destroyed);
        }
    };
}

TEST(glfw_fonts, restores_host) {
    PangoApi pango;
    if (!pango.available())
        GTEST_SKIP() << "PangoCairo is not installed";
    auto* host = pango.install_host();
    bool destroyed = false;
    {
        CE::Platform::GLFW::Detail::GlfwFontMap fonts;
        fonts.acquire();
        auto* decoration = pango.get_default();
        ASSERT_NE(decoration, host);
        pango.observe_destruction(decoration, destroyed);
        int count = 0;
        pango.list_families(decoration, nullptr, &count);
        EXPECT_GT(count, 0);
        EXPECT_FALSE(destroyed);
    }
    EXPECT_TRUE(destroyed);
    EXPECT_EQ(pango.get_default(), host);
}

TEST(glfw_fonts, host_replacement) {
    PangoApi pango;
    if (!pango.available())
        GTEST_SKIP() << "PangoCairo is not installed";
    pango.install_host();
    CE::Platform::GLFW::Detail::GlfwFontMap fonts;
    fonts.acquire();
    bool destroyed = false;
    pango.observe_destruction(pango.get_default(), destroyed);
    auto* replacement = pango.install_host();
    EXPECT_FALSE(destroyed);
    fonts.release();
    EXPECT_TRUE(destroyed);
    EXPECT_EQ(pango.get_default(), replacement);
}

TEST(glfw_fonts, repeated) {
    PangoApi pango;
    if (!pango.available())
        GTEST_SKIP() << "PangoCairo is not installed";
    auto* host = pango.install_host();
    CE::Platform::GLFW::Detail::GlfwFontMap fonts;
    for (int iteration = 0; iteration < 3; ++iteration) {
        fonts.acquire();
        auto* decoration = pango.get_default();
        ASSERT_NE(decoration, host);
        fonts.acquire();
        EXPECT_EQ(pango.get_default(), decoration);
        bool destroyed = false;
        pango.observe_destruction(decoration, destroyed);
        fonts.release();
        EXPECT_TRUE(destroyed);
        EXPECT_EQ(pango.get_default(), host);
        fonts.release();
        EXPECT_EQ(pango.get_default(), host);
    }
}
#endif
