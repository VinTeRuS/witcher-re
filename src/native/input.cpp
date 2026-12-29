#include <algorithm>
#include <chrono>
#include <array>
#include <deque>
#include <mutex>
// SDL input -> window messages in the game window's queue (user32.cpp PostWindowMessage), as Windows delivers them:
//   WM_KEYDOWN/WM_KEYUP (wParam = virtual key, lParam = repeat | scan << 16 | extended << 24 | up bits),
//   WM_CHAR for typed text (UTF-16 units),
//   WM_MOUSEMOVE..WM_MOUSEWHEEL (wParam = MK_* button state, lParam = y << 16 | x in client coordinates).
#include <SDL2/SDL.h>
#include <atomic>
#include <vector>

#include "guest.h"

namespace native {
extern SDL_Window* g_sdl_window;  // d3d9.cpp
extern std::atomic<uint64_t> g_frames;    // d3d9.cpp
bool PresentRect(int* x, int* y, int* w, int* h);  // user32.cpp

void ClientSize(int* w, int* h);  // user32.cpp
void PostWindowMessage(uint32_t msg, uint32_t wparam, uint32_t lparam);  // user32.cpp: to the main window

bool TouchMode() {
#ifdef __ANDROID__
    return true;
#else
    static const bool on = SettingInt("touch", 0) != 0;
    return on;
#endif
}

namespace {

constexpr uint32_t kWmKeyDown = 0x100, kWmKeyUp = 0x101, kWmChar = 0x102;
constexpr uint32_t kWmMouseMove = 0x200, kWmLButtonDown = 0x201, kWmLButtonUp = 0x202, kWmRButtonDown = 0x204,
                   kWmRButtonUp = 0x205, kWmMButtonDown = 0x207, kWmMButtonUp = 0x208, kWmMouseWheel = 0x20a;

struct KeyMap {
    SDL_Scancode sdl;
    uint8_t vk;
    uint8_t scan;      // PC/AT set 1
    bool extended;
};

// Scancodes, not keycodes: the game binds physical keys, so a Russian layout still gives WASD.
const KeyMap kKeys[] = {
    {SDL_SCANCODE_ESCAPE, 0x1b, 0x01, false}, {SDL_SCANCODE_1, '1', 0x02, false}, {SDL_SCANCODE_2, '2', 0x03, false},
    {SDL_SCANCODE_3, '3', 0x04, false}, {SDL_SCANCODE_4, '4', 0x05, false}, {SDL_SCANCODE_5, '5', 0x06, false},
    {SDL_SCANCODE_6, '6', 0x07, false}, {SDL_SCANCODE_7, '7', 0x08, false}, {SDL_SCANCODE_8, '8', 0x09, false},
    {SDL_SCANCODE_9, '9', 0x0a, false}, {SDL_SCANCODE_0, '0', 0x0b, false}, {SDL_SCANCODE_MINUS, 0xbd, 0x0c, false},
    {SDL_SCANCODE_EQUALS, 0xbb, 0x0d, false}, {SDL_SCANCODE_BACKSPACE, 0x08, 0x0e, false},
    {SDL_SCANCODE_TAB, 0x09, 0x0f, false}, {SDL_SCANCODE_Q, 'Q', 0x10, false}, {SDL_SCANCODE_W, 'W', 0x11, false},
    {SDL_SCANCODE_E, 'E', 0x12, false}, {SDL_SCANCODE_R, 'R', 0x13, false}, {SDL_SCANCODE_T, 'T', 0x14, false},
    {SDL_SCANCODE_Y, 'Y', 0x15, false}, {SDL_SCANCODE_U, 'U', 0x16, false}, {SDL_SCANCODE_I, 'I', 0x17, false},
    {SDL_SCANCODE_O, 'O', 0x18, false}, {SDL_SCANCODE_P, 'P', 0x19, false},
    {SDL_SCANCODE_LEFTBRACKET, 0xdb, 0x1a, false}, {SDL_SCANCODE_RIGHTBRACKET, 0xdd, 0x1b, false},
    {SDL_SCANCODE_RETURN, 0x0d, 0x1c, false}, {SDL_SCANCODE_LCTRL, 0x11, 0x1d, false},
    {SDL_SCANCODE_A, 'A', 0x1e, false}, {SDL_SCANCODE_S, 'S', 0x1f, false}, {SDL_SCANCODE_D, 'D', 0x20, false},
    {SDL_SCANCODE_F, 'F', 0x21, false}, {SDL_SCANCODE_G, 'G', 0x22, false}, {SDL_SCANCODE_H, 'H', 0x23, false},
    {SDL_SCANCODE_J, 'J', 0x24, false}, {SDL_SCANCODE_K, 'K', 0x25, false}, {SDL_SCANCODE_L, 'L', 0x26, false},
    {SDL_SCANCODE_SEMICOLON, 0xba, 0x27, false}, {SDL_SCANCODE_APOSTROPHE, 0xde, 0x28, false},
    {SDL_SCANCODE_GRAVE, 0xc0, 0x29, false}, {SDL_SCANCODE_LSHIFT, 0x10, 0x2a, false},
    {SDL_SCANCODE_BACKSLASH, 0xdc, 0x2b, false}, {SDL_SCANCODE_Z, 'Z', 0x2c, false},
    {SDL_SCANCODE_X, 'X', 0x2d, false}, {SDL_SCANCODE_C, 'C', 0x2e, false}, {SDL_SCANCODE_V, 'V', 0x2f, false},
    {SDL_SCANCODE_B, 'B', 0x30, false}, {SDL_SCANCODE_N, 'N', 0x31, false}, {SDL_SCANCODE_M, 'M', 0x32, false},
    {SDL_SCANCODE_COMMA, 0xbc, 0x33, false}, {SDL_SCANCODE_PERIOD, 0xbe, 0x34, false},
    {SDL_SCANCODE_SLASH, 0xbf, 0x35, false}, {SDL_SCANCODE_RSHIFT, 0x10, 0x36, false},
    {SDL_SCANCODE_KP_MULTIPLY, 0x6a, 0x37, false}, {SDL_SCANCODE_LALT, 0x12, 0x38, false},
    {SDL_SCANCODE_SPACE, 0x20, 0x39, false}, {SDL_SCANCODE_CAPSLOCK, 0x14, 0x3a, false},
    {SDL_SCANCODE_F1, 0x70, 0x3b, false}, {SDL_SCANCODE_F2, 0x71, 0x3c, false}, {SDL_SCANCODE_F3, 0x72, 0x3d, false},
    {SDL_SCANCODE_F4, 0x73, 0x3e, false}, {SDL_SCANCODE_F5, 0x74, 0x3f, false}, {SDL_SCANCODE_F6, 0x75, 0x40, false},
    {SDL_SCANCODE_F7, 0x76, 0x41, false}, {SDL_SCANCODE_F8, 0x77, 0x42, false}, {SDL_SCANCODE_F9, 0x78, 0x43, false},
    {SDL_SCANCODE_F10, 0x79, 0x44, false}, {SDL_SCANCODE_NUMLOCKCLEAR, 0x90, 0x45, false},
    {SDL_SCANCODE_SCROLLLOCK, 0x91, 0x46, false}, {SDL_SCANCODE_KP_7, 0x67, 0x47, false},
    {SDL_SCANCODE_KP_8, 0x68, 0x48, false}, {SDL_SCANCODE_KP_9, 0x69, 0x49, false},
    {SDL_SCANCODE_KP_MINUS, 0x6d, 0x4a, false}, {SDL_SCANCODE_KP_4, 0x64, 0x4b, false},
    {SDL_SCANCODE_KP_5, 0x65, 0x4c, false}, {SDL_SCANCODE_KP_6, 0x66, 0x4d, false},
    {SDL_SCANCODE_KP_PLUS, 0x6b, 0x4e, false}, {SDL_SCANCODE_KP_1, 0x61, 0x4f, false},
    {SDL_SCANCODE_KP_2, 0x62, 0x50, false}, {SDL_SCANCODE_KP_3, 0x63, 0x51, false},
    {SDL_SCANCODE_KP_0, 0x60, 0x52, false}, {SDL_SCANCODE_KP_PERIOD, 0x6e, 0x53, false},
    {SDL_SCANCODE_F11, 0x7a, 0x57, false}, {SDL_SCANCODE_F12, 0x7b, 0x58, false},
    {SDL_SCANCODE_KP_ENTER, 0x0d, 0x1c, true}, {SDL_SCANCODE_RCTRL, 0x11, 0x1d, true},
    {SDL_SCANCODE_KP_DIVIDE, 0x6f, 0x35, true}, {SDL_SCANCODE_RALT, 0x12, 0x38, true},
    {SDL_SCANCODE_HOME, 0x24, 0x47, true}, {SDL_SCANCODE_UP, 0x26, 0x48, true}, {SDL_SCANCODE_PAGEUP, 0x21, 0x49, true},
    {SDL_SCANCODE_LEFT, 0x25, 0x4b, true}, {SDL_SCANCODE_RIGHT, 0x27, 0x4d, true}, {SDL_SCANCODE_END, 0x23, 0x4f, true},
    {SDL_SCANCODE_DOWN, 0x28, 0x50, true}, {SDL_SCANCODE_PAGEDOWN, 0x22, 0x51, true},
    {SDL_SCANCODE_INSERT, 0x2d, 0x52, true}, {SDL_SCANCODE_DELETE, 0x2e, 0x53, true},
    {SDL_SCANCODE_PAUSE, 0x13, 0x45, false},
};

const KeyMap* FindKey(SDL_Scancode s) {
    for (const KeyMap& k : kKeys) {
        if (k.sdl == s) return &k;
    }
    return nullptr;
}

// Mouse buttons as the game has been told so far (bit 0 left, 1 right, 2 middle). On Android a press waits until the
// cursor has reached the finger, so this can lag behind SDL's state; every way the game reads the buttons uses it.
std::atomic<uint32_t> g_btn_delivered{0};

uint32_t ButtonState() {
    uint32_t b = g_btn_delivered.load();
    uint32_t mk = 0;
    if (b & 1) mk |= 0x01;
    if (b & 2) mk |= 0x02;
    if (b & 4) mk |= 0x10;
    SDL_Keymod mod = SDL_GetModState();
    if (mod & KMOD_SHIFT) mk |= 0x04;
    if (mod & KMOD_CTRL) mk |= 0x08;
    return mk;
}

// Window pixels -> the client coordinates the engine believes in.
uint32_t PackPoint(SDL_Window* w, int x, int y) {
    int ww = 1, wh = 1, cw, ch;
    SDL_GetWindowSize(w, &ww, &wh);
    ClientSize(&cw, &ch);
    int px = 0, py = 0, pw = ww, ph = wh;
    if (PresentRect(&px, &py, &pw, &ph) && pw > 0 && ph > 0) {  // the frame sits in the middle of the window
        x = std::min(std::max(x - px, 0), pw - 1);
        y = std::min(std::max(y - py, 0), ph - 1);
        ww = pw;
        wh = ph;
    }
    uint32_t cx = uint32_t(x * cw / (ww ? ww : 1)) & 0xffff;
    uint32_t cy = uint32_t(y * ch / (wh ? wh : 1)) & 0xffff;
    return cy << 16 | cx;
}

std::atomic<int32_t> g_mouse_dx{0}, g_mouse_dy{0}, g_mouse_dz{0};

// Touch screens (WITCHERRE_TOUCH=1 tests this on a desktop, see "touch" in debug.cpp).
// The cursor the game sees, in client pixels (GetCursorPos / SetCursorPos, user32.cpp). SDL cannot warp a touch
// screen's pointer, and window pixels differ from client pixels below the screen's own resolution.
std::atomic<int32_t> g_cursor_x{0}, g_cursor_y{0};
std::atomic<int64_t> g_recentred_ms{0};  // last SetCursorPos: the game is in mouse look

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void SetCursor(uint32_t packed) {
    g_cursor_x = int16_t(packed & 0xffff);
    g_cursor_y = int16_t(packed >> 16);
}
uint32_t CursorPacked() { return uint32_t(g_cursor_y) << 16 | uint32_t(g_cursor_x & 0xffff); }

// The engine accelerates its cursor with the speed of the mouse, so a touch that jumps across the screen would land
// anywhere: with mouse_step set (Android) a jump is fed in small steps, one per DirectInput read, at a speed with
// constant gain.
int MouseStep() {
#ifdef __ANDROID__
    static const int step = SettingInt("mouse_step", 0);
#else
    static const int step = SettingInt("mouse_step", 0);
#endif
    return step;
}

// Button changes wait, in order, until the cursor has been moved to where the finger is (TakeMouseMotion).
std::mutex g_btn_mutex;
std::deque<std::array<uint32_t, 3>> g_btn_queue;
std::chrono::steady_clock::time_point g_last_press, g_last_motion;
uint64_t g_press_frame = 0, g_motion_frame = 0;

// The game polls the mouse once a frame: at least `ms` and three frames (a slow phone), or 0.5 s when nothing is drawn.
bool Waited(std::chrono::steady_clock::time_point since, uint64_t frame, int ms) {
    auto t = std::chrono::steady_clock::now() - since;
    return t >= std::chrono::milliseconds(ms) && (g_frames.load() - frame >= 3 || t >= std::chrono::milliseconds(500));
}

uint32_t ButtonBit(uint32_t msg) {
    return msg == kWmLButtonDown || msg == kWmLButtonUp ? 1u : msg == kWmRButtonDown || msg == kWmRButtonUp ? 2u
           : msg == kWmMButtonDown || msg == kWmMButtonUp ? 4u : 0u;
}
bool IsRelease(uint32_t msg) { return msg == kWmLButtonUp || msg == kWmRButtonUp || msg == kWmMButtonUp; }

void Deliver(uint32_t msg, uint32_t lparam) {
    uint32_t bit = ButtonBit(msg);
    if (IsRelease(msg)) g_btn_delivered &= ~bit;
    else g_btn_delivered |= bit;
    PostWindowMessage(msg, ButtonState(), lparam);
}

// A finger lands and presses in one instant. Not while a press waits: a drag must not hold it back.
void TouchMoved() {
    std::lock_guard<std::mutex> l(g_btn_mutex);
    if (!g_btn_queue.empty()) return;
    g_last_motion = std::chrono::steady_clock::now();
    g_motion_frame = g_frames.load();
}

void FlushButtons() {
    std::lock_guard<std::mutex> l(g_btn_mutex);
    while (!g_btn_queue.empty()) {
        auto m = g_btn_queue.front();
        // A press and its release in the same instant would never be seen by a game that polls the buttons per frame.
        bool release = IsRelease(m[0]);
        if (release && !Waited(g_last_press, g_press_frame, 120)) break;
        // The game finds what is under the cursor a frame after it moves: a press has to come after that.
        if (!release && !Waited(g_last_motion, g_motion_frame, 70)) break;
        if (!release) g_last_press = std::chrono::steady_clock::now(), g_press_frame = g_frames.load();
        g_btn_queue.pop_front();
        Deliver(m[0], m[2]);
    }
}

void Mouse(uint32_t msg, uint32_t wparam, uint32_t lparam) {
    if (!ButtonBit(msg)) {
        PostWindowMessage(msg, wparam, lparam);
        return;
    }
    if (MouseStep() <= 0 && !TouchMode()) {
        Deliver(msg, lparam);
        return;
    }
    {
        std::lock_guard<std::mutex> l(g_btn_mutex);
        g_btn_queue.push_back({msg, wparam, lparam});
    }
    if (g_mouse_dx.load() == 0 && g_mouse_dy.load() == 0) FlushButtons();
}

// Keys held by InjectKey (test scripts): SDL's own keyboard state only follows real devices.
bool g_injected[SDL_NUM_SCANCODES];


}  // namespace

// ---- state for the DirectInput devices (dinput.cpp) ----
// DirectInput key codes (DIK_*) are set-1 scan codes, with 0x80 for the extended (E0-prefixed) keys.
std::vector<uint8_t> KeyboardDiks() {
    std::vector<uint8_t> out;
    for (const KeyMap& k : kKeys) out.push_back(uint8_t(k.scan | (k.extended ? 0x80 : 0)));
    return out;
}

bool DikDown(uint8_t dik) {
    const Uint8* state = SDL_GetKeyboardState(nullptr);
    for (const KeyMap& k : kKeys) {
        if (uint8_t(k.scan | (k.extended ? 0x80 : 0)) == dik && (state[k.sdl] || g_injected[k.sdl])) return true;
    }
    return false;
}

void TakeMouseMotion(int32_t* dx, int32_t* dy, int32_t* dz) {
    int step = MouseStep();
    if (step > 0) {
        int32_t px = g_mouse_dx.load(), py = g_mouse_dy.load();
        *dx = std::max(-step, std::min(step, px));
        *dy = std::max(-step, std::min(step, py));
        g_mouse_dx -= *dx;
        g_mouse_dy -= *dy;
        if (*dx || *dy) g_last_motion = std::chrono::steady_clock::now();
    } else {
        *dx = g_mouse_dx.exchange(0);
        *dy = g_mouse_dy.exchange(0);
    }
    *dz = g_mouse_dz.exchange(0);
    if (g_mouse_dx.load() == 0 && g_mouse_dy.load() == 0) FlushButtons();
}

// MapVirtualKey over the key table: MAPVK_VK_TO_VSC 0, VSC_TO_VK 1, VK_TO_CHAR 2, VSC_TO_VK_EX 3.
uint32_t MapVirtualKeyHost(uint32_t code, uint32_t type) {
    for (const KeyMap& k : kKeys) {
        if ((type == 1 || type == 3) && !k.extended && k.scan == code) return k.vk;
        if (type == 0 && k.vk == code) return k.scan;
        if (type == 2 && k.vk == code) {
            if ((code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z') || code == ' ') return code;
            return 0;
        }
    }
    return 0;
}

// Debug console: moves the engine's cursor to client coordinates through the same path as a touch, then clicks.
void DebugMouse(int x, int y, bool click) {
    static int cx = -1, cy = -1;
    if (cx < 0) {  // first use: run into the top left corner to learn where the cursor is
        g_mouse_dx -= 4000;
        g_mouse_dy -= 4000;
        cx = cy = 0;
    }
    g_mouse_dx += x - cx;
    g_mouse_dy += y - cy;
    cx = x;
    cy = y;
    HoldCursor(x, y);  // the Witcher's mouselook reads the cursor, not DirectInput
    uint32_t lp = uint32_t(y) << 16 | uint32_t(x & 0xffff);
    if (click) {
        Mouse(kWmLButtonDown, 1, lp);
        Mouse(kWmLButtonUp, 0, lp);
    }
}

// Windows virtual key held down (GetKeyState & co., user32.cpp): mouse buttons, the generic modifiers and every key
// of the table above.
bool VkDown(uint32_t vk) {
    uint32_t b = g_btn_delivered.load();
    if (vk == 0x01) return b & 1;
    if (vk == 0x02) return b & 2;
    if (vk == 0x04) return b & 4;
    const Uint8* state = SDL_GetKeyboardState(nullptr);
    auto held = [&](SDL_Scancode s) { return state[s] || g_injected[s]; };
    switch (vk) {
        case 0xa0: return held(SDL_SCANCODE_LSHIFT);
        case 0xa1: return held(SDL_SCANCODE_RSHIFT);
        case 0xa2: return held(SDL_SCANCODE_LCTRL);
        case 0xa3: return held(SDL_SCANCODE_RCTRL);
        case 0xa4: return held(SDL_SCANCODE_LALT);
        case 0xa5: return held(SDL_SCANCODE_RALT);
        default: break;
    }
    for (const KeyMap& k : kKeys) {
        if (k.vk == vk && held(k.sdl)) return true;
    }
    return false;
}

// Bit i: DirectInput mouse button i (0 left, 1 right, 2 middle, 3/4 extra).
uint32_t MouseButtonMask() {
    uint32_t b = SDL_GetMouseState(nullptr, nullptr);
    return g_btn_delivered.load() | (b & SDL_BUTTON_X1MASK ? 8u : 0u) | (b & SDL_BUTTON_X2MASK ? 16u : 0u);
}

// Windows sends WM_MOUSEMOVE as soon as the window is under the cursor.
void InitInput() {
    int cw, ch;
    ClientSize(&cw, &ch);
    Mouse(kWmMouseMove, 0, uint32_t(ch / 2) << 16 | uint32_t(cw / 2));
}

void ForwardInput(const SDL_Event& e) {
    SDL_Window* w = SDL_GetWindowFromID(e.type == SDL_KEYDOWN || e.type == SDL_KEYUP ? e.key.windowID
                                        : e.type == SDL_MOUSEMOTION                  ? e.motion.windowID
                                        : e.type == SDL_MOUSEWHEEL                   ? e.wheel.windowID
                                                                                     : e.button.windowID);
    switch (e.type) {
        case SDL_KEYDOWN:
        case SDL_KEYUP: {
            const KeyMap* k = FindKey(e.key.keysym.scancode);
            if (!k) return;
            bool up = e.type == SDL_KEYUP;
            uint32_t lparam = 1u | uint32_t(k->scan) << 16 | (k->extended ? 1u << 24 : 0u);
            if (up) lparam |= 3u << 30;            // previous state down, transition up
            else if (e.key.repeat) lparam |= 1u << 30;
            PostWindowMessage(up ? kWmKeyUp : kWmKeyDown, k->vk, lparam);
            // Keys that type a control character (TranslateMessage would make WM_CHAR from them).
            if (!up && (k->vk == 0x08 || k->vk == 0x09 || k->vk == 0x0d || k->vk == 0x1b))
                PostWindowMessage(kWmChar, k->vk, lparam);
            break;
        }
        case SDL_TEXTINPUT: {
            // UTF-8 -> UTF-16 code units, one WM_CHAR each.
            const unsigned char* t = reinterpret_cast<const unsigned char*>(e.text.text);
            while (*t) {
                uint32_t cp = *t++;
                int extra = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : cp >= 0xc0 ? 1 : 0;
                cp &= extra == 3 ? 0x07 : extra == 2 ? 0x0f : extra == 1 ? 0x1f : 0x7f;
                for (; extra && (*t & 0xc0) == 0x80; --extra) cp = cp << 6 | (*t++ & 0x3f);
                if (cp >= 0x10000) {
                    cp -= 0x10000;
                    PostWindowMessage(kWmChar, 0xd800 + (cp >> 10), 1);
                    PostWindowMessage(kWmChar, 0xdc00 + (cp & 0x3ff), 1);
                } else {
                    PostWindowMessage(kWmChar, cp, 1);
                }
            }
            break;
        }
        case SDL_MOUSEMOTION:
            // A touch places the cursor; it is not mouse movement (camera drags come through TouchDrag).
            if (TouchMode()) {
                if (w) {
                    uint32_t p = PackPoint(w, e.motion.x, e.motion.y);
                    SetCursor(p);
                    TouchMoved();
                    Mouse(kWmMouseMove, ButtonState(), p);
                }
                break;
            }
            MouseMoved();
            {   // The engine's cursor follows DirectInput deltas, not window messages, and moves by a fixed fraction of
                // them (about 0.4 client pixels per delta pixel at 1200x540): feed deltas in client pixels, divided
                // by that gain, so the cursor lands where the finger is (setting mouse_gain, 0 = raw deltas).
                static const double gain = SettingInt("mouse_gain_pct", 0) / 100.0;
                static double rx = 0, ry = 0;
                int ww = 1, wh = 1, cw = 1, ch = 1;
                if (w) SDL_GetWindowSize(w, &ww, &wh);
                ClientSize(&cw, &ch);
                double sx = gain > 0 && ww > 0 ? double(cw) / ww / gain : 1.0, sy = gain > 0 && wh > 0 ? double(ch) / wh / gain : 1.0;
                rx += e.motion.xrel * sx;
                ry += e.motion.yrel * sy;
                int ix = int(rx), iy = int(ry);
                rx -= ix;
                ry -= iy;
                g_mouse_dx += ix;
                g_mouse_dy += iy;
            }
            if (w) Mouse(kWmMouseMove, ButtonState(), PackPoint(w, e.motion.x, e.motion.y));
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: {
            bool down = e.type == SDL_MOUSEBUTTONDOWN;
            uint32_t msg = e.button.button == SDL_BUTTON_LEFT    ? (down ? kWmLButtonDown : kWmLButtonUp)
                           : e.button.button == SDL_BUTTON_RIGHT ? (down ? kWmRButtonDown : kWmRButtonUp)
                           : e.button.button == SDL_BUTTON_MIDDLE ? (down ? kWmMButtonDown : kWmMButtonUp)
                                                                  : 0;
            // touch: a button keeps the cursor where it is (TouchDrag may have moved it since SDL's last position)
            if (msg && TouchMode()) Mouse(msg, ButtonState(), CursorPacked());
            else if (msg && w) Mouse(msg, ButtonState(), PackPoint(w, e.button.x, e.button.y));
            break;
        }
        case SDL_MOUSEWHEEL: {
            int x = 0, y = 0;
            SDL_GetMouseState(&x, &y);
            uint32_t delta = uint32_t(int16_t(e.wheel.y * 120)) & 0xffff;
            g_mouse_dz += e.wheel.y * 120;
            if (w) Mouse(kWmMouseWheel, delta << 16 | ButtonState(), PackPoint(w, x, y));
            break;
        }
        default:
            break;
    }
}

// Presses or releases a key as if it came from the keyboard: window message and DirectInput state.
void InjectKey(SDL_Scancode sc, bool down) {
    g_injected[sc] = down;
    SDL_Event e{};
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.keysym.scancode = sc;
    ForwardInput(e);
}

bool GameCursorPos(int* x, int* y) {
    if (!TouchMode()) return false;
    *x = g_cursor_x;
    *y = g_cursor_y;
    return true;
}
bool SetGameCursorPos(int x, int y) {
    if (!TouchMode()) return false;
    g_cursor_x = x;
    g_cursor_y = y;
    g_recentred_ms = NowMs();
    return true;
}

// ---- the touch overlay (TouchControls.java) ----
// A camera drag, in client-pixel units: relative mouse movement for DirectInput and for the cursor position.
void TouchDrag(int dx, int dy) {
    int cw = 1, ch = 1;
    ClientSize(&cw, &ch);
    g_cursor_x = std::max(0, std::min(cw - 1, g_cursor_x + dx));
    g_cursor_y = std::max(0, std::min(ch - 1, g_cursor_y + dy));
    g_mouse_dx += dx;
    g_mouse_dy += dy;
    PostWindowMessage(kWmMouseMove, ButtonState(), CursorPacked());
}
// Mouse look: the game keeps putting the cursor back. Otherwise it shows a cursor (menus, inventory, dialogue).
bool TouchLook() { return NowMs() - g_recentred_ms < 300; }
// 1 left, 2 right, where the cursor is.
void TouchButton(int button, bool down) {
    Mouse(button == 2 ? (down ? kWmRButtonDown : kWmRButtonUp) : (down ? kWmLButtonDown : kWmLButtonUp), 0, CursorPacked());
}
// Places the cursor at window pixels without pressing anything.
void TouchPoint(int x, int y) {
    SetCursor(PackPoint(g_sdl_window, x, y));
    TouchMoved();
    PostWindowMessage(kWmMouseMove, ButtonState(), CursorPacked());
}
// What the game's cursor says about the screen centre: 0 nothing to fight, 1 an enemy (one of its combat cursors), 2 the
// "continued" one (flaming sword): an attack now continues the combo, so it follows the game's difficulty setting. The
// port shows no cursor in mouse look, so the overlay draws it. 3: a blow of a sequence runs (cursor "inseq", +0x12c).
// Read only; updated on the game's thread.
// CClientExoApp = **0xee47c0; its internal (+0x10) holds CGuiInGame (+0x80) and the cursor owner (+0x9c).
// CGuiInGame+0x120..0x134 are the combat cursor ids the scripts chose, +0x124 "continued"; owner+0x1d8 is the id on
// screen (witcher.exe 0x41abb0).
std::atomic<int> g_aim{0};
static int ReadAim() {
    uint32_t a = R32(0x00ee47c0);
    uint32_t app = a ? R32(a) : 0;
    uint32_t in = app ? R32(app + 0x10) : 0;
    uint32_t gui = in ? R32(in + 0x80) : 0, cur = in ? R32(in + 0x9c) : 0;
    uint32_t on = gui && cur ? R32(cur + 0x1d8) : 0;
    if (!on) return 0;
    if (on == R32(gui + 0x124)) return 2;
    if (on == R32(gui + 0x12c)) return 3;
    for (uint32_t off = 0x120; off <= 0x134; off += 4)
        if (on == R32(gui + off)) return 1;
    return 0;
}
int TouchAim() { return g_aim; }
// The engine keeps the player's creature it looked up last (0x409610: id 0xc280bc, object 0xc50eac); 0 while there is
// no telling.
static uint32_t PlayerCreature() {
    uint32_t a = R32(0x00ee47c0);
    uint32_t app = a ? R32(a) : 0;
    uint32_t in = app ? R32(app + 0x10) : 0;
    return in && R32(in + 0x50) == R32(0x00c280bc) ? R32(0x00c50eac) : 0;
}
// How many signs Geralt knows, -1 unknown: +0xb8 is the creature's CNWCreatureProxy, +0x13c there what Lua's
// GetNumberKnownSpells returns.
std::atomic<int> g_signs{-1};
static int ReadSigns() {
    uint32_t creature = PlayerCreature();
    uint32_t proxy = creature ? R32(creature + 0xb8) : 0;
    return proxy && R32(proxy) == 0x00bbf448 ? int(R32(proxy + 0x13c) & 0xffff) : -1;
}
// Whether a potion is in any of the three quick slots, -1 unknown: item ids by inventory slot from +0x1f4 (what Lua's
// GetEquippedItem reads, 0x4a3c40), 0x7f000000 none; CINVENTORY_SLOT_ELIXIR1..3 are bits 21..23.
std::atomic<int> g_belt{-1};
static int ReadBelt() {
    uint32_t creature = PlayerCreature();
    if (!creature) return -1;
    for (int slot = 21; slot <= 23; ++slot)
        if (R32(creature + 0x1f4 + 4 * slot) != 0x7f000000) return 1;
    return 0;
}
int TouchSigns() { return g_signs; }
int TouchBelt() { return g_belt; }

// ---- aim help ----
// The game acts on what is exactly under the screen centre, a mouse's precision. Its world pick (0x41f120: this =
// internal, out object, out point[3], out number, flag; returns 2 for an object) reads the point from internal+0x29c /
// +0x2a0. When the centre has no object, the wrapper asks the same pick about points around it and hands over a creature
// found there. Walls stay walls, since it is the game's own pick. A creature that gets no combat cursor from the game
// (a friend, a corpse) is let go and skipped for a while. Game's main thread only, but for the switch.
std::atomic<bool> g_aim_help{false};
std::atomic<uint64_t> g_aim_calls{0}, g_aim_ns{0};  // extra picks: debug console, "touch cost"
static struct {
    int at = -1, next = 0, frames = 0;  // offset in use, next one to try, frames it has been held
    uint32_t id = 0;
    struct { uint32_t id; uint64_t until; } skip[8] = {};
    int skip_next = 0;
} g_help;
static const struct { float x, y; } kAround[] = {  // screen heights; nearest first
    {-0.05f, 0}, {0.05f, 0}, {0, 0.06f}, {0, -0.06f}, {-0.1f, 0}, {0.1f, 0}, {-0.06f, 0.07f}, {0.06f, 0.07f},
    {-0.15f, 0}, {0.15f, 0}, {-0.12f, 0.08f}, {0.12f, 0.08f}};
static constexpr int kAroundCount = int(sizeof(kAround) / sizeof(kAround[0]));
static constexpr uint8_t kCreature = 5;  // the client object's type, +8

static bool AimHelpOn() { return g_aim_help && TouchMode() && TouchLook(); }
bool AimHeld() { return g_help.at >= 0 && AimHelpOn(); }

template <class Pick>
void AimAround(Ctx* c, Pick pick) {
    const Ctx in = *c;
    const uint32_t self = in.ecx, obj = R32(in.esp + 4), point = R32(in.esp + 8), number = R32(in.esp + 12);
    pick(c);
    if (!AimHelpOn() || c->eax == 2) {
        g_help.at = -1;
        return;
    }
    const uint64_t now = NowMs();
    if (g_help.at >= 0 && ++g_help.frames > 8 && ReadAim() == 0) {  // held long enough for the game to choose a cursor
        g_help.skip[g_help.skip_next++ % 8] = {g_help.id, now + 10000};
        g_help.at = -1;
    }
    const Ctx centre = *c;
    uint32_t kept[5];  // the game leaves out what it does not need (a null pointer), as the pick itself allows
    const uint32_t out[5] = {obj, point, point ? point + 4 : 0, point ? point + 8 : 0, number};
    for (int i = 0; i < 5; ++i) kept[i] = out[i] ? R32(out[i]) : 0;
    const uint32_t x = R32(self + 0x29c), y = R32(self + 0x2a0);
    int cw = 1, ch = 1;
    ClientSize(&cw, &ch);
    int held = g_help.at;
    g_help.at = -1;
    // One pick costs about 0.16 ms on a PC: two a frame in a fight, one in three frames otherwise.
    static uint64_t fight_until = 0;
    static uint32_t frame = 0;
    if (g_aim) fight_until = now + 6000;
    const int picks = held >= 0 || now < fight_until ? 2 : ++frame % 3 == 0;
    for (int i = 0; i < picks; ++i) {
        const int k = held >= 0 ? held : g_help.next++ % kAroundCount;
        held = -1;
        W32(self + 0x29c, uint32_t(int(x) + int(kAround[k].x * ch)));
        W32(self + 0x2a0, uint32_t(int(y) + int(kAround[k].y * ch)));
        *c = in;
        const auto t = std::chrono::steady_clock::now();
        pick(c);
        g_aim_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t).count());
        ++g_aim_calls;
        const uint32_t found = c->eax == 2 && obj ? R32(obj) : 0;
        if (!found || R8(found + 8) != kCreature) continue;
        const uint32_t id = R32(found + 4);
        bool skip = false;
        for (const auto& s : g_help.skip) skip |= s.id == id && s.until > now;
        if (skip) continue;
        if (id != g_help.id || !g_help.frames) g_help.frames = 0;
        g_help.id = id;
        g_help.at = k;
        break;
    }
    W32(self + 0x29c, x);
    W32(self + 0x2a0, y);
    if (g_help.at >= 0) return;
    g_help.frames = 0;
    *c = centre;
    for (int i = 0; i < 5; ++i)
        if (out[i]) W32(out[i], kept[i]);
}
bool PlayerPaused();  // d3d9.cpp
std::atomic<int> g_text_request{-1};
// The d-pad in menus (guinav.cpp) works in the GUI's pixels, y from the bottom; Java in the window's.
static bool GuiSize(int* gw, int* gh) {
    const uint32_t man = R32(0x00ee47b4);
    *gw = man ? int(R32(man + 0xa0)) : 0;
    *gh = man ? int(R32(man + 0xa4)) : 0;
    return *gw > 0 && *gh > 0;
}
void TouchNav(int x, int y, int dir) {
    int gw, gh, cw = 1, ch = 1;
    ClientSize(&cw, &ch);
    if (!g_sdl_window || !GuiSize(&gw, &gh)) return GuiNavRequest(0, 0, dir);  // answered "step" by the pump
    const uint32_t p = PackPoint(g_sdl_window, x, y);
    GuiNavRequest(int(p & 0xffff) * gw / cw, gh - 1 - int(p >> 16) * gh / ch, dir);
}
// -1 searching, -2 stay on this item, -3 nothing: step; else y << 16 | x in the window.
int TouchNavResult() {
    const int64_t a = GuiNavAnswer();
    int gw, gh, cw = 1, ch = 1;
    if (a < 0) return int(a);
    ClientSize(&cw, &ch);
    if (!g_sdl_window || !GuiSize(&gw, &gh)) return int(kNavStep);
    int px = 0, py = 0, pw = 1, ph = 1;
    SDL_GetWindowSize(g_sdl_window, &pw, &ph);
    int rx, ry, rw, rh;
    if (PresentRect(&rx, &ry, &rw, &rh) && rw > 0 && rh > 0) px = rx, py = ry, pw = rw, ph = rh;
    const int cx = int(a & 0xffff) * cw / gw, cy = (gh - 1 - int(a >> 16)) * ch / gh;
    // the middle of the client pixel: PackPoint rounds down
    return (py + (cy * 2 + 1) * ph / (ch * 2)) << 16 | (px + (cx * 2 + 1) * pw / (cw * 2));
}
// Once per event pump. Soft keyboard: SDL's text input calls have to come from the event thread.
void PumpTouch() {
    if (TouchMode()) {
        FlushButtons();  // presses that wait for the cursor
        g_aim = ReadAim();
        if (TouchLook()) {  // in the world, not while a level loads
            g_signs = ReadSigns();
            g_belt = ReadBelt();
        }
    }
    GuiNavPump(TouchMode() && !TouchLook());
    int r = g_text_request.exchange(-1);
    if (r == 1) SDL_StartTextInput();
    else if (r == 0) SDL_StopTextInput();
}

}  // namespace native

