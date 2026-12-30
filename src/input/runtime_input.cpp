#include "input/runtime_input.h"

#include "core/diagnostics.h"

#include <SDL3/SDL.h>

#include <algorithm>

namespace chrome::input {

namespace {

template <typename T>
void EraseListener(std::vector<T>& list, uint64_t id) {
    list.erase(
        std::remove_if(list.begin(), list.end(), [id](const T& item) { return item.id == id; }),
        list.end());
}

template <typename T>
bool HasListener(const std::vector<T>& list, uint64_t id) {
    return std::any_of(list.begin(), list.end(), [id](const T& item) { return item.id == id; });
}

template <typename T>
void UpsertListener(std::vector<T>& list, uint64_t id, InputListenerCallbacks callbacks) {
    for (auto& item : list) {
        if (item.id == id) {
            item.callbacks = std::move(callbacks);
            return;
        }
    }
    list.push_back(T{id, std::move(callbacks)});
}

} // namespace

void RuntimeInput::SetScreenBounds(float width, float height) {
    screenWidth_ = std::max(1.0f, width);
    screenHeight_ = std::max(1.0f, height);
    state_.mouseX = std::clamp(state_.mouseX, 1.0f, screenWidth_);
    state_.mouseY = std::clamp(state_.mouseY, 1.0f, screenHeight_);
}

int32_t RuntimeInput::TranslateSdlScancodeToDik(int32_t sdlScancode) {
    switch (static_cast<SDL_Scancode>(sdlScancode)) {
        case SDL_SCANCODE_ESCAPE:       return EKey::kEscape;
        case SDL_SCANCODE_1:            return EKey::k1;
        case SDL_SCANCODE_2:            return EKey::k2;
        case SDL_SCANCODE_3:            return EKey::k3;
        case SDL_SCANCODE_4:            return EKey::k4;
        case SDL_SCANCODE_5:            return EKey::k5;
        case SDL_SCANCODE_6:            return EKey::k6;
        case SDL_SCANCODE_7:            return EKey::k7;
        case SDL_SCANCODE_8:            return EKey::k8;
        case SDL_SCANCODE_9:            return EKey::k9;
        case SDL_SCANCODE_0:            return EKey::k0;
        case SDL_SCANCODE_MINUS:        return EKey::kMinus;
        case SDL_SCANCODE_EQUALS:       return EKey::kEquals;
        case SDL_SCANCODE_BACKSPACE:    return EKey::kBack;
        case SDL_SCANCODE_TAB:          return EKey::kTab;
        case SDL_SCANCODE_Q:            return EKey::kQ;
        case SDL_SCANCODE_W:            return EKey::kW;
        case SDL_SCANCODE_E:            return EKey::kE;
        case SDL_SCANCODE_R:            return EKey::kR;
        case SDL_SCANCODE_T:            return EKey::kT;
        case SDL_SCANCODE_Y:            return EKey::kY;
        case SDL_SCANCODE_U:            return EKey::kU;
        case SDL_SCANCODE_I:            return EKey::kI;
        case SDL_SCANCODE_O:            return EKey::kO;
        case SDL_SCANCODE_P:            return EKey::kP;
        case SDL_SCANCODE_LEFTBRACKET:  return EKey::kLBracket;
        case SDL_SCANCODE_RIGHTBRACKET: return EKey::kRBracket;
        case SDL_SCANCODE_RETURN:       return EKey::kReturn;
        case SDL_SCANCODE_LCTRL:        return EKey::kLControl;
        case SDL_SCANCODE_A:            return EKey::kA;
        case SDL_SCANCODE_S:            return EKey::kS;
        case SDL_SCANCODE_D:            return EKey::kD;
        case SDL_SCANCODE_F:            return EKey::kF;
        case SDL_SCANCODE_G:            return EKey::kG;
        case SDL_SCANCODE_H:            return EKey::kH;
        case SDL_SCANCODE_J:            return EKey::kJ;
        case SDL_SCANCODE_K:            return EKey::kK;
        case SDL_SCANCODE_L:            return EKey::kL;
        case SDL_SCANCODE_SEMICOLON:    return EKey::kSemicolon;
        case SDL_SCANCODE_APOSTROPHE:   return EKey::kApostrophe;
        case SDL_SCANCODE_GRAVE:        return EKey::kGrave;
        case SDL_SCANCODE_LSHIFT:       return EKey::kLShift;
        case SDL_SCANCODE_BACKSLASH:    return EKey::kBackslash;
        case SDL_SCANCODE_Z:            return EKey::kZ;
        case SDL_SCANCODE_X:            return EKey::kX;
        case SDL_SCANCODE_C:            return EKey::kC;
        case SDL_SCANCODE_V:            return EKey::kV;
        case SDL_SCANCODE_B:            return EKey::kB;
        case SDL_SCANCODE_N:            return EKey::kN;
        case SDL_SCANCODE_M:            return EKey::kM;
        case SDL_SCANCODE_COMMA:        return EKey::kComma;
        case SDL_SCANCODE_PERIOD:       return EKey::kPeriod;
        case SDL_SCANCODE_SLASH:        return EKey::kSlash;
        case SDL_SCANCODE_RSHIFT:       return EKey::kRShift;
        case SDL_SCANCODE_KP_MULTIPLY:  return EKey::kMultiply;
        case SDL_SCANCODE_LALT:         return EKey::kLMenu;
        case SDL_SCANCODE_SPACE:        return EKey::kSpace;
        case SDL_SCANCODE_CAPSLOCK:     return EKey::kCapital;
        case SDL_SCANCODE_F1:           return EKey::kF1;
        case SDL_SCANCODE_F2:           return EKey::kF2;
        case SDL_SCANCODE_F3:           return EKey::kF3;
        case SDL_SCANCODE_F4:           return EKey::kF4;
        case SDL_SCANCODE_F5:           return EKey::kF5;
        case SDL_SCANCODE_F6:           return EKey::kF6;
        case SDL_SCANCODE_F7:           return EKey::kF7;
        case SDL_SCANCODE_F8:           return EKey::kF8;
        case SDL_SCANCODE_F9:           return EKey::kF9;
        case SDL_SCANCODE_F10:          return EKey::kF10;
        case SDL_SCANCODE_NUMLOCKCLEAR: return EKey::kNumLock;
        case SDL_SCANCODE_SCROLLLOCK:   return EKey::kScroll;
        case SDL_SCANCODE_KP_7:         return EKey::kNumpad7;
        case SDL_SCANCODE_KP_8:         return EKey::kNumpad8;
        case SDL_SCANCODE_KP_9:         return EKey::kNumpad9;
        case SDL_SCANCODE_KP_MINUS:     return EKey::kSubtract;
        case SDL_SCANCODE_KP_4:         return EKey::kNumpad4;
        case SDL_SCANCODE_KP_5:         return EKey::kNumpad5;
        case SDL_SCANCODE_KP_6:         return EKey::kNumpad6;
        case SDL_SCANCODE_KP_PLUS:      return EKey::kAdd;
        case SDL_SCANCODE_KP_1:         return EKey::kNumpad1;
        case SDL_SCANCODE_KP_2:         return EKey::kNumpad2;
        case SDL_SCANCODE_KP_3:         return EKey::kNumpad3;
        case SDL_SCANCODE_KP_0:         return EKey::kNumpad0;
        case SDL_SCANCODE_KP_PERIOD:    return EKey::kDecimal;
        case SDL_SCANCODE_F11:          return EKey::kF11;
        case SDL_SCANCODE_F12:          return EKey::kF12;
        case SDL_SCANCODE_KP_ENTER:     return EKey::kNumpadEnter;
        case SDL_SCANCODE_RCTRL:        return EKey::kRControl;
        case SDL_SCANCODE_KP_DIVIDE:    return EKey::kDivide;
        case SDL_SCANCODE_RALT:         return EKey::kRMenu;
        case SDL_SCANCODE_PAUSE:        return EKey::kPause;
        case SDL_SCANCODE_HOME:         return EKey::kHome;
        case SDL_SCANCODE_UP:           return EKey::kUp;
        case SDL_SCANCODE_PAGEUP:       return EKey::kPrior;
        case SDL_SCANCODE_LEFT:         return EKey::kLeft;
        case SDL_SCANCODE_RIGHT:        return EKey::kRight;
        case SDL_SCANCODE_END:          return EKey::kEnd;
        case SDL_SCANCODE_DOWN:         return EKey::kDown;
        case SDL_SCANCODE_PAGEDOWN:     return EKey::kNext;
        case SDL_SCANCODE_INSERT:       return EKey::kInsert;
        case SDL_SCANCODE_DELETE:       return EKey::kDelete;
        default:                        return EKey::kNone;
    }
}

int32_t RuntimeInput::TranslateSdlMouseButton(uint8_t sdlButton) {
    // SDL3: 1=Left, 2=Middle, 3=Right, 4=X1, 5=X2
    // Chrome EMouse: kButton1 (0xF000)=Left, kButton2 (0xF001)=Right, kButton3 (0xF002)=Middle
    switch (sdlButton) {
        case SDL_BUTTON_LEFT:   return EMouse::kButton1;
        case SDL_BUTTON_RIGHT:  return EMouse::kButton2;
        case SDL_BUTTON_MIDDLE: return EMouse::kButton3;
        case SDL_BUTTON_X1:     return EMouse::kButton4;
        case SDL_BUTTON_X2:     return EMouse::kButton5;
        default:                return -1;
    }
}

char RuntimeInput::GetKeyAscii(int32_t dikCode, bool shiftDown) {
    switch (dikCode) {
        case EKey::kSpace:      return ' ';
        case EKey::kReturn:
        case EKey::kNumpadEnter:return '\r';
        case EKey::kTab:        return '\t';
        case EKey::kBack:       return '\b';
        case EKey::k1:          return shiftDown ? '!' : '1';
        case EKey::k2:          return shiftDown ? '@' : '2';
        case EKey::k3:          return shiftDown ? '#' : '3';
        case EKey::k4:          return shiftDown ? '$' : '4';
        case EKey::k5:          return shiftDown ? '%' : '5';
        case EKey::k6:          return shiftDown ? '^' : '6';
        case EKey::k7:          return shiftDown ? '&' : '7';
        case EKey::k8:          return shiftDown ? '*' : '8';
        case EKey::k9:          return shiftDown ? '(' : '9';
        case EKey::k0:          return shiftDown ? ')' : '0';
        case EKey::kMinus:      return shiftDown ? '_' : '-';
        case EKey::kEquals:     return shiftDown ? '+' : '=';
        case EKey::kLBracket:   return shiftDown ? '{' : '[';
        case EKey::kRBracket:   return shiftDown ? '}' : ']';
        case EKey::kSemicolon:  return shiftDown ? ':' : ';';
        case EKey::kApostrophe: return shiftDown ? '"' : '\'';
        case EKey::kGrave:      return shiftDown ? '~' : '`';
        case EKey::kBackslash:  return shiftDown ? '|' : '\\';
        case EKey::kComma:      return shiftDown ? '<' : ',';
        case EKey::kPeriod:     return shiftDown ? '>' : '.';
        case EKey::kSlash:      return shiftDown ? '?' : '/';
        case EKey::kA:          return shiftDown ? 'A' : 'a';
        case EKey::kB:          return shiftDown ? 'B' : 'b';
        case EKey::kC:          return shiftDown ? 'C' : 'c';
        case EKey::kD:          return shiftDown ? 'D' : 'd';
        case EKey::kE:          return shiftDown ? 'E' : 'e';
        case EKey::kF:          return shiftDown ? 'F' : 'f';
        case EKey::kG:          return shiftDown ? 'G' : 'g';
        case EKey::kH:          return shiftDown ? 'H' : 'h';
        case EKey::kI:          return shiftDown ? 'I' : 'i';
        case EKey::kJ:          return shiftDown ? 'J' : 'j';
        case EKey::kK:          return shiftDown ? 'K' : 'k';
        case EKey::kL:          return shiftDown ? 'L' : 'l';
        case EKey::kM:          return shiftDown ? 'M' : 'm';
        case EKey::kN:          return shiftDown ? 'N' : 'n';
        case EKey::kO:          return shiftDown ? 'O' : 'o';
        case EKey::kP:          return shiftDown ? 'P' : 'p';
        case EKey::kQ:          return shiftDown ? 'Q' : 'q';
        case EKey::kR:          return shiftDown ? 'R' : 'r';
        case EKey::kS:          return shiftDown ? 'S' : 's';
        case EKey::kT:          return shiftDown ? 'T' : 't';
        case EKey::kU:          return shiftDown ? 'U' : 'u';
        case EKey::kV:          return shiftDown ? 'V' : 'v';
        case EKey::kW:          return shiftDown ? 'W' : 'w';
        case EKey::kX:          return shiftDown ? 'X' : 'x';
        case EKey::kY:          return shiftDown ? 'Y' : 'y';
        case EKey::kZ:          return shiftDown ? 'Z' : 'z';
        default:                return '\0';
    }
}

void RuntimeInput::ProcessSdlEvent(const SDL_Event& event) {
    switch (event.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const int32_t dik = TranslateSdlScancodeToDik(static_cast<int32_t>(event.key.scancode));
            if (dik != EKey::kNone) {
                InjectKeyEvent(dik, event.type == SDL_EVENT_KEY_DOWN);
            }
            break;
        }
        case SDL_EVENT_MOUSE_MOTION: {
            InjectMouseMove(event.motion.x, event.motion.y, event.motion.xrel, event.motion.yrel);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            const int32_t btn = TranslateSdlMouseButton(event.button.button);
            if (btn >= EMouse::kBase) {
                state_.mouseX = std::clamp(event.button.x, 1.0f, screenWidth_);
                state_.mouseY = std::clamp(event.button.y, 1.0f, screenHeight_);
                InjectMouseButton(btn, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
            }
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            if (event.wheel.y != 0.0f) {
                RuntimeInputEvent ev{};
                ev.type = InputEventType::MouseAxis;
                ev.code = 2; // wheel axis
                ev.value = event.wheel.y;
                ev.mouseX = state_.mouseX;
                ev.mouseY = state_.mouseY;
                PushEvent(ev);
            }
            break;
        }
        default:
            break;
    }
}

void RuntimeInput::InjectKeyEvent(int32_t dikCode, bool pressed) {
    if (dikCode <= 0 || dikCode >= static_cast<int32_t>(state_.keyDown.size())) {
        return;
    }
    state_.keyDown[static_cast<size_t>(dikCode)] = pressed;

    RuntimeInputEvent ev{};
    ev.type = InputEventType::Key;
    ev.code = dikCode;
    ev.pressed = pressed;
    ev.ascii = GetKeyAscii(dikCode, IsShiftDown());
    ev.mouseX = state_.mouseX;
    ev.mouseY = state_.mouseY;
    PushEvent(ev);
}

void RuntimeInput::InjectMouseMove(float x, float y, float dx, float dy) {
    const float clampedX = std::clamp(x, 1.0f, screenWidth_);
    const float clampedY = std::clamp(y, 1.0f, screenHeight_);
    const float deltaX = (dx != 0.0f) ? dx : (clampedX - state_.mouseX);
    const float deltaY = (dy != 0.0f) ? dy : (clampedY - state_.mouseY);

    state_.mouseX = clampedX;
    state_.mouseY = clampedY;

    if (deltaX != 0.0f) {
        RuntimeInputEvent ev{};
        ev.type = InputEventType::MouseAxis;
        ev.code = 0; // X axis
        ev.value = deltaX * mouseSensitivity_;
        ev.mouseX = state_.mouseX;
        ev.mouseY = state_.mouseY;
        PushEvent(ev);
    }
    if (deltaY != 0.0f) {
        RuntimeInputEvent ev{};
        ev.type = InputEventType::MouseAxis;
        ev.code = 1; // Y axis
        ev.value = deltaY * mouseSensitivity_;
        ev.mouseX = state_.mouseX;
        ev.mouseY = state_.mouseY;
        PushEvent(ev);
    }
}

void RuntimeInput::InjectMouseButton(int32_t mouseButtonCode, bool pressed) {
    const int32_t idx = mouseButtonCode - EMouse::kBase;
    if (idx < 0 || idx >= static_cast<int32_t>(state_.mouseButtonDown.size())) {
        return;
    }

    state_.mouseButtonDown[static_cast<size_t>(idx)] = pressed;
    if (pressed) {
        state_.mouseButtonsMask |= (1u << static_cast<uint32_t>(idx));
    } else {
        state_.mouseButtonsMask &= ~(1u << static_cast<uint32_t>(idx));
    }

    RuntimeInputEvent ev{};
    ev.type = InputEventType::MouseButton;
    ev.code = mouseButtonCode;
    ev.pressed = pressed;
    ev.mouseX = state_.mouseX;
    ev.mouseY = state_.mouseY;
    PushEvent(ev);
}

bool RuntimeInput::GetKeyState(int32_t code) const {
    if (code >= EMouse::kBase && code < EMouse::kBase + static_cast<int32_t>(state_.mouseButtonDown.size())) {
        return state_.mouseButtonDown[static_cast<size_t>(code - EMouse::kBase)];
    }
    if (code >= 0 && code < static_cast<int32_t>(state_.keyDown.size())) {
        return state_.keyDown[static_cast<size_t>(code)];
    }
    return false;
}

void RuntimeInput::ClearInputQueue() {
    queue_.clear();
}

void RuntimeInput::RegisterKeyRequest(uint64_t listenerId, InputListenerCallbacks callbacks) {
    UpsertListener(keyListeners_, listenerId, std::move(callbacks));
}

void RuntimeInput::UnregisterKeyRequest(uint64_t listenerId) {
    EraseListener(keyListeners_, listenerId);
}

bool RuntimeInput::IsRegisteredKeyRequest(uint64_t listenerId) const {
    return HasListener(keyListeners_, listenerId);
}

void RuntimeInput::RegisterKeyRequestExclusive(uint64_t listenerId, InputListenerCallbacks callbacks) {
    UpsertListener(exclusiveKeyListeners_, listenerId, std::move(callbacks));
}

void RuntimeInput::UnregisterKeyRequestExclusive(uint64_t listenerId) {
    EraseListener(exclusiveKeyListeners_, listenerId);
}

bool RuntimeInput::IsRegisteredKeyRequestExclusive(uint64_t listenerId) const {
    return HasListener(exclusiveKeyListeners_, listenerId);
}

void RuntimeInput::RegisterMouseButtonRequest(uint64_t listenerId, InputListenerCallbacks callbacks) {
    UpsertListener(mouseButtonListeners_, listenerId, std::move(callbacks));
}

void RuntimeInput::UnregisterMouseButtonRequest(uint64_t listenerId) {
    EraseListener(mouseButtonListeners_, listenerId);
}

bool RuntimeInput::IsRegisteredMouseButtonRequest(uint64_t listenerId) const {
    return HasListener(mouseButtonListeners_, listenerId);
}

void RuntimeInput::RegisterMouseAxisRequest(uint64_t listenerId, InputListenerCallbacks callbacks) {
    UpsertListener(mouseAxisListeners_, listenerId, std::move(callbacks));
}

void RuntimeInput::UnregisterMouseAxisRequest(uint64_t listenerId) {
    EraseListener(mouseAxisListeners_, listenerId);
}

bool RuntimeInput::IsRegisteredMouseAxisRequest(uint64_t listenerId) const {
    return HasListener(mouseAxisListeners_, listenerId);
}

void RuntimeInput::DispatchQueuedEvents() {
    std::vector<RuntimeInputEvent> batch;
    batch.swap(queue_);

    for (const auto& ev : batch) {
        switch (ev.type) {
            case InputEventType::Key: {
                if (!exclusiveKeyListeners_.empty()) {
                    const auto snapshot = exclusiveKeyListeners_;
                    const auto& top = snapshot.back();
                    if (top.callbacks.onInputKey) {
                        top.callbacks.onInputKey(ev.code, ev.pressed, ev.ascii);
                    }
                } else {
                    const auto snapshot = keyListeners_;
                    for (const auto& listener : snapshot) {
                        if (listener.callbacks.onInputKey) {
                            listener.callbacks.onInputKey(ev.code, ev.pressed, ev.ascii);
                        }
                    }
                }
                break;
            }
            case InputEventType::MouseButton: {
                const auto snapshot = mouseButtonListeners_;
                for (const auto& listener : snapshot) {
                    if (listener.callbacks.onInputMouseButton) {
                        listener.callbacks.onInputMouseButton(ev.code, ev.pressed);
                    }
                }
                break;
            }
            case InputEventType::MouseAxis: {
                const auto snapshot = mouseAxisListeners_;
                for (const auto& listener : snapshot) {
                    if (listener.callbacks.onInputMouseAxis) {
                        listener.callbacks.onInputMouseAxis(ev.code, ev.value);
                    }
                }
                break;
            }
        }
    }
}

int32_t RuntimeInput::GetJoysticksCount() const {
    CHROME_STUB("CInput::GetJoysticksCount");
    return 0;
}

void RuntimeInput::PushEvent(const RuntimeInputEvent& ev) {
    if (queue_.size() >= kMaxBufferedEvents) {
        queue_.erase(queue_.begin());
    }
    queue_.push_back(ev);
}

bool RuntimeInput::IsShiftDown() const {
    return state_.keyDown[static_cast<size_t>(EKey::kLShift)] ||
           state_.keyDown[static_cast<size_t>(EKey::kRShift)];
}

} // namespace chrome::input
