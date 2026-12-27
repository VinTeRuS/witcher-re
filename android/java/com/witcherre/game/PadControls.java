package com.witcherre.game;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.hardware.input.InputManager;
import android.os.SystemClock;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

/**
 * A gamepad for a game that reads only keyboard and mouse: its buttons press the overlay's own buttons, the left stick is
 * the touch stick, the right one turns the camera. While the game shows a cursor, a stick moves it and we draw it (the
 * game's own is a system cursor, which the port does not show); the d-pad jumps to the next thing to click.
 */
final class PadControls implements InputManager.InputDeviceListener, Runnable {
    // Physical controls, one bit each: the same bit from a key and from an axis is one press.
    private static final int A = 1, B = 1 << 1, X = 1 << 2, Y = 1 << 3, LB = 1 << 4, RB = 1 << 5, LT = 1 << 6,
            RT = 1 << 7, START = 1 << 8, SELECT = 1 << 9, L3 = 1 << 10, R3 = 1 << 11, UP = 1 << 12, DOWN = 1 << 13,
            LEFT = 1 << 14, RIGHT = 1 << 15;
    private static final int DPAD = UP | DOWN | LEFT | RIGHT;
    // World view: what each bit does, in bit order. Below STEEL an overlay button (index in TouchControls.buttons), from
    // STEEL a key that no button has, PANELS the wheel of panels and the quick save.
    private static final int STEEL = 17, SILVER = 18, STRONG = 19, FAST = 20, TURN = 21, PANELS = 22;
    private static final int[] TAPS = {KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_E, KeyEvent.KEYCODE_Z, KeyEvent.KEYCODE_X,
            KeyEvent.KEYCODE_F};  // F: the game's quick turn
    private static final int[] WORLD = {0, 4, FAST, STRONG, 2, 5, 1, 0, 6, PANELS, 16, TURN, 7, 3, STEEL, SILVER};
    // Cursor view: what is held. 1 left click, 2 right click, 4 Esc, 8 Space (the pause), 16 F3 (the view), 32 and 64
    // the previous and the next panel.
    private static final int[] MENU = {1, 4, 2, 8, 32, 64, 2, 1, 4, 4, 0, 16, 0, 0, 0, 0};
    // The letters shown on the overlay's buttons, in their order.
    static final String[] BADGES = {"RT", "LT", "LB", "\u2193", "B", "RB", "START", "\u2191", "SEL", "SEL", null, "SEL", "SEL",
            "SEL", "SEL", null, "L3"};
    private static final int POINTER = 100;  // "finger" ids of the pad, above any real one

    private static final float MOVE_DEAD = 0.25f;  // as the touch stick
    private static final float DEAD = 0.18f;       // camera and cursor: worn sticks rest that far out
    private static final float LOOK_SPEED = 2600;  // mouse pixels a second at full deflection, times the camera speed
    private static final float LOOK_Y = 0.65f;     // vertical turning, of the horizontal
    private static final float RIM = 0.92f, RAMP_S = 0.4f;  // held at the rim: the speed grows for RAMP_S
    private static final float LOOK_BOOST = 0.4f, CURSOR_BOOST = 1;
    private static final float AIM_SLOW = 0.65f;   // an enemy in the centre
    private static final float CURSOR_SPEED = 0.8f;  // screen heights a second
    private static final float STEP = 1 / 27f;     // of the height, one d-pad press with nothing to jump to
    private static final long NAV_WAIT_MS = 4000;  // the native side searches over several frames
    private static final long TAP_MS = 300;        // Select let go sooner: the map
    private static final long REPEAT_DELAY_MS = 350, REPEAT_MS = 80;

    private final TouchControls t;
    final View pointer;  // the cursor, above the overlay