extern "C" void __real_f_0041f120(Ctx* c);
extern "C" void __wrap_f_0041f120(Ctx* c) { native::AimAround(c, __real_f_0041f120); }
// "The object with the name label": while one is shown, 0x421400 asks another pick, for the centre only. Not while the
// help holds a creature off the centre.
extern "C" void __real_f_0044e0d0(Ctx* c);
extern "C" void __wrap_f_0044e0d0(Ctx* c) {
    const bool ours = R32(c->esp) == 0x00421408 && native::AimHeld();
    __real_f_0044e0d0(c);
    if (ours) c->eax = 0;
}

#ifdef __ANDROID__
#include <jni.h>
#define TOUCH(ret, name) extern "C" JNIEXPORT ret JNICALL Java_com_witcherre_game_TouchControls_##name
TOUCH(void, nativeCameraDrag)(JNIEnv*, jclass, jint dx, jint dy) { native::TouchDrag(dx, dy); }
TOUCH(jboolean, nativePaused)(JNIEnv*, jclass) { return native::PlayerPaused(); }
TOUCH(jboolean, nativeMouseLook)(JNIEnv*, jclass) { return native::TouchLook(); }
TOUCH(jint, nativeSigns)(JNIEnv*, jclass) { return native::TouchSigns(); }
TOUCH(jint, nativeBelt)(JNIEnv*, jclass) { return native::TouchBelt(); }
TOUCH(jint, nativeAim)(JNIEnv*, jclass) { return native::TouchAim(); }
TOUCH(void, nativeAimHelp)(JNIEnv*, jclass, jboolean on) { native::g_aim_help = on; }
TOUCH(void, nativeMouse)(JNIEnv*, jclass, jint button, jboolean down) { native::TouchButton(button, down); }
TOUCH(void, nativePoint)(JNIEnv*, jclass, jint x, jint y) { native::TouchPoint(x, y); }
TOUCH(void, nativeNav)(JNIEnv*, jclass, jint x, jint y, jint dir) { native::TouchNav(x, y, dir); }
TOUCH(jint, nativeNavResult)(JNIEnv*, jclass) { return native::TouchNavResult(); }
TOUCH(void, nativeTextInput)(JNIEnv*, jclass, jboolean on) { native::g_text_request = on ? 1 : 0; }
#endif
