#include <core/display/display-system.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <exception>

struct _PangoFontMap;
struct _GObject;

namespace {
    bool destroyed[3]{};
}

int main() {
    if (!std::getenv("WAYLAND_DISPLAY"))
        return 77;
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WAYLAND);
    bool initialized = false;
    try {
        for (int iteration = 0; iteration < 3; ++iteration) {
            {
                CE::Platform::GLFW::DisplaySystem first;
                initialized = true;
                auto* library = dlopen("libpangocairo-1.0.so.0", RTLD_NOW | RTLD_NOLOAD);
                if (!library)
                    return 77;
                const auto get_default = reinterpret_cast<_PangoFontMap* (*)()>(dlsym(library, "pango_cairo_font_map_get_default"));
                const auto weak_ref =
                    reinterpret_cast<void (*)(_GObject*, void (*)(void*, _GObject*), void*)>(dlsym(library, "g_object_weak_ref"));
                dlclose(library); // The probe must not extend Pango's production lifetime.
                if (!get_default || !weak_ref)
                    return 77;
                auto* decoration = get_default();
                weak_ref(
                    reinterpret_cast<_GObject*>(decoration), [](void* value, _GObject*) { *static_cast<bool*>(value) = true; },
                    &destroyed[iteration]
                );
                {
                    CE::Platform::GLFW::DisplaySystem second;
                    if (get_default() != decoration)
                        return 2;
                    auto* window =
                        second.create_opengl_window(second.primary_monitor(), CE::Platform::WindowMode::NORMAL, 320, 240, "Font lifecycle");
                    window->make_context_current(0);
                    for (int frame = 0; frame < 3; ++frame) {
                        glfwPollEvents();
                        window->swap_buffers();
                    }
                    window->release_context();
                }
                if (destroyed[iteration] || get_default() != decoration)
                    return 3;
            }
            if (!destroyed[iteration])
                return 4;
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Font lifecycle: %s\n", error.what());
        return initialized ? 5 : 77;
    }
    std::fputs("Three shared display lifetimes released their font maps\n", stderr);
    return 0;
}
