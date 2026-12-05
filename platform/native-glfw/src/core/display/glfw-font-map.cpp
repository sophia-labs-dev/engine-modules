#include "glfw-font-map.h"

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace CE::Platform::GLFW::Detail {
    GlfwFontMap::~GlfwFontMap() {
        release();
    }

    void GlfwFontMap::acquire() noexcept {
#if defined(__linux__)
        if (library_)
            return;

        // Borrow PangoCairo already loaded for Wayland decorations, keeping it
        // loaded until both font maps have released their references.
        auto* library = dlopen("libpangocairo-1.0.so.0", RTLD_NOW | RTLD_NOLOAD);
        if (!library)
            return;
        const auto create = reinterpret_cast<_PangoFontMap* (*)()>(dlsym(library, "pango_cairo_font_map_new"));
        const auto get_default = reinterpret_cast<_PangoFontMap* (*)()>(dlsym(library, "pango_cairo_font_map_get_default"));
        const auto set_default = reinterpret_cast<void (*)(_PangoCairoFontMap*)>(dlsym(library, "pango_cairo_font_map_set_default"));
        const auto ref = reinterpret_cast<void* (*)(void*)>(dlsym(library, "g_object_ref"));
        const auto unref = reinterpret_cast<void (*)(void*)>(dlsym(library, "g_object_unref"));
        if (!create || !get_default || !set_default || !ref || !unref) {
            dlclose(library);
            return;
        }

        auto* previous = get_default();
        if (previous)
            ref(previous);
        auto* owned = create();
        if (!owned) {
            if (previous)
                unref(previous);
            dlclose(library);
            return;
        }
        set_default(reinterpret_cast<_PangoCairoFontMap*>(owned));
        library_ = library;
        previous_ = previous;
        owned_ = owned;
        get_default_ = get_default;
        set_default_ = set_default;
        unref_ = unref;
#endif
    }

    void GlfwFontMap::release() noexcept {
#if defined(__linux__)
        if (!library_)
            return;

        // A host may replace the thread default while the engine is running.
        if (get_default_() == owned_)
            set_default_(reinterpret_cast<_PangoCairoFontMap*>(previous_));
        unref_(owned_);
        if (previous_)
            unref_(previous_);
        dlclose(library_);
        library_ = nullptr;
        previous_ = nullptr;
        owned_ = nullptr;
        get_default_ = nullptr;
        set_default_ = nullptr;
        unref_ = nullptr;
#endif
    }
}
