#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

union SDL_Event;

namespace chrome::input {

// DirectInput8 keyboard scan codes matching JavaChromeEngine\Enums\EKey.java
namespace EKey {
inline constexpr int32_t kNone = 0x00;
inline constexpr int32_t kEscape = 0x01;
inline constexpr int32_t k1 = 0x02;
inline constexpr int32_t k2 = 0x03;
inline constexpr int32_t k3 = 0x04;
inline constexpr int32_t k4 = 0x05;
inline constexpr int32_t k5 = 0x06;
inline constexpr int32_t k6 = 0x07;
inline constexpr int32_t k7 = 0x08;
inline constexpr int32_t k8 = 0x09;
inline constexpr int32_t k9 = 0x0A;
inline constexpr int32_t k0 = 0x0B;
inline constexpr int32_t kMinus = 0x0C;
inline constexpr int32_t kEquals = 0x0D;
inline constexpr int32_t kBack = 0x0E;
inline constexpr int32_t kTab = 0x0F;
inline constexpr int32_t kQ = 0x10;
inline constexpr int32_t kW = 0x11;
inline constexpr int32_t kE = 0x12;
inline constexpr int32_t kR = 0x13;
inline constexpr int32_t kT = 0x14;
inline constexpr int32_t kY = 0x15;
inline constexpr int32_t kU = 0x16;
inline constexpr int32_t kI = 0x17;
inline constexpr int32_t kO = 0x18;
inline constexpr int32_t kP = 0x19;
inline constexpr int32_t kLBracket = 0x1A;
inline constexpr int32_t kRBracket = 0x1B;
inline constexpr int32_t kReturn = 0x1C;
inline constexpr int32_t kLControl = 0x1D;
inline constexpr int32_t kA = 0x1E;
inline constexpr int32_t kS = 0x1F;
inline constexpr int32_t kD = 0x20;
inline constexpr int32_t kF = 0x21;
inline constexpr int32_t kG = 0x22;
inline constexpr int32_t kH = 0x23;
inline constexpr int32_t kJ = 0x24;
inline constexpr int32_t kK = 0x25;
inline constexpr int32_t kL = 0x26;
inline constexpr int32_t kSemicolon = 0x27;
inline constexpr int32_t kApostrophe = 0x28;
inline constexpr int32_t kGrave = 0x29;
inline constexpr int32_t kLShift = 0x2A;
inline constexpr int32_t kBackslash = 0x2B;
inline constexpr int32_t kZ = 0x2C;
inline constexpr int32_t kX = 0x2D;
inline constexpr int32_t kC = 0x2E;
inline constexpr int32_t kV = 0x2F;
inline constexpr int32_t kB = 0x30;
inline constexpr int32_t kN = 0x31;
inline constexpr int32_t kM = 0x32;
inline constexpr int32_t kComma = 0x33;
inline constexpr int32_t kPeriod = 0x34;
inline constexpr int32_t kSlash = 0x35;
inline constexpr int32_t kRShift = 0x36;
inline constexpr int32_t kMultiply = 0x37;
inline constexpr int32_t kLMenu = 0x38;
inline constexpr int32_t kSpace = 0x39;
inline constexpr int32_t kCapital = 0x3A;
inline constexpr int32_t kF1 = 0x3B;
inline constexpr int32_t kF2 = 0x3C;
inline constexpr int32_t kF3 = 0x3D;
inline constexpr int32_t kF4 = 0x3E;
inline constexpr int32_t kF5 = 0x3F;
inline constexpr int32_t kF6 = 0x40;
inline constexpr int32_t kF7 = 0x41;
inline constexpr int32_t kF8 = 0x42;
inline constexpr int32_t kF9 = 0x43;
inline constexpr int32_t kF10 = 0x44;
inline constexpr int32_t kNumLock = 0x45;
inline constexpr int32_t kScroll = 0x46;
inline constexpr int32_t kNumpad7 = 0x47;
inline constexpr int32_t kNumpad8 = 0x48;
inline constexpr int32_t kNumpad9 = 0x49;
inline constexpr int32_t kSubtract = 0x4A;
inline constexpr int32_t kNumpad4 = 0x4B;
inline constexpr int32_t kNumpad5 = 0x4C;
inline constexpr int32_t kNumpad6 = 0x4D;
inline constexpr int32_t kAdd = 0x4E;
inline constexpr int32_t kNumpad1 = 0x4F;
inline constexpr int32_t kNumpad2 = 0x50;
inline constexpr int32_t kNumpad3 = 0x51;
inline constexpr int32_t kNumpad0 = 0x52;
inline constexpr int32_t kDecimal = 0x53;
inline constexpr int32_t kF11 = 0x57;
inline constexpr int32_t kF12 = 0x58;
inline constexpr int32_t kNumpadEnter = 0x9C;
inline constexpr int32_t kRControl = 0x9D;
inline constexpr int32_t kDivide = 0xB5;
inline constexpr int32_t kRMenu = 0xB8;
inline constexpr int32_t kPause = 0xC5;
inline constexpr int32_t kHome = 0xC7;
inline constexpr int32_t kUp = 0xC8;
inline constexpr int32_t kPrior = 0xC9;
inline constexpr int32_t kLeft = 0xCB;
inline constexpr int32_t kRight = 0xCD;
inline constexpr int32_t kEnd = 0xCF;
inline constexpr int32_t kDown = 0xD0;
inline constexpr int32_t kNext = 0xD1;
inline constexpr int32_t kInsert = 0xD2;
inline constexpr int32_t kDelete = 0xD3;
} // namespace EKey

// Mouse button codes matching JavaChromeEngine\Enums\EMouse.java
namespace EMouse {
inline constexpr int32_t kBase = 0xF000;
inline constexpr int32_t kButton1 = 0xF000; // Left mouse button
inline constexpr int32_t kButton2 = 0xF001; // Right mouse button
inline constexpr int32_t kButton3 = 0xF002; // Middle mouse button
inline constexpr int32_t kButton4 = 0xF003;
inline constexpr int32_t kButton5 = 0xF004;
inline constexpr int32_t kButton6 = 0xF005;
inline constexpr int32_t kButton7 = 0xF006;
inline constexpr int32_t kButton8 = 0xF007;
} // namespace EMouse

enum class InputEventType : uint8_t {
    Key = 0,
    MouseButton = 1,
    MouseAxis = 2,
};

struct RuntimeInputEvent {
    InputEventType type = InputEventType::Key;
    int32_t code = 0;       // DIK key code, EMouse button code, or axis index (0=X, 1=Y, 2=Wheel)
    bool pressed = false;
    char ascii = '\0';
    float value = 0.0f;     // delta for mouse axis
    float mouseX = 0.0f;
    float mouseY = 0.0f;
};

struct RuntimeInputState {
    float mouseX = 0.0f;
    float mouseY = 0.0f;
    uint32_t mouseButtonsMask = 0;
    std::array<bool, 256> keyDown{};        // indexed by DIK code (EKey)
    std::array<bool, 8> mouseButtonDown{};  // 0=LMB, 1=RMB, 2=MMB
};

struct InputListenerCallbacks {
    std::function<void(int32_t dikKey, bool pressed, char ascii)> onInputKey;
    std::function<void(int32_t mouseButtonCode, bool pressed)> onInputMouseButton;
    std::function<void(int32_t axis, float delta)> onInputMouseAxis;
};

// x86 counterpart: CInput (DirectInput8 -> SDL3)
class RuntimeInput {
public:
    static constexpr size_t kMaxBufferedEvents = 256;