    private int keys, axes;    // held, by source
    private int dead;          // held since before a view switch: ignored until let go
    private int applied;       // what the game holds for us: overlay button bits, or MENU bits
    private float lx, ly, rx, ry;
    private boolean lockL, lockR;  // stick deflected across a view switch: ignored until centred
    private boolean walking, ticking;
    boolean used;  // the pad was touched after the screen
    private float push;  // seconds a stick has been at the rim
    private int panel = -1, nextPanel = -1;  // of TouchControls.PANEL_KEYS: the one opened last, the one to open
    private long panelAt, nextAt, wheelAtMs;
    private long navAt;  // 0: no jump asked
    private int navPad;  // the d-pad bits that asked
    private float walkX, walkY;  // the left stick as the touch stick got it
    private boolean leftPicked;  // the left stick chose in the open wheel
    private int wheelButton = -1;
    private float cursorX = -1, cursorY, restX, restY;
    private long tickAt, repeatAt;
    private static final int NONE = Integer.MIN_VALUE;  // not an id: the system's own Back comes with -1
    private int deviceId = NONE, knownId = NONE;
    private boolean knownPad, zStick;

    PadControls(TouchControls t) {
        this.t = t;
        pointer = t.part(this::drawPointer);
        for (int i = 0; i < BADGES.length; i++) t.buttons[i].badge = BADGES[i];
        InputManager im = (InputManager) t.getContext().getSystemService(Context.INPUT_SERVICE);
        if (im != null) im.registerInputDeviceListener(this, null);
    }

