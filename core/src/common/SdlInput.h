#pragma once
#include <SDL.h>

namespace frondInput {

// Called from the event pump. Touch and stylus events can also arrive as a synthetic mouse.
struct Pointer {
    bool finger, mouse, duplicate, down, up;

    explicit Pointer(const SDL_Event& event) {
        const auto type = event.type;
        finger = type == SDL_FINGERDOWN || type == SDL_FINGERUP || type == SDL_FINGERMOTION;
        mouse = type == SDL_MOUSEBUTTONDOWN || type == SDL_MOUSEBUTTONUP || type == SDL_MOUSEMOTION;
        duplicate = mouse && (type == SDL_MOUSEMOTION ? event.motion.which : event.button.which) == SDL_TOUCH_MOUSEID;
        down = type == SDL_FINGERDOWN || type == SDL_MOUSEBUTTONDOWN;
        up = type == SDL_FINGERUP || type == SDL_MOUSEBUTTONUP;
    }
};

}  // namespace frondInput