    RuntimeInput() = default;

    void SetScreenBounds(float width, float height);
    void SetMouseSensitivity(float sensitivity) { mouseSensitivity_ = sensitivity; }
    float MouseSensitivity() const { return mouseSensitivity_; }

    // SDL3 -> Chrome DIK / EMouse translation
    static int32_t TranslateSdlScancodeToDik(int32_t sdlScancode);
    static int32_t TranslateSdlMouseButton(uint8_t sdlButton);
    static char GetKeyAscii(int32_t dikCode, bool shiftDown = false);

    // Event ingestion (from SDL3 or synthetic CLI tests)
    void ProcessSdlEvent(const SDL_Event& event);
    void InjectKeyEvent(int32_t dikCode, bool pressed);
    void InjectMouseMove(float x, float y, float dx = 0.0f, float dy = 0.0f);
    void InjectMouseButton(int32_t mouseButtonCode, bool pressed);

    // State queries (GameObject.GetKeyState / ClearInputQueue)
    bool GetKeyState(int32_t code) const;
    void ClearInputQueue();
    const RuntimeInputState& State() const { return state_; }
    const std::vector<RuntimeInputEvent>& PendingEvents() const { return queue_; }

    // Subscription API matching GameObject.Register*Request / Unregister*Request
    void RegisterKeyRequest(uint64_t listenerId, InputListenerCallbacks callbacks);
    void UnregisterKeyRequest(uint64_t listenerId);
    bool IsRegisteredKeyRequest(uint64_t listenerId) const;

    void RegisterKeyRequestExclusive(uint64_t listenerId, InputListenerCallbacks callbacks);
    void UnregisterKeyRequestExclusive(uint64_t listenerId);
    bool IsRegisteredKeyRequestExclusive(uint64_t listenerId) const;

    void RegisterMouseButtonRequest(uint64_t listenerId, InputListenerCallbacks callbacks);
    void UnregisterMouseButtonRequest(uint64_t listenerId);
    bool IsRegisteredMouseButtonRequest(uint64_t listenerId) const;

    void RegisterMouseAxisRequest(uint64_t listenerId, InputListenerCallbacks callbacks);
    void UnregisterMouseAxisRequest(uint64_t listenerId);
    bool IsRegisteredMouseAxisRequest(uint64_t listenerId) const;

    // Dispatches queued events to registered listeners and clears the queue
    void DispatchQueuedEvents();

    // Stubbed joystick API (M4: returns 0)
    int32_t GetJoysticksCount() const;

private:
    struct RegisteredListener {
        uint64_t id = 0;
        InputListenerCallbacks callbacks;
    };

    void PushEvent(const RuntimeInputEvent& ev);
    bool IsShiftDown() const;

    RuntimeInputState state_{};
    float screenWidth_ = 1024.0f;
    float screenHeight_ = 768.0f;
    float mouseSensitivity_ = 1.0f;
    std::vector<RuntimeInputEvent> queue_;

    std::vector<RegisteredListener> keyListeners_;
    std::vector<RegisteredListener> exclusiveKeyListeners_;
    std::vector<RegisteredListener> mouseButtonListeners_;
    std::vector<RegisteredListener> mouseAxisListeners_;
};

} // namespace chrome::input
