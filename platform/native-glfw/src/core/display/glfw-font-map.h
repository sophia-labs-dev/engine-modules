#pragma once

#include <cheryl/export.h>

#if defined(__linux__)
struct _PangoFontMap;
struct _PangoCairoFontMap;
#endif

namespace CE::Platform::GLFW::Detail {
    // Scope GTK decoration fonts to the shared GLFW lifetime on the platform thread.
    class GlfwFontMap final {
#if defined(__linux__)
        void* library_ = nullptr;
        _PangoFontMap* previous_ = nullptr;
        _PangoFontMap* owned_ = nullptr;
        _PangoFontMap* (*get_default_)() = nullptr;
        void (*set_default_)(_PangoCairoFontMap*) = nullptr;
        void (*unref_)(void*) = nullptr;
#endif

    public:
        GlfwFontMap() = default;
        CE_NATIVE_GLFW_API ~GlfwFontMap();
        GlfwFontMap(const GlfwFontMap&) = delete;
        GlfwFontMap& operator=(const GlfwFontMap&) = delete;

        CE_NATIVE_GLFW_API void acquire() noexcept;
        CE_NATIVE_GLFW_API void release() noexcept;
    };
}