    /** Sticks and an A button: phones list fingerprint sensors as gamepads. A handheld's own pad is not "external". */
    static boolean isPad(InputDevice d) {
        return d != null && !d.isVirtual() && d.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_JOYSTICK) != null
                && d.getMotionRange(MotionEvent.AXIS_Y, InputDevice.SOURCE_JOYSTICK) != null
                && d.hasKeys(KeyEvent.KEYCODE_BUTTON_A)[0];
    }

    private boolean known(int id) {
        if (id != knownId) {
            InputDevice d = InputDevice.getDevice(id);
            knownId = id;
            knownPad = isPad(d);
            // The right stick is Z/RZ; where those are triggers (0..1) or missing, it is RX/RY.
            InputDevice.MotionRange z = d == null ? null
                    : d.getMotionRange(MotionEvent.AXIS_Z, InputDevice.SOURCE_JOYSTICK);
            zStick = z != null && z.getMin() < 0;
        }
        return knownPad;
    }

    private static int bit(int code) {
        switch (code) {
            case KeyEvent.KEYCODE_BUTTON_A: return A;
            case KeyEvent.KEYCODE_BUTTON_B: return B;
            case KeyEvent.KEYCODE_BUTTON_X: return X;
            case KeyEvent.KEYCODE_BUTTON_Y: return Y;
            case KeyEvent.KEYCODE_BUTTON_L1: return LB;
            case KeyEvent.KEYCODE_BUTTON_R1: return RB;
            case KeyEvent.KEYCODE_BUTTON_L2: return LT;
            case KeyEvent.KEYCODE_BUTTON_R2: return RT;
            case KeyEvent.KEYCODE_BUTTON_START: return START;
            case KeyEvent.KEYCODE_BUTTON_SELECT:
            case KeyEvent.KEYCODE_BACK: return SELECT;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return L3;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return R3;
            case KeyEvent.KEYCODE_DPAD_UP: return UP;
            case KeyEvent.KEYCODE_DPAD_DOWN: return DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT: return LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return RIGHT;
            default: return 0;
        }
    }

    /** True: the event was the pad's, SDL does not see it. */
    boolean key(KeyEvent e) {
        int code = e.getKeyCode(), b = bit(code);
        // arrows and Back also come from keyboards and the system: only a pad's own
        if (b == 0 || !KeyEvent.isGamepadButton(code) && !known(e.getDeviceId())) return false;
        if (e.getAction() == KeyEvent.ACTION_DOWN) keys |= b;
        else if (e.getAction() == KeyEvent.ACTION_UP) keys &= ~b;
        deviceId = e.getDeviceId();
        use(true);
        update();
        return true;
    }

    boolean motion(MotionEvent e) {
        if ((e.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK
                || e.getActionMasked() != MotionEvent.ACTION_MOVE || !known(e.getDeviceId())) return false;
        lx = e.getAxisValue(MotionEvent.AXIS_X);
        ly = e.getAxisValue(MotionEvent.AXIS_Y);
        rx = e.getAxisValue(zStick ? MotionEvent.AXIS_Z : MotionEvent.AXIS_RX);
        ry = e.getAxisValue(zStick ? MotionEvent.AXIS_RZ : MotionEvent.AXIS_RY);
        float l = Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE));
        float r = Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS));
        float hx = e.getAxisValue(MotionEvent.AXIS_HAT_X), hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
        // a trigger presses past half and lets go under a third
        axes = (l > ((axes & LT) != 0 ? 0.3f : 0.5f) ? LT : 0) | (r > ((axes & RT) != 0 ? 0.3f : 0.5f) ? RT : 0)
                | (hx < -0.5f ? LEFT : hx > 0.5f ? RIGHT : 0) | (hy < -0.5f ? UP : hy > 0.5f ? DOWN : 0);
        deviceId = e.getDeviceId();
        if (axes != 0 || len(lx, ly) >= MOVE_DEAD || len(rx, ry) >= DEAD) use(true);
        update();
        return true;
    }

    /** The pad or the screen is in the hands: the letters on the buttons come and go. */
    private void use(boolean pad) {
        if (used == pad) return;
        used = pad;
        t.invalidate();
    }

    /** The overlay's buzz in the pad's own motor; false: the pad is not in use or has none. */
    boolean rumble() {
        InputDevice d = used ? InputDevice.getDevice(deviceId) : null;
        Vibrator v = d == null ? null : d.getVibrator();
        if (v == null || !v.hasVibrator()) return false;
        v.vibrate(VibrationEffect.createOneShot(30, VibrationEffect.DEFAULT_AMPLITUDE));
        return true;
    }

    private static float len(float x, float y) {
        return (float) Math.sqrt(x * x + y * y);
    }

    /** One of our pages is over the game. */
    private boolean blocked() {
        return t.panelOpen || t.editing || t.helpOpen;
    }

    /** Buttons and walking, after any change. */
    private void update() {
        int held = keys | axes;
        dead &= held;
        if (len(lx, ly) < MOVE_DEAD) lockL = false;
        if (len(rx, ry) < DEAD) lockR = false;
        int live = held & ~dead;
        if (blocked()) {  // A, B or Start close the page, nothing reaches the game
            if ((live & (A | B | START)) != 0) t.back();
            dead |= live;
            live = 0;
        }
        if (wheelButton >= 0 && (live & B) != 0) {  // B leaves the wheel
            dead |= held;
            live = 0;
            endWheel(-1);
        }
        int[] map = t.ui ? MENU : WORLD;
        int want = 0;
        for (int i = 0; i < map.length; i++) if ((live & 1 << i) != 0) want |= t.ui ? map[i] : 1 << map[i];
        int dpad = live & DPAD;
        if (t.ui && t.paused && (live & UP) != 0) {  // d-pad up paused the game, so it also goes on
            want |= 8;
            dpad &= ~UP;
        }
        int down = want & ~applied, up = applied & ~want;
        applied = want;
        if (t.ui) menu(down, up, dpad);
        else world(down, up);
        walk();
        place();
        if (!ticking && needsTick()) {
            ticking = true;
            tickAt = SystemClock.uptimeMillis() - 16;
            t.postOnAnimation(this);
        }
    }

    private void world(int down, int up) {
        for (int i = 0; i <= PANELS; i++) {
            TouchControls.Button b = i < t.buttons.length ? t.buttons[i] : null;
            if ((down & 1 << i) != 0) {
                if (i == PANELS) {
                    openWheel(i);
                } else if (b == null) {
                    t.tapKey(TAPS[i - STEEL]);
                    t.buzz();
                } else if (b.key == TouchControls.K_WHEEL || b.key == TouchControls.K_BELT || b.key == TouchControls.K_FIGHT) {
                    openWheel(i);
                } else if (b.pointer < 0) {  // not under a finger already
                    t.press(b, POINTER + i);
                    t.invalidate();
                }
            } else if ((up & 1 << i) != 0) {
                if (i == wheelButton) {
                    boolean tap = i == PANELS && t.wheelPick < 0 && SystemClock.uptimeMillis() - wheelAtMs < TAP_MS;
                    endWheel(tap ? 0 : t.wheelPick);
                } else if (b != null && b.pointer == POINTER + i) {
                    t.release(b);
                    t.invalidate();
                }
            }
        }
    }

    /** A wheel in the middle of the screen: a stick points, letting the button go picks. */
    private void openWheel(int i) {
        int key = i == PANELS ? 0 : t.buttons[i].key;
        if (t.wheelOpen || t.signs == 0 && key == TouchControls.K_WHEEL || t.belt == 0 && key == TouchControls.K_BELT) return;
        wheelButton = i;
        wheelAtMs = SystemClock.uptimeMillis();
        lockL = len(lx, ly) >= MOVE_DEAD;  // walking: the other stick chooses
        leftPicked = false;
        t.wheel = i == PANELS ? TouchControls.PANELS : key == TouchControls.K_FIGHT ? TouchControls.FIGHT
                : key == TouchControls.K_BELT ? TouchControls.BELT : TouchControls.SIGNS;
        t.wheelOpen = true;
        t.wheelPointer = t.wheelPick = -1;
        t.wheelX = t.getWidth() / 2f;
        t.wheelY = t.getHeight() / 2f;
        t.buzz();
        t.invalidate();
    }

    /** The sticks that chose must come back to the centre before they walk or turn. */
    private void endWheel(int pick) {
        wheelButton = -1;
        lockL = leftPicked && len(lx, ly) >= MOVE_DEAD;
        lockR = len(rx, ry) >= DEAD;
        if (t.wheelOpen) t.closeWheel(pick);
        t.invalidate();
    }

    private void menu(int down, int up, int dpad) {
        if ((down & 3) != 0) {
            navAt = 0;  // the cursor stays where the click is
            point();
        }
        if ((down & 1) != 0) TouchControls.nativeMouse(TouchControls.MOUSE_L, true);
        if ((up & 1) != 0) TouchControls.nativeMouse(TouchControls.MOUSE_L, false);
        if ((down & 2) != 0) TouchControls.nativeMouse(TouchControls.MOUSE_R, true);
        if ((up & 2) != 0) TouchControls.nativeMouse(TouchControls.MOUSE_R, false);
        if ((down & 4) != 0) t.tapKey(KeyEvent.KEYCODE_ESCAPE);
        if ((down & 8) != 0) t.tapKey(KeyEvent.KEYCODE_SPACE);
        if ((down & 16) != 0) t.tapKey(KeyEvent.KEYCODE_F3);
        if ((down & 96) != 0 && panel >= 0) {  // the game's keys do not change an open panel: close it, then open the next
            nextPanel = (panel + ((down & 32) != 0 ? 3 : 1)) % 4;
            nextAt = SystemClock.uptimeMillis();
            t.tapKey(KeyEvent.KEYCODE_ESCAPE);
        }
        if (dpad == 0) repeatAt = 0;
        else if (repeatAt == 0) {
            repeatAt = SystemClock.uptimeMillis() + REPEAT_DELAY_MS;
            jump(dpad);
        }
    }

    /** To the next thing to click that way: the game is asked, run() takes the answer. A new direction replaces the question. */
    private void jump(int dpad) {
        if (dpad == 0 || navAt != 0 && dpad == navPad) return;  // still searching that way
        centre();
        try {
            TouchControls.nativeNav(Math.round(cursorX), Math.round(cursorY),
                    (dpad & UP) != 0 ? 2 : (dpad & DOWN) != 0 ? 3 : (dpad & LEFT) != 0 ? 0 : 1);
        } catch (UnsatisfiedLinkError e) {
            step(dpad);
            return;
        }
        navAt = SystemClock.uptimeMillis();
        navPad = dpad;
    }

    /** -1 still searching, -2 nothing further from this item, -3 nothing known: a step; else the point, y << 16 | x. */
    private void jumped() {
        if (navAt == 0) return;
        int r = TouchControls.nativeNavResult();
        if (r == -1 && SystemClock.uptimeMillis() - navAt < NAV_WAIT_MS) return;  // later: given up
        navAt = 0;
        if (r >= 0) move((r & 0xffff) - cursorX, (r >> 16) - cursorY);
        else if (r == -3) step(navPad);
    }

    private void step(int dpad) {
        float s = Math.max(1, t.getHeight() * STEP);
        move(((dpad & RIGHT) != 0 ? s : 0) - ((dpad & LEFT) != 0 ? s : 0),
                ((dpad & DOWN) != 0 ? s : 0) - ((dpad & UP) != 0 ? s : 0));
    }

    private void move(float dx, float dy) {
        centre();
        cursorX = Math.max(0, Math.min(t.getWidth() - 1, cursorX + dx));
        cursorY = Math.max(0, Math.min(t.getHeight() - 1, cursorY + dy));
        point();
        place();
    }

    private void centre() {
        if (cursorX >= 0) return;
        cursorX = t.getWidth() / 2f;
        cursorY = t.getHeight() / 2f;
    }

    /** The game's cursor to where ours is drawn. */
    private void point() {
        centre();
        TouchControls.nativePoint(Math.round(cursorX), Math.round(cursorY));
    }

    /** The left stick is the touch stick; a thumb on the screen has the right of way. */
    private void walk() {
        boolean on = !t.ui && !blocked() && !lockL && wheelButton < 0 && t.stickPointer < 0 && len(lx, ly) >= MOVE_DEAD;
        if (on) {
            if (walking && lx == walkX && ly == walkY) return;  // nothing new, nothing redrawn
            walking = true;
            walkX = lx;
            walkY = ly;
            float k = t.stickR / Math.max(1, len(lx, ly));  // never past the rim: the base stays
            t.updateStick(t.stickX + lx * k, t.stickY + ly * k);
            t.redrawStick();
        } else if (walking) {
            walking = false;
            if (t.stickPointer < 0) {
                t.releaseStick();
                t.redrawStick();
            }
        }
    }

    private boolean needsTick() {
        boolean l = !lockL && len(lx, ly) >= DEAD, r = !lockR && len(rx, ry) >= DEAD;
        if (blocked()) return false;
        if (wheelButton >= 0) return l || r;
        return l || r || t.ui && (repeatAt != 0 || navAt != 0);
    }

    /** Once a frame while a stick or the d-pad moves something. */
    @Override
    public void run() {
        long now = SystemClock.uptimeMillis();
        float dt = Math.min(now - tickAt, 50) / 1000f;
        tickAt = now;
        walk();  // again after a finger left the touch stick
        jumped();
        if (!needsTick()) {
            ticking = false;
            return;
        }
        float x = lockR ? 0 : rx, y = lockR ? 0 : ry;
        // in menus and wheels either stick, whichever is pushed further
        if ((t.ui || wheelButton >= 0) && !lockL && len(lx, ly) > len(x, y)) {
            x = lx;
            y = ly;
            if (wheelButton >= 0 && len(x, y) > 0.5f) leftPicked = true;
        }
        float m = len(x, y);
        push = m > RIM ? Math.min(RAMP_S, push + dt) : 0;
        if (wheelButton >= 0) {
            if (m > 0.5f) {  // the last direction stays while the stick springs back
                float far = 100 * t.density;
                int pick = t.wheelAt(t.wheelX + x / m * far, t.wheelY + y / m * far);
                if (pick != t.wheelPick) {
                    t.wheelPick = pick;
                    t.invalidate();
                }
            }
        } else {
            // squared response: fine aim near the centre
            float k = m < DEAD ? 0 : Math.min(1, (m - DEAD) / (1 - DEAD));
            k = k * k / Math.max(m, DEAD);
            if (t.ui) {
                float v = CURSOR_SPEED * t.getHeight() * dt * (1 + CURSOR_BOOST * push / RAMP_S);
                if (k > 0) {
                    navAt = 0;  // the stick has the cursor
                    move(x * k * v, y * k * v);
                }
                if (repeatAt != 0 && now >= repeatAt) {
                    repeatAt = now + REPEAT_MS;
                    jump((keys | axes) & ~dead & DPAD);
                }
            } else {
                float g = LOOK_SPEED * t.camGain * dt * (1 + LOOK_BOOST * push / RAMP_S) * (t.aim != 0 ? AIM_SLOW : 1);
                float fx = x * k * g + restX, fy = y * k * g * LOOK_Y * (t.invertY ? -1 : 1) + restY;
                int ix = Math.round(fx), iy = Math.round(fy);
                restX = fx - ix;
                restY = fy - iy;
                if (ix != 0 || iy != 0) TouchControls.nativeCameraDrag(ix, iy);
            }
        }
        t.postOnAnimation(this);
    }

    /** The overlay let everything go (view switch, a page of ours): what is still held must be let go and pressed again. */
    void drop() {
        dead = keys | axes;
        if ((applied & 1) != 0 && t.ui) TouchControls.nativeMouse(TouchControls.MOUSE_L, false);
        if ((applied & 2) != 0 && t.ui) TouchControls.nativeMouse(TouchControls.MOUSE_R, false);
        applied = 0;
        wheelButton = -1;
        repeatAt = 0;
        navAt = 0;
        lockL = len(lx, ly) >= MOVE_DEAD;
        lockR = len(rx, ry) >= DEAD;
        if (walking) {
            walking = false;
            if (t.stickPointer < 0) t.releaseStick();
        }
    }

    /** The pad is gone or the window lost focus: no "up" will come. */
    void clear() {
        keys = axes = 0;
        lx = ly = rx = ry = 0;
        drop();
    }

    /** A key the overlay pressed: which panel LB and RB start from. */
    void sawKey(int code) {
        for (int i = 0; i < 4; i++) {
            if (code != TouchControls.PANEL_KEYS[i]) continue;
            panel = i;
            panelAt = SystemClock.uptimeMillis();
        }
    }

    /** The game went from the world to a cursor or back: its cursor starts in the centre. */
    void viewChanged() {
        long now = SystemClock.uptimeMillis();
        navAt = 0;
        // a panel key that opened nothing is forgotten before the next cursor view (a dialogue, a menu)
        if (!t.ui || now - panelAt > 1500) panel = -1;
        if (!t.ui && nextPanel >= 0 && now - nextAt < 1500) {
            int code = TouchControls.PANEL_KEYS[nextPanel];
            t.postDelayed(() -> t.tapKey(code), 150);
        }
        if (!t.ui) nextPanel = -1;
        cursorX = -1;
        place();
    }

    /** A finger: the mouse is where it is, our cursor hides. */
    void touched(float x, float y) {
        use(false);
        navAt = 0;
        if (t.ui) {
            cursorX = x;
            cursorY = y;
        }
        place();
    }

    void place() {
        boolean show = used && t.ui && !blocked();
        pointer.setVisibility(show ? View.VISIBLE : View.INVISIBLE);
        if (!show) return;
        centre();
        pointer.setTranslationX(cursorX);
        pointer.setTranslationY(cursorY);
    }

    private void drawPointer(Canvas c) {
        float s = t.density;
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        Path a = new Path();
        a.moveTo(s, s);
        a.lineTo(s, 21 * s);
        a.lineTo(6 * s, 16 * s);
        a.lineTo(15 * s, 16 * s);
        a.close();
        p.setStyle(Paint.Style.FILL);
        p.setColor(0xfff0e2c8);
        c.drawPath(a, p);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(1.5f * s);
        p.setColor(0xff0e0a07);
        c.drawPath(a, p);
    }

    @Override
    public void onInputDeviceAdded(int id) {
        knownId = NONE;
        t.checkPad();
    }

    @Override
    public void onInputDeviceRemoved(int id) {
        knownId = NONE;
        t.checkPad();
        if (id != deviceId) return;
        deviceId = NONE;
        use(false);
        clear();
        t.releaseAll();
        t.invalidate();
        place();
    }

    @Override
    public void onInputDeviceChanged(int id) {
        knownId = NONE;
        t.checkPad();
    }
}
