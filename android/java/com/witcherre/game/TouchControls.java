package com.witcherre.game;

import android.app.Activity;
import android.app.AlarmManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.os.SystemClock;
import android.view.HapticFeedbackConstants;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.Map;

/**
 * Touch controls over SDL's surface. While the game shows a cursor (menus, inventory, dialogue) the overlay lets every
 * touch through: SDL turns it into the mouse; only ABC, the right-click button, Esc and the gear are ours there. While
 * the mouse turns the camera (the over-the-shoulder view, the port's default) there is a floating stick on the left
 * (W/A/S/D), dragging anywhere else (also from a held button) looks around, a short tap there is a left click (attack,
 * talk, pick up), and buttons do the rest.
 */
public class TouchControls extends View {
    static native boolean nativeMouseLook();         // the mouse turns the camera; false: the game shows a cursor
    static native boolean nativePaused();            // the player's own pause (Space), which shows a cursor
    static native void nativeMouse(int button, boolean down);  // 1 left, 2 right, where the cursor is
    static native void nativePoint(int x, int y);    // puts the cursor at window pixels
    static native void nativeCameraDrag(int dx, int dy);  // mouse movement
    static native int nativeAim();                   // 0 nothing, 1 enemy in the centre, 2 attack now continues the combo
    static native void nativeTextInput(boolean on);  // soft keyboard on/off (names of saves)
    static native float nativeFps();
    static native float nativeFrameMs();
    static native int nativeMemoryMiB();
    static native void nativeSetFpsLimit(int fps);  // 0 = none; applies at once

    // KEY MAP: the game's default bindings (HKCU\\Software\\CD Projekt RED\\Witcher\\Bindings).
    static final int K_FWD = KeyEvent.KEYCODE_W, K_BACK = KeyEvent.KEYCODE_S, K_LEFT = KeyEvent.KEYCODE_A,
            K_RIGHT = KeyEvent.KEYCODE_D, K_PAUSE = KeyEvent.KEYCODE_ESCAPE,
            K_DODGE = -1,  // not a key: a double tap of the direction Geralt moves in
            K_WHEEL = -2,  // not a key: the wheel of signs and quick slots
            K_FIGHT = -4;  // the wheel of swords and fighting styles
    static final int MOUSE_L = 1, MOUSE_R = 2;

    private static final float LOOK_GAIN = 0.7f;   // finger pixels -> mouse movement
    private static final float MOVE_AREA = 0.40f;  // left part of the screen (fraction of the width)
    private static final long MIN_HOLD_MS = 100;
    private static final int ACCENT = 0xffd9822b, RIM = 0xffb8863b, INK = 0xff120e0a,
            TXT = 0xfff3e6d0, MUTED = 0xffa89a86, SLATE = 0xff2a2118, PALE = 0xffe8c583;  // the game's bronze

    // The buttons shown: MAIN always in the game, MORE after the "more" button, EDIT_ONLY never besides the editor.
    private static final int MAIN = 1, MORE = 2;

    /**
     * A round button: key or mouse button, placed from the right / left edge and the bottom / top edge (dp). `name`
     * (English part of the label) is the key of its saved layout; the editor stores fractions of the view.
     */
    private static final class Button {
        final String name, label, icon;  // label "English|Русский|Українська"
        final int key, mouse, ctx;
        final boolean right, bottom;
        final float dx, dy, sizeDp;
        float customX = -1, customY = -1, size = 1;
        float cx, cy, r;
        int pointer = -1;
        long downAt;

        Button(String label, String icon, int key, int mouse, boolean right, float dx, boolean bottom, float dy,
                float sizeDp, int ctx) {
            this.label = label;
            this.name = label.split("\\|")[0];
            this.icon = icon;
            this.key = key;
            this.mouse = mouse;
            this.right = right;
            this.dx = dx;
            this.bottom = bottom;
            this.dy = dy;
            this.sizeDp = sizeDp;
            this.ctx = ctx;
        }

        boolean hit(float x, float y) {
            float ddx = x - cx, ddy = y - cy;
            return ddx * ddx + ddy * ddy <= r * r * 1.3f;
        }
    }

    // Right thumb: ATTACK in the corner; sign, the two wheels and dodge on an arc around it. Top (between the HUD's corners): the game menu, the gear, pause, items, map, MORE. MORE
    // opens a second row.
    private final Button[] buttons = {
        new Button("Attack|Удар|Удар", "sword", 0, MOUSE_L, true, 78, true, 78, 40, MAIN),
        new Button("Sign|Знак|Знак", "sign", 0, MOUSE_R, true, 178, true, 62, 29, MAIN),
        new Button("Wheel|Знаки|Знаки", "wheel", K_WHEEL, 0, true, 149, true, 149, 27, MAIN),
        new Button("Dodge|Уворот|Ухил", "dodge", K_DODGE, 0, true, 66, true, 180, 27, MAIN),
        new Button("Fight|Бой|Бій", "steel", K_FIGHT, 0, true, 238, true, 122, 27, MAIN),
        new Button("Menu|Меню|Меню", "menu", K_PAUSE, 0, false, 205, false, 46, 20, MAIN),
        new Button("Pause|Пауза|Пауза", "pause", KeyEvent.KEYCODE_SPACE, 0, false, 305, false, 46, 20, MAIN),
        new Button("Items|Вещи|Речі", "bag", KeyEvent.KEYCODE_I, 0, false, 355, false, 46, 20, MAIN),
        new Button("Map|Карта|Карта", "map", KeyEvent.KEYCODE_M, 0, false, 405, false, 46, 20, MAIN),
        new Button("More|Ещё|Ще", "more", 0, 0, false, 455, false, 46, 20, MAIN),
        new Button("Diary|Дневник|Щоденник", "book", KeyEvent.KEYCODE_J, 0, false, 255, false, 106, 20, MORE),
        new Button("Hero|Герой|Герой", "hero", KeyEvent.KEYCODE_H, 0, false, 305, false, 106, 20, MORE),
        new Button("Alchemy|Алхимия|Алхімія", "flask", KeyEvent.KEYCODE_L, 0, false, 355, false, 106, 20, MORE),
        new Button("Save|Сохран.|Зберегти", "txt", KeyEvent.KEYCODE_F5, 0, false, 405, false, 106, 20, MORE),
        new Button("Load|Загруз.|Завант.", "txt", KeyEvent.KEYCODE_F9, 0, false, 505, false, 106, 20, MORE),
        new Button("Show|Предметы|Предмети", "txt", KeyEvent.KEYCODE_ALT_LEFT, 0, false, 455, false, 106, 20, MORE),
    };

    // The wheels, clockwise from the top: hold and slide to an entry, or tap the button and then an entry.
    private static final String[] SIGNS = {"Aard|Аард|Аард", "Quen|Квен|Квен", "Yrden|Ирден|Ірден", "Igni|Игни|Ігні",
            "Axii|Аксий|Аксій", "Slot 1|Слот 1|Слот 1", "Slot 2|Слот 2|Слот 2", "Slot 3|Слот 3|Слот 3"};  // keys 1 - 8
    private static final String[] FIGHT = {"Steel|Стальной|Сталевий", "Silver|Серебро|Срібло", "Strong|Силовой|Силовий",
            "Fast|Быстрый|Швидкий", "Group|Групповой|Груповий"};
    private static final int[] FIGHT_KEYS = {KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_E, KeyEvent.KEYCODE_Z, KeyEvent.KEYCODE_X,
            KeyEvent.KEYCODE_C};
    private String[] wheel = SIGNS;
    private static final float WHEEL_R = 86, WHEEL_ITEM = 25;  // dp
    private boolean wheelOpen, wheelMoved;
    private int wheelPointer = -1, wheelPick = -1;
    private float wheelX, wheelY, wheelDownX, wheelDownY;

    // ---- settings. Labels and names are "English|Русский|Українська". Engine settings go to witcherre.ini (read at
    // start: a restart applies them, except the FPS limit); the others are the overlay's own. ----
    private static final class Setting {
        final String label, key;
        final String[] names;
        final int[] values;
        final boolean engine, restart;
        final int def;
        int index;

        Setting(String label, String key, String[] names, int[] values, int def, boolean engine, boolean restart) {
            this.label = label;
            this.key = key;
            this.names = names;
            this.values = values;
            this.def = def;
            this.engine = engine;
            this.restart = restart;
        }

        int value() {
            return values[index];
        }
    }

    private static final String AUTO = "Auto|Авто|Авто", OFF = "Off|Выкл|Вимк", ON = "On|Вкл|Увімк";
    private static final int S_OPACITY = 4, S_SCALE = 5, S_CAM = 6, S_VIBRATE = 7, S_FPS = 8, S_LANG = 9, S_INVERT = 10,
            S_LABELS = 11, S_DXVK = 12, S_VKDRV = 13;
    private final Setting[] settings = {
        new Setting("Resolution|Разрешение|Роздільність", "render_height", new String[] {AUTO, "600p", "720p", "900p", "1080p"},
                new int[] {-1, 600, 720, 900, 1080}, 0, true, true),
        new Setting("FPS limit|Лимит FPS|Ліміт FPS", "fps_limit", new String[] {OFF, "30", "45", "60"},
                new int[] {0, 30, 45, 60}, 3, true, false),  // default: kDefaultFpsLimit (guest.h)
        new Setting("Screen|Экран|Екран", "render_max_aspect", new String[] {"Full|Во весь экран|На весь екран", "16:9"},
                new int[] {0, 1}, 0, true, true),
        new Setting("Texture detail|Чёткость текстур|Чіткість текстур", "texture_skip_mips",
                new String[] {AUTO, "Full|Полная|Повна", "Half|Половина|Половина"}, new int[] {-1, 0, 1}, 0, true, true),
        new Setting("Buttons opacity|Прозрачность кнопок|Прозорість кнопок", "ui_opacity", new String[] {"30%", "50%", "75%", "100%"},
                new int[] {30, 50, 75, 100}, 3, false, false),
        new Setting("Buttons size|Размер кнопок|Розмір кнопок", "ui_scale", new String[] {"80%", "100%", "120%", "140%"},
                new int[] {80, 100, 120, 140}, 1, false, false),
        new Setting("Camera speed|Скорость камеры|Швидкість камери", "ui_cam_pct",
                new String[] {"50%", "60%", "75%", "85%", "100%", "115%", "130%", "150%", "175%", "200%"},
                new int[] {50, 60, 75, 85, 100, 115, 130, 150, 175, 200}, 4, false, false),
        new Setting("Vibration|Вибрация|Вібрація", "ui_vibrate", new String[] {OFF, ON}, new int[] {0, 1}, 1, false, false),
        new Setting("Show FPS|Показывать FPS|Показувати FPS", "ui_fps", new String[] {OFF, ON}, new int[] {0, 1}, 0, false, false),
        new Setting("Language|Язык|Мова", "ui_lang", new String[] {AUTO, "Русский", "Українська", "English"},
                new int[] {-1, Lang.RU, Lang.UK, Lang.EN}, 0, false, false),
        new Setting("Invert Y|Инверсия Y|Інверсія Y", "ui_invert", new String[] {OFF, ON}, new int[] {0, 1}, 0, false, false),
        new Setting("Button labels|Подписи кнопок|Підписи кнопок", "ui_labels", new String[] {OFF, ON}, new int[] {0, 1}, 1, false, false),
        // DeviceLibs reads it from witcherre.ini at start (Auto = no line)
        new Setting("DXVK|DXVK|DXVK", "dxvk_version", new String[] {AUTO, "2.x", "1.10", "1.9"},
                new int[] {-1, 2, 110, 19}, 0, true, true),
        // vulkan_driver in witcherre.ini (Auto / System / Turnip); "Custom" = a driver file the user picked (SetupActivity
        // loads files/driver/*.so while the "gpu_driver" preference is 1). Turnip is only offered on Adreno.
        new Setting("Vulkan driver|Драйвер Vulkan|Драйвер Vulkan", "vulkan_driver",
                new String[] {AUTO, "System|Системный|Системний", "Turnip", "Custom|Свой файл|Свій файл"},
                new int[] {0, 1, 2, 3}, 0, true, true),
    };
    // One line about each setting, in the order above, for the one touched last.
    private static final String[] HINTS = {
            "Game picture height: lower is faster and cooler, higher is sharper.|Высота картинки игры: ниже - быстрее и холоднее, выше - чётче.|Висота картинки гри: нижче - швидше й холодніше, вище - чіткіше.",
            "Most frames per second: a lower limit saves battery and heat.|Не больше кадров в секунду: меньше - меньше расход и нагрев.|Не більше кадрів за секунду: менше - менша витрата та нагрів.",
            "Fill the whole screen, or keep 16:9 with bars at the sides.|Картинка на весь экран или 16:9 с полосами по бокам.|Картинка на весь екран або 16:9 зі смугами з боків.",
            "Half: smaller textures, less memory, for phones that close the game.|Половина: меньше текстуры и память, если телефон закрывает игру.|Половина: менші текстури й пам'ять, якщо телефон закриває гру.",
            "How see-through the touch buttons are.|Насколько прозрачны сенсорные кнопки.|Наскільки прозорі сенсорні кнопки.",
            "Size of the touch buttons.|Размер сенсорных кнопок.|Розмір сенсорних кнопок.",
            "How far the camera turns when you drag.|Насколько поворачивается камера при движении пальца.|Наскільки повертається камера від руху пальця.",
            "A short buzz on buttons and when a combo can go on.|Короткая вибрация кнопок и когда можно продолжить серию.|Коротка вібрація кнопок і коли можна продовжити серію.",
            "Frames per second and memory at the bottom of the screen.|Кадры в секунду и память внизу экрана.|Кадри за секунду та пам'ять унизу екрана.",
            "Language of the buttons and this panel, not of the game.|Язык кнопок и этой панели, не самой игры.|Мова кнопок і цієї панелі, не самої гри.",
            "Drag down to look up.|Палец вниз - камера вверх.|Палець униз - камера вгору.",
            "Names under the buttons.|Названия под кнопками.|Назви під кнопками.",
            "The layer that draws the game. Change only if the picture breaks: Auto.|Слой, который рисует игру. Менять только при сбоях картинки: Авто.|Шар, що малює гру. Змінюйте лише за збоїв картинки: Авто.",
            "Graphics driver. Change only if the game does not start or looks wrong.|Графический драйвер. Менять, только если игра не идёт или картинка битая.|Графічний драйвер. Міняйте, лише якщо гра не йде або картинка зіпсована."};
    // The panel's tabs and the settings (indices above) each shows, in order.
    private static final String[] TAB_NAMES = {"Graphics|Графика|Графіка", "Controls|Управление|Керування",
            "Interface|Интерфейс|Інтерфейс"};
    private static final int[][] TABS = {
        {0, 1, 2, 3, S_DXVK, S_VKDRV},
        {S_CAM, S_INVERT, S_VIBRATE, S_OPACITY, S_SCALE},
        {S_LANG, S_FPS, S_LABELS},
    };
    private int panelTab = 0, hint = -1;
    private boolean confirmDefaults;
    private final RectF defaultsRect = new RectF();
    private final RectF[] rowRects = new RectF[20];
    private final RectF[] tabRects = new RectF[TABS.length];
    private final SharedPreferences prefs;
    private float unit;  // pixels per layout dp: density times the size setting, capped to what the screen holds
    private float opacity = 1f, scale = 1f, camGain = LOOK_GAIN;
    private boolean vibrate = true, showFps, invertY, showLabels = true;
    private boolean comboLit, helpOpen;
    private int aim;
    private int helpPointer = -1;
    private final RectF helpRect = new RectF();
    private boolean panelOpen, restartNeeded, moreOpen, rightTap;  // rightTap: the next touch is a right click
    private final RectF gearRect = new RectF(), panel = new RectF(), closeRect = new RectF(), restartRect = new RectF(),
            logsRect = new RectF(), supportRect = new RectF(), layoutRect = new RectF();
    private final RectF[] leftArrows = new RectF[20], rightArrows = new RectF[20];
    private int gearPointer = -1;

    // ---- layout editor ----
    private boolean editing;
    private final RectF doneRect = new RectF(), resetRect = new RectF(), smallerRect = new RectF(), biggerRect = new RectF();
    private Button selected, dragButton;
    private boolean selectedStick, dragStick;
    private float stickSize = 1, stickCustomX = -1, stickCustomY = -1;
    private int dragPointer = -1;
    private float dragDx, dragDy;

    private static String loc(String s) {
        return Lang.pick(s);
    }

    private void applyUiSettings() {
        opacity = settings[S_OPACITY].value() / 100f;
        scale = settings[S_SCALE].value() / 100f;
        camGain = LOOK_GAIN * settings[S_CAM].value() / 100f;
        vibrate = settings[S_VIBRATE].value() != 0;
        showFps = settings[S_FPS].value() != 0;
        invertY = settings[S_INVERT].value() != 0;
        showLabels = settings[S_LABELS].value() != 0;
        if (getWidth() > 0) onSizeChanged(getWidth(), getHeight(), 0, 0);
    }

    /** The overlay's colour with its alpha scaled by the opacity setting. */
    private int a(int color) {
        return (Math.round((color >>> 24) * opacity) << 24) | (color & 0xffffff);
    }

    private int alpha(int color, float f) {
        return Color.argb(Math.round(Color.alpha(color) * f * opacity), Color.red(color), Color.green(color), Color.blue(color));
    }

    private void buzz() {
        if (vibrate) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
    }

    // ---- layout storage ----
    private void loadLayout() {
        if (prefs.getInt("layout_ver", 0) < 4) {  // these defaults replace layouts saved before
            SharedPreferences.Editor ed = prefs.edit();
            for (String k : prefs.getAll().keySet()) if (k.startsWith("pos") || k.startsWith("size") || k.startsWith("stick_")) ed.remove(k);
            ed.putInt("layout_ver", 4).apply();
        }
        for (Button b : buttons) {
            b.customX = prefs.getFloat("pos" + b.name + "x", -1);
            b.customY = prefs.getFloat("pos" + b.name + "y", -1);
            b.size = prefs.getFloat("size" + b.name, 1);
        }
        stickCustomX = prefs.getFloat("stick_x", -1);
        stickCustomY = prefs.getFloat("stick_y", -1);
        stickSize = prefs.getFloat("stick_size", 1);
    }

    private void saveLayout() {
        int w = Math.max(1, getWidth()), h = Math.max(1, getHeight());
        SharedPreferences.Editor ed = prefs.edit();
        for (Button b : buttons) {
            ed.putFloat("size" + b.name, b.size);
            if (b.customX >= 0) ed.putFloat("pos" + b.name + "x", b.cx / w).putFloat("pos" + b.name + "y", b.cy / h);
        }
        ed.putFloat("stick_size", stickSize);
        if (stickCustomX >= 0) ed.putFloat("stick_x", stickHomeX / w).putFloat("stick_y", stickHomeY / h);
        ed.apply();
    }

    private void resetLayout() {
        SharedPreferences.Editor ed = prefs.edit();
        for (Button b : buttons) {
            b.customX = b.customY = -1;
            b.size = 1;
            ed.remove("pos" + b.name + "x").remove("pos" + b.name + "y").remove("size" + b.name);
        }
        stickCustomX = stickCustomY = -1;
        stickSize = 1;
        selected = null;
        selectedStick = false;
        ed.remove("stick_x").remove("stick_y").remove("stick_size").apply();
        onSizeChanged(getWidth(), getHeight(), 0, 0);
    }

    private void startEditing() {
        releaseAll();
        panelOpen = false;
        editing = true;
        moreOpen = true;
    }

    // ---- state ----
    private final float density;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), edge = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path ip = new Path();
    private final RectF ir = new RectF();
    private boolean paused;  // by the player: the only way back is the same key
    private boolean ourPause;  // by us, under the panel, the editor or the help page
    private long pauseKeyAt = -1000;
    private final RectF resumeRect = new RectF();
    private boolean ui = true;  // the game shows a cursor: menus pass the touch through
    private static final float KB_R = 20f, SIDE_STEP = 46;  // dp, the small buttons in menus
    private float kbX, kbY;
    private boolean kbOn;

    // stick
    private float stickHomeX, stickHomeY, stickX, stickY, stickR, knobX, knobY;
    private int stickPointer = -1;
    private final boolean[] dirDown = new boolean[4];  // W A S D
    private static final int[] DIR_KEYS = {K_FWD, K_LEFT, K_BACK, K_RIGHT};
    // look / tap
    private int lookPointer = -1;
    private float lookX, lookY, lookRestX, lookRestY;
    private boolean lookMoved;  // past the slop: a drag, no longer a tap
    private long lookDownAt;
    private static final float SLOP = 10;  // dp
    private static final long TAP_MS = 220;
    private final Map<Integer, Button> pointerButton = new HashMap<>();

    public TouchControls(Context context) {
        super(context);
        density = context.getResources().getDisplayMetrics().density;
        prefs = context.getSharedPreferences("controls", Context.MODE_PRIVATE);
        if (prefs.contains("s_ui_cam") && prefs.getInt("s_ui_cam_pct", -1) < 0) {  // the five steps of older versions
            int[] was = {0, 2, 4, 7, 9};  // 50, 75, 100, 150, 200 %
            prefs.edit().putInt("s_ui_cam_pct", was[Math.max(0, Math.min(4, prefs.getInt("s_ui_cam", 2)))]).apply();
        }
        for (Setting st : settings) st.index = Math.max(0, Math.min(st.values.length - 1, prefs.getInt("s_" + st.key, st.def)));
        if (!prefs.contains("s_fps_limit")) forgetUnchosenFpsLimit();
        for (int i = 0; i < 20; i++) {
            leftArrows[i] = new RectF();
            rightArrows[i] = new RectF();
            rowRects[i] = new RectF();
        }
        loadLayout();
        applyUiSettings();
        text.setTypeface(Typeface.create("sans-serif", Typeface.BOLD));
        text.setTextAlign(Paint.Align.CENTER);
        setHapticFeedbackEnabled(true);
        postDelayed(new Runnable() {
            @Override
            public void run() {
                boolean now, pause = false;
                try {
                    now = !nativeMouseLook();
                    pause = nativePaused();
                } catch (UnsatisfiedLinkError e) {
                    now = true;
                }
                if (pause != paused) {
                    paused = pause;
                    invalidate();
                }
                if (now != ui) {
                    releaseAll();
                    if (!now && kbOn) setKeyboard(false);  // the text screen is closed
                    ui = now;
                    rightTap = false;
                    moreOpen = editing;  // the editor shows both rows
                    placeGear();
                    invalidate();
                } else if (showFps) {
                    invalidate();
                }
                if (!ui && !editing && !panelOpen && !helpOpen && !prefs.getBoolean("help_seen", false)) {
                    releaseAll();  // the first time in the game
                    helpOpen = true;
                    invalidate();
                }
                syncPause();
                postDelayed(this, 100);
            }
        }, 100);
        postDelayed(new Runnable() {  // often: the game's combo window is short
            @Override
            public void run() {
                pollCombo();
                postDelayed(this, 30);
            }
        }, 30);
    }

    /**
     * The game stands still under our pages, by its own pause key, and only if it was running: a menu, a dialogue or the
     * player's pause is left alone. The key is pressed back only while the game still reports that pause.
     */
    private void syncPause() {
        boolean want = panelOpen || editing || helpOpen;
        long now = SystemClock.uptimeMillis();
        if (now - pauseKeyAt < 500) return;  // the last press is not reported yet
        if (want && !ourPause && !ui && !paused) {
            tapKey(KeyEvent.KEYCODE_SPACE);
            ourPause = true;
            pauseKeyAt = now;
        } else if (!want && ourPause) {
            if (paused) {
                tapKey(KeyEvent.KEYCODE_SPACE);
                pauseKeyAt = now;
            }
            ourPause = false;
        }
    }

    void pollCombo() {
        int now;
        try {
            now = ui ? 0 : nativeAim();
        } catch (UnsatisfiedLinkError e) {
            now = 0;
        }
        if (now == aim) return;
        if (now == 2) buzz();
        aim = now;
        comboLit = now == 2;
        invalidate();
    }

    /**
     * A dot marks the screen centre, what Attack and a tap on the world act on (the game shows nothing there until
     * something is under it); a ring makes the game's small flaming sword visible on a phone.
     */
    private void drawAim(Canvas c) {
        float x = getWidth() / 2f, y = getHeight() / 2f;
        if (aim == 0) {
            fill.setStyle(Paint.Style.FILL);
            fill.setColor(0x90000000);
            c.drawCircle(x, y, 3.5f * density, fill);
            fill.setColor(0xe0ffffff);
            c.drawCircle(x, y, 2 * density, fill);
        } else if (aim == 2) {
            edge.setStyle(Paint.Style.STROKE);
            edge.setStrokeWidth(3 * density);
            edge.setColor(0xfffff0c0);
            c.drawCircle(x, y, 18 * density, edge);
        }
    }

    @Override
    public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (!focus) {  // no ACTION_CANCEL is promised: nothing may stay held
            releaseAll();
            invalidate();
        }
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        kbX = 28 * density;
        kbY = h - 28 * density;
        // at 120-140% a small phone has no room: buttons would cover each other and the edge
        unit = density * Math.min(scale, Math.max(0.8f, Math.min(w / (640 * density), h / (290 * density))));
        final float u = unit;
        for (Button b : buttons) {
            b.r = b.sizeDp * u * b.size;
            if (b.customX >= 0) {
                b.cx = b.customX * w;
                b.cy = b.customY * h;
            } else {
                b.cx = b.right ? w - b.dx * u : b.dx * u;
                b.cy = b.bottom ? h - b.dy * u : b.dy * u;
            }
        }
        stickR = 62 * u * stickSize;
        if (stickCustomX >= 0) {
            stickHomeX = stickCustomX * w;
            stickHomeY = stickCustomY * h;
        } else {
            stickHomeX = 130 * u;
            stickHomeY = h - 120 * u;
        }
        stickX = knobX = stickHomeX;
        stickY = knobY = stickHomeY;
        float pw = Math.min(w * 0.94f, 860 * density), ph = Math.min(h * 0.96f, 500 * density);
        panel.set((w - pw) / 2, (h - ph) / 2, (w + pw) / 2, (h + ph) / 2);
        resumeRect.set(w / 2f - 80 * density, 60 * density, w / 2f + 80 * density, 104 * density);
        placeGear();
    }

    /** The gear is in the "..." row in menus and sits next to MENU in the game. */
    private void placeGear() {
        if (ui && !editing && !moreOpen) {
            gearRect.setEmpty();
            return;
        }
        float r = (ui && !editing ? 16 : 20) * density, cx = ui && !editing ? kbX + SIDE_STEP * density : 255 * unit, cy = ui && !editing ? kbY : 46 * unit;
        gearRect.set(cx - r, cy - r, cx + r, cy + r);
    }

    // ---- output ----
    private void key(int code, boolean down) {
        if (code == 0) return;
        if (down) SDLActivity.onNativeKeyDown(code);
        else SDLActivity.onNativeKeyUp(code);
    }

    private void tap(int code) {
        key(code, true);
        postDelayed(() -> key(code, false), 60);
    }

    /** A tap in the game, which reads keys once a frame. */
    private void tapKey(int code) {
        key(code, true);
        postDelayed(() -> key(code, false), MIN_HOLD_MS);
    }

    private static boolean isWheel(Button b) {
        return b.key == K_WHEEL || b.key == K_FIGHT;
    }

    private boolean visible(Button b) {
        return (b.ctx & MAIN) != 0 || moreOpen;
    }

    private void press(Button b, int pointer) {
        b.pointer = pointer;
        b.downAt = SystemClock.uptimeMillis();
        pointerButton.put(pointer, b);
        buzz();
        if (b.key == 0 && b.mouse == 0) {  // MORE: opens the extra row
            moreOpen = !moreOpen;
            return;
        }
        if (isWheel(b)) {
            wheel = b.key == K_FIGHT ? FIGHT : SIGNS;
            wheelOpen = true;
            wheelMoved = false;
            wheelPointer = pointer;
            wheelPick = -1;
            float room = (WHEEL_R + WHEEL_ITEM) * unit;
            wheelX = Math.max(room, Math.min(getWidth() - room, b.cx));
            wheelY = Math.max(room, Math.min(getHeight() - room, b.cy));
            return;
        }
        if (b.mouse != 0) nativeMouse(b.mouse, true);
        else if (b.key == K_DODGE) dodge();
        else key(b.key, true);
    }

    /** Dodge: the held direction (else backwards) let go and tapped twice; it stays held while the stick holds it. */
    private void dodge() {
        int d = 2;
        for (int i = 0; i < 4; i++) if (dirDown[i]) d = i;
        final int dir = d, code = DIR_KEYS[d];
        key(code, false);
        postDelayed(() -> key(code, true), 40);
        postDelayed(() -> key(code, false), 90);
        postDelayed(() -> key(code, true), 140);
        postDelayed(() -> { if (!dirDown[dir]) key(code, false); }, 200);
    }

    private void release(Button b) {
        pointerButton.remove(b.pointer);
        b.pointer = -1;
        if (b.key == 0 && b.mouse == 0 || isWheel(b)) return;
        // The game reads keys once a frame: a tap shorter than that is never seen. Hold at least MIN_HOLD_MS.
        long left = b.downAt + MIN_HOLD_MS - SystemClock.uptimeMillis();
        if (left > 0) {
            postDelayed(() -> { if (b.pointer < 0) releaseInput(b); }, left);
            return;
        }
        releaseInput(b);
    }

    private void releaseInput(Button b) {
        if (b.mouse != 0) nativeMouse(b.mouse, false);
        else if (b.key != K_DODGE) key(b.key, false);
    }

    /** The wheel's entry in the direction of the point; -1 near the centre. */
    private int wheelAt(float x, float y) {
        float dx = x - wheelX, dy = y - wheelY;
        if (Math.hypot(dx, dy) < WHEEL_R * 0.4f * unit) return -1;
        return (int) Math.round(Math.toDegrees(Math.atan2(dx, -dy)) * wheel.length / 360 + wheel.length) % wheel.length;
    }

    private void closeWheel(int pick) {
        wheelOpen = false;
        wheelPointer = wheelPick = -1;
        if (pick < 0) return;
        buzz();
        tapKey(wheel == FIGHT ? FIGHT_KEYS[pick] : KeyEvent.KEYCODE_1 + pick);
    }

    private void startLook(int pointer, float x, float y) {
        lookPointer = pointer;
        lookX = x;
        lookY = y;
        lookRestX = lookRestY = 0;
        lookMoved = false;
        lookDownAt = SystemClock.uptimeMillis();
    }

    private void updateStick(float x, float y) {
        float dx = x - stickX, dy = y - stickY;
        float len = (float) Math.sqrt(dx * dx + dy * dy);
        if (len > stickR) {  // the base follows the thumb, so turning back answers at once
            stickX += dx * (1 - stickR / len);
            stickY += dy * (1 - stickR / len);
            dx *= stickR / len;
            dy *= stickR / len;
            len = stickR;
        }
        knobX = stickX + dx;
        knobY = stickY + dy;
        // Eight directions, the straight ones a little wider (50 degrees) than the diagonals.
        float dead = len < stickR * 0.25f ? Float.MAX_VALUE : len * 0.42f;
        boolean[] want = {dy < -dead, dx < -dead, dy > dead, dx > dead};
        for (int i = 0; i < 4; i++) {
            if (want[i] != dirDown[i]) {
                dirDown[i] = want[i];
                key(DIR_KEYS[i], want[i]);
            }
        }
    }

    private void releaseStick() {
        stickPointer = -1;
        updateStick(stickX, stickY);
        stickX = knobX = stickHomeX;
        stickY = knobY = stickHomeY;
    }

    private void releaseAll() {
        for (Button b : buttons) if (b.pointer >= 0) release(b);
        pointerButton.clear();
        if (stickPointer >= 0) releaseStick();
        lookPointer = -1;
        wheelOpen = false;
        wheelPointer = wheelPick = -1;
    }

    /** Menus and dialogues show one small button in the bottom left corner, 0 "...". It opens a row to its right: 1 the
     *  gear, 2 right click, 3 Esc, 4 the over-the-shoulder camera (F3), for a game that starts or was saved with the
     *  view from above, 5 ABC. */
    private boolean onSide(int i, float x, float y) {
        return (i == 0 || moreOpen) && Math.hypot(x - (kbX + SIDE_STEP * i * density), y - kbY) <= KB_R * density * 1.15f;
    }

    private void setKeyboard(boolean on) {
        kbOn = on;
        nativeTextInput(on);
        invalidate();
    }

    // ---- layout editor touch ----
    private void editTouch(MotionEvent e, int action, int id, float x, float y) {
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                if (dragPointer >= 0) break;
                if (doneRect.contains(x, y)) {
                    finishEditing();
                    buzz();
                    break;
                }
                if (resetRect.contains(x, y)) {
                    resetLayout();
                    buzz();
                    break;
                }
                if ((selected != null || selectedStick) && (smallerRect.contains(x, y) || biggerRect.contains(x, y))) {
                    float step = biggerRect.contains(x, y) ? 0.1f : -0.1f;
                    if (selected != null) selected.size = Math.max(0.6f, Math.min(2f, selected.size + step));
                    else stickSize = Math.max(0.6f, Math.min(2f, stickSize + step));
                    float sx = stickHomeX, sy = stickHomeY;
                    onSizeChanged(getWidth(), getHeight(), 0, 0);
                    if (stickCustomX < 0) {  // keep a stick that was not moved where it is drawn
                        stickHomeX = stickX = knobX = sx;
                        stickHomeY = stickY = knobY = sy;
                    }
                    buzz();
                    break;
                }
                for (Button b : buttons) {
                    if (b.hit(x, y)) {
                        dragButton = b;
                        dragDx = b.cx - x;
                        dragDy = b.cy - y;
                        break;
                    }
                }
                if (dragButton == null) {
                    float dx = x - stickHomeX, dy = y - stickHomeY;
                    if (dx * dx + dy * dy <= stickR * stickR) {
                        dragStick = true;
                        dragDx = stickHomeX - x;
                        dragDy = stickHomeY - y;
                    }
                }
                if (dragButton != null || dragStick) {
                    dragPointer = id;
                    selected = dragButton;
                    selectedStick = dragStick;
                    buzz();
                }
                break;
            case MotionEvent.ACTION_MOVE: {
                int i = e.findPointerIndex(dragPointer);
                if (i < 0) break;
                float w = getWidth(), h = getHeight();
                float nx = Math.max(0, Math.min(w, e.getX(i) + dragDx));
                float ny = Math.max(0, Math.min(h, e.getY(i) + dragDy));
                if (dragButton != null) {
                    dragButton.cx = nx;
                    dragButton.cy = ny;
                    dragButton.customX = nx / w;
                    dragButton.customY = ny / h;
                } else if (dragStick) {
                    stickHomeX = stickX = knobX = nx;
                    stickHomeY = stickY = knobY = ny;
                    stickCustomX = nx / w;
                    stickCustomY = ny / h;
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL:
                if (action == MotionEvent.ACTION_CANCEL || id == dragPointer) {
                    dragPointer = -1;
                    dragButton = null;
                    dragStick = false;
                }
                break;
            default:
                break;
        }
    }

    /** The gear is drawn small in menus; its target is at least 44 dp. */
    private boolean onGear(float x, float y) {
        float half = Math.max(gearRect.width() / 2, 22 * density);
        return !gearRect.isEmpty() && Math.abs(x - gearRect.centerX()) <= half && Math.abs(y - gearRect.centerY()) <= half;
    }

    /** The phone's back button: closes what the overlay has open, else the game's Esc, held long enough to be read. */
    void back() {
        if (helpOpen) closeHelp();
        else if (panelOpen) panelOpen = false;
        else if (editing) finishEditing();
        else if (wheelOpen) closeWheel(-1);
        else tapKey(K_PAUSE);
        invalidate();
    }

    private void finishEditing() {
        saveLayout();
        editing = false;
        moreOpen = false;
        dragPointer = -1;
        dragButton = null;
        dragStick = false;
        placeGear();
    }

    // ---- touch ----
    @Override
    public boolean onTouchEvent(MotionEvent e) {
        int action = e.getActionMasked(), index = e.getActionIndex(), id = e.getPointerId(index);
        float x = e.getX(index), y = e.getY(index);
        if (helpOpen) {  // one tap closes it; a finger that was already down does not
            if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) helpPointer = id;
            else if ((action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) && id == helpPointer) closeHelp();
            return true;
        }
        if (panelOpen) {
            if (action == MotionEvent.ACTION_UP) panelTap(x, y);
            invalidate();
            return true;
        }
        if (editing) {
            editTouch(e, action, id, x, y);
            invalidate();
            return true;
        }
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_CANCEL) gearPointer = -1;
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            if (onGear(x, y)) {
                gearPointer = id;
                return true;
            }
        } else if ((action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) && id == gearPointer) {
            gearPointer = -1;
            if (onGear(x, y)) {
                releaseAll();
                panelOpen = true;
                buzz();
                invalidate();
            }
            return true;
        }
        if (ui) {  // SDL sees the touch: mouse at the finger, except the keyboard button
            if (action == MotionEvent.ACTION_DOWN) {
                if (paused && !ourPause && resumeRect.contains(x, y)) {
                    tapKey(KeyEvent.KEYCODE_SPACE);
                    buzz();
                    return true;
                }
                if (onSide(0, x, y)) {
                    moreOpen = !moreOpen;
                    rightTap = false;
                    placeGear();
                    buzz();
                    invalidate();
                    return true;
                }
                if (onSide(5, x, y)) {
                    setKeyboard(true);  // the keyboard covers this row: it closes with its own button
                    return true;
                }
                if (onSide(2, x, y)) {
                    rightTap = !rightTap;
                    buzz();
                    invalidate();
                    return true;
                }
                if (onSide(3, x, y)) {
                    tap(K_PAUSE);
                    buzz();
                    return true;
                }
                if (onSide(4, x, y)) {
                    tap(KeyEvent.KEYCODE_F3);
                    buzz();
                    return true;
                }
                if (rightTap) {  // the game finds what is under the cursor a frame later, so the press waits
                    rightTap = false;
                    nativePoint(Math.round(x), Math.round(y));
                    postDelayed(() -> nativeMouse(MOUSE_R, true), 80);
                    postDelayed(() -> nativeMouse(MOUSE_R, false), 180);
                    invalidate();
                    return true;
                }
            }
            return false;
        }
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                if (wheelOpen && wheelPointer < 0) {  // opened by a tap: this touch picks, or closes it
                    boolean onWheel = Math.hypot(x - wheelX, y - wheelY) <= (WHEEL_R + WHEEL_ITEM * 1.4f) * unit;
                    closeWheel(onWheel ? wheelAt(x, y) : -1);
                    if (onWheel) {
                        invalidate();
                        return true;
                    }
                }
                Button hit = null;
                for (Button b : buttons) {
                    if (visible(b) && b.pointer < 0 && b.hit(x, y)) {
                        hit = b;
                        break;
                    }
                }
                if (hit != null) {
                    press(hit, id);
                    if (isWheel(hit)) {
                        wheelDownX = x;
                        wheelDownY = y;
                    }
                    // The thumb that attacks or casts also turns the camera.
                    if (hit.right && !isWheel(hit) && lookPointer < 0) startLook(id, x, y);
                } else if (x < getWidth() * MOVE_AREA && y > getHeight() * 0.25f) {
                    if (stickPointer < 0) {
                        stickPointer = id;
                        stickX = x;  // the stick centres where the thumb lands
                        stickY = y;
                        updateStick(x, y);
                    }
                } else if (lookPointer < 0) {
                    startLook(id, x, y);
                }
                invalidate();
                return true;
            }
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < e.getPointerCount(); i++) {
                    int pid = e.getPointerId(i);
                    float px = e.getX(i), py = e.getY(i);
                    if (pid == stickPointer) {
                        updateStick(px, py);
                    } else if (pid == wheelPointer) {
                        if (Math.hypot(px - wheelDownX, py - wheelDownY) > SLOP * density) wheelMoved = true;
                        wheelPick = wheelMoved ? wheelAt(px, py) : -1;
                    } else if (pid == lookPointer) {
                        if (!lookMoved) {
                            if (Math.hypot(px - lookX, py - lookY) < SLOP * density) continue;
                            lookMoved = true;
                            lookX = px;  // no jump by the slop
                            lookY = py;
                        }
                        float fx = (px - lookX) * camGain + lookRestX, fy = (py - lookY) * camGain * (invertY ? -1 : 1) + lookRestY;
                        int ix = Math.round(fx), iy = Math.round(fy);
                        lookRestX = fx - ix;
                        lookRestY = fy - iy;
                        if (ix != 0 || iy != 0) nativeCameraDrag(ix, iy);
                        lookX = px;
                        lookY = py;
                    }
                }
                invalidate();
                return true;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL:
                if (action == MotionEvent.ACTION_CANCEL) {
                    releaseAll();
                } else if (pointerButton.containsKey(id)) {
                    release(pointerButton.get(id));
                    if (id == lookPointer) lookPointer = -1;
                    if (id == wheelPointer) {
                        if (wheelMoved) closeWheel(wheelPick);
                        else wheelPointer = -1;  // a tap: stays open for the next one
                    }
                } else if (id == stickPointer) {
                    releaseStick();
                } else if (id == lookPointer) {
                    lookPointer = -1;
                    if (!lookMoved && SystemClock.uptimeMillis() - lookDownAt < TAP_MS) {
                        nativeMouse(MOUSE_L, true);  // the native side holds it long enough for the game to see
                        nativeMouse(MOUSE_L, false);
                    }
                }
                invalidate();
                return true;
            default:
                return true;
        }
    }

    // ---- settings panel ----
    private void panelTap(float x, float y) {
        boolean confirmed = confirmDefaults;
        confirmDefaults = false;
        if (closeRect.contains(x, y) || !panel.contains(x, y)) {
            panelOpen = false;
            return;
        }
        if (defaultsRect.contains(x, y)) {
            if (confirmed) restoreDefaults();
            else confirmDefaults = true;
            buzz();
            return;
        }
        if (restartNeeded && restartRect.contains(x, y)) {
            restartApp();
            return;
        }
        if (helpRect.contains(x, y)) {
            panelOpen = false;
            helpOpen = true;
            buzz();
            return;
        }
        if (layoutRect.contains(x, y)) {
            startEditing();
            return;
        }
        if (logsRect.contains(x, y)) {
            LogSender.send(getContext());
            return;
        }
        if (supportRect.contains(x, y)) {
            SetupActivity.openSupport(getContext());
            return;
        }
        for (int t = 0; t < tabRects.length; t++) {
            if (tabRects[t] != null && tabRects[t].contains(x, y)) {
                panelTab = t;
                buzz();
                return;
            }
        }
        for (int i = 0; i < settings.length; i++) {
            int delta = leftArrows[i].contains(x, y) ? -1 : rightArrows[i].contains(x, y) ? 1 : 0;
            if (rowRects[i].contains(x, y)) hint = i;
            if (delta == 0) continue;
            hint = i;
            Setting s = settings[i];
            do {
                s.index = (s.index + delta + s.values.length) % s.values.length;
            } while (i == S_VKDRV && s.value() == 2 && !new File("/dev/kgsl-3d0").exists());
            prefs.edit().putInt("s_" + s.key, s.index).apply();
            if (i == S_VKDRV) {
                prefs.edit().putInt("gpu_driver", s.value() == 3 ? 1 : 0).apply();
                if (s.value() == 3 && getContext() instanceof GameActivity && ((GameActivity) getContext()).customDriver() == null) {
                    ((GameActivity) getContext()).pickDriver();
                }
            }
            buzz();
            changed(i);
            return;
        }
    }

    private void changed(int i) {
        Setting s = settings[i];
        if (s.key.equals("fps_limit")) {
            nativeSetFpsLimit(s.value());
            if (getContext() instanceof GameActivity) ((GameActivity) getContext()).pickRefreshRate();
        } else if (s.restart) restartNeeded = true;
        if (s.engine) writeEngineSettings();
        if (i == S_LANG) {
            prefs.edit().putInt("ui_lang", s.value()).apply();
            Lang.initLang(getContext());
        }
        applyUiSettings();
    }

    /** Everything in the panel as on a new install; the button layout has its own Reset in the editor. */
    private void restoreDefaults() {
        for (int i = 0; i < settings.length; i++) {
            Setting s = settings[i];
            if (s.index == s.def) continue;
            s.index = s.def;
            prefs.edit().putInt("s_" + s.key, s.def).apply();
            if (i == S_VKDRV) prefs.edit().putInt("gpu_driver", 0).apply();
            changed(i);
        }
    }

    /**
     * Older versions wrote "fps_limit = 0" along with any other setting while the player never chose a limit; dropped,
     * so that the default applies. Runs before the engine reads the ini.
     */
    private void forgetUnchosenFpsLimit() {
        File dir = getContext().getExternalFilesDir(null);
        if (dir == null) return;
        File ini = new File(dir, "witcherre.ini");
        try {
            if (!ini.exists()) return;
            String text = new String(Files.readAllBytes(ini.toPath()), StandardCharsets.UTF_8);
            String kept = text.replace("fps_limit = 0\n", "");
            if (kept.equals(text)) return;
            try (FileWriter w = new FileWriter(ini)) {
                w.write(kept);
            }
        } catch (Exception ignored) {
            // the engine keeps the old value
        }
    }

    /** Rewrites the engine keys in witcherre.ini (next to game/), keeping every other line; Auto = no line (tier default). */
    private void writeEngineSettings() {
        File dir = getContext().getExternalFilesDir(null);
        if (dir == null) return;
        File ini = new File(dir, "witcherre.ini");
        StringBuilder out = new StringBuilder();
        try {
            if (ini.exists()) {
                for (String line : new String(Files.readAllBytes(ini.toPath()), StandardCharsets.UTF_8).split("\n")) {
                    String k = line.split("=", 2)[0].trim();
                    boolean ours = false;
                    for (Setting s : settings) ours |= s.engine && s.key.equals(k);
                    if (!ours && !line.trim().isEmpty()) out.append(line).append('\n');
                }
            }
            for (Setting s : settings) {
                if (!s.engine || s.value() < 0) continue;
                String v = s.key.equals("vulkan_driver") ? new String[] {"auto", "system", "turnip", "auto"}[s.value()] : "" + s.value();
                out.append(s.key).append(" = ").append(v).append('\n');
            }
            try (FileWriter w = new FileWriter(ini)) {
                w.write(out.toString());
            }
        } catch (Exception ignored) {
            // the engine keeps its previous values
        }
    }

    private void restartApp() {
        Context ctx = getContext();
        PendingIntent pi = PendingIntent.getActivity(ctx, 0, new Intent(ctx, GameActivity.class),
                PendingIntent.FLAG_CANCEL_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        AlarmManager am = (AlarmManager) ctx.getSystemService(Context.ALARM_SERVICE);
        if (am != null) am.set(AlarmManager.RTC, System.currentTimeMillis() + 400, pi);
        if (ctx instanceof Activity) ((Activity) ctx).finishAffinity();
        System.exit(0);
    }

    // ---- drawing ----
    /** Bracket corners around a rectangle. */
    private void brackets(Canvas c, RectF r, float len, Paint p) {
        c.drawLine(r.left, r.top, r.left + len, r.top, p);
        c.drawLine(r.left, r.top, r.left, r.top + len, p);
        c.drawLine(r.right, r.top, r.right - len, r.top, p);
        c.drawLine(r.right, r.top, r.right, r.top + len, p);
        c.drawLine(r.left, r.bottom, r.left + len, r.bottom, p);
        c.drawLine(r.left, r.bottom, r.left, r.bottom - len, p);
        c.drawLine(r.right, r.bottom, r.right - len, r.bottom, p);
        c.drawLine(r.right, r.bottom, r.right, r.bottom - len, p);
    }

    /** The HUD disc: translucent dark, bronze rim with a soft glow, faint inner bevel. */
    private void disc(Canvas c, float x, float y, float r, boolean down) {
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(alpha(down ? 0xb0d9822b : 0x99000000 | (SLATE & 0xffffff), 1f));
        c.drawCircle(x, y, r, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(3.2f * density);
        edge.setColor(alpha(0x33e0a050, 1f));
        c.drawCircle(x, y, r + 0.8f * density, edge);
        edge.setStrokeWidth(1.6f * density);
        edge.setColor(alpha(down ? PALE : RIM, 1f));
        c.drawCircle(x, y, r, edge);
        edge.setStrokeWidth(0.8f * density);
        edge.setColor(alpha(0x40e0a050, 1f));
        c.drawCircle(x, y, r * 0.84f, edge);
    }

    private void drawButton(Canvas c, Button b) {
        boolean down = b.pointer >= 0 || (b.key == 0 && b.mouse == 0 && moreOpen);
        float x = b.cx, y = b.cy;
        if (comboLit && b.mouse == MOUSE_L) {  // full strength whatever the opacity setting
            fill.setStyle(Paint.Style.FILL);
            fill.setColor(0xe0f08a20);
            c.drawCircle(x, y, b.r * 1.2f, fill);
            edge.setStyle(Paint.Style.STROKE);
            edge.setStrokeWidth(5 * density);
            edge.setColor(0xfffff0c0);
            c.drawCircle(x, y, b.r * 1.2f, edge);
            drawIcon(c, b.icon, x, y, b.r * 0.6f, 0xffffffff);
            return;
        }
        disc(c, x, y, b.r, down);
        if ("txt".equals(b.icon)) {  // a word instead of a picture
            text.setTextSize(b.r * 0.42f);
            text.setColor(alpha(down ? 0xffffffff : TXT, 1f));
            String s = loc(b.label);
            float w = text.measureText(s), room = b.r * 1.5f;
            if (w > room) text.setTextSize(text.getTextSize() * room / w);
            c.drawText(s, x, y + text.getTextSize() * 0.35f, text);
        } else {
            drawIcon(c, b.icon, x, y, b.r * 0.46f, down ? 0xffffffff : TXT);
            if (showLabels) {  // the button's name under it
                text.setTextSize(Math.max(8 * density, b.r * 0.34f));
                text.setColor(alpha(PALE, 0.95f));
                text.setShadowLayer(2 * density, 0, 0, 0xff0a0705);
                c.drawText(loc(b.label), x, y + b.r + text.getTextSize(), text);
                text.clearShadowLayer();
            }
        }
    }

    // Line icons in a box of +-s around (x, y).
    private void drawIcon(Canvas c, String icon, float x, float y, float s, int color) {
        Paint p = edge;
        p.setColor(alpha(color, 1f));
        p.setStrokeWidth(Math.max(1.5f * density, s * 0.16f));
        p.setStrokeCap(Paint.Cap.ROUND);
        p.setStrokeJoin(Paint.Join.ROUND);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(alpha(color, 1f));
        ip.reset();
        switch (icon) {
            case "pause":
                c.drawRect(x - s * 0.6f, y - s * 0.7f, x - s * 0.2f, y + s * 0.7f, fill);
                c.drawRect(x + s * 0.2f, y - s * 0.7f, x + s * 0.6f, y + s * 0.7f, fill);
                break;
            case "map":
                ip.moveTo(x - s, y - s * 0.6f);
                ip.lineTo(x - s * 0.33f, y - s * 0.85f);
                ip.lineTo(x + s * 0.33f, y - s * 0.6f);
                ip.lineTo(x + s, y - s * 0.85f);
                ip.lineTo(x + s, y + s * 0.6f);
                ip.lineTo(x + s * 0.33f, y + s * 0.85f);
                ip.lineTo(x - s * 0.33f, y + s * 0.6f);
                ip.lineTo(x - s, y + s * 0.85f);
                ip.close();
                c.drawPath(ip, p);
                c.drawLine(x - s * 0.33f, y - s * 0.85f, x - s * 0.33f, y + s * 0.6f, p);
                c.drawLine(x + s * 0.33f, y - s * 0.6f, x + s * 0.33f, y + s * 0.85f, p);
                break;
            case "more":
                for (int i = -1; i <= 1; i++) c.drawCircle(x + i * s * 0.6f, y, s * 0.17f, fill);
                break;
            case "menu":
                for (int i = -1; i <= 1; i++) c.drawLine(x - s * 0.75f, y + i * s * 0.55f, x + s * 0.75f, y + i * s * 0.55f, p);
                break;
            case "sword": case "steel": case "silver": case "strong": case "fast": {
                // blade up right, guard, grip; silver is hollow, a strong blow has a heavy blade, a fast one speed lines
                float bw = icon.equals("strong") ? 0.42f : 0.26f;
                p.setStrokeWidth(s * bw);
                c.drawLine(x - s * 0.35f, y + s * 0.35f, x + s * 0.85f, y - s * 0.85f, p);
                if (icon.equals("silver")) {
                    p.setStrokeWidth(s * 0.1f);
                    p.setColor(alpha(INK, 1f));
                    c.drawLine(x - s * 0.3f, y + s * 0.3f, x + s * 0.8f, y - s * 0.8f, p);
                    p.setColor(alpha(color, 1f));
                }
                p.setStrokeWidth(Math.max(1.5f * density, s * 0.16f));
                c.drawLine(x - s * 0.75f, y, x, y + s * 0.75f, p);
                c.drawLine(x - s * 0.4f, y + s * 0.4f, x - s * 0.9f, y + s * 0.9f, p);
                if (icon.equals("fast")) {
                    c.drawLine(x - s * 0.9f, y - s * 0.75f, x - s * 0.1f, y - s * 0.75f, p);
                    c.drawLine(x - s * 0.95f, y - s * 0.4f, x - s * 0.4f, y - s * 0.4f, p);
                }
                break;
            }
            case "group":  // a blow all around
                ir.set(x - s * 0.8f, y - s * 0.8f, x + s * 0.8f, y + s * 0.8f);
                for (int i = 0; i < 3; i++) c.drawArc(ir, i * 120 - 80, 80, false, p);
                c.drawCircle(x, y, s * 0.22f, fill);
                break;
            case "sign":  // a triangle with a flame of power inside
                ip.moveTo(x, y - s * 0.9f);
                ip.lineTo(x + s * 0.9f, y + s * 0.7f);
                ip.lineTo(x - s * 0.9f, y + s * 0.7f);
                ip.close();
                c.drawPath(ip, p);
                c.drawCircle(x, y + s * 0.2f, s * 0.24f, fill);
                break;
            case "wheel":  // eight dots in a ring
                p.setStyle(Paint.Style.FILL);
                for (int i = 0; i < 8; i++) c.drawCircle(x + s * (float) Math.sin(i * Math.PI / 4), y - s * (float) Math.cos(i * Math.PI / 4), s * 0.2f, p);
                p.setStyle(Paint.Style.STROKE);
                break;
            case "dodge":  // two chevrons
                for (int i = 0; i < 2; i++) {
                    float o = (i - 0.5f) * s * 0.7f;
                    ip.moveTo(x + o + s * 0.3f, y - s * 0.6f);
                    ip.lineTo(x + o - s * 0.3f, y);
                    ip.lineTo(x + o + s * 0.3f, y + s * 0.6f);
                }
                c.drawPath(ip, p);
                break;
            case "bag":
                ir.set(x - s * 0.75f, y - s * 0.3f, x + s * 0.75f, y + s * 0.85f);
                c.drawRoundRect(ir, s * 0.25f, s * 0.25f, p);
                ir.set(x - s * 0.4f, y - s * 0.85f, x + s * 0.4f, y + s * 0.2f);
                c.drawArc(ir, 180, 180, false, p);
                break;
            case "book":
                c.drawLine(x, y - s * 0.6f, x, y + s * 0.75f, p);
                ip.moveTo(x, y - s * 0.6f);
                ip.quadTo(x - s * 0.5f, y - s * 0.95f, x - s * 0.95f, y - s * 0.65f);
                ip.lineTo(x - s * 0.95f, y + s * 0.65f);
                ip.quadTo(x - s * 0.5f, y + s * 0.4f, x, y + s * 0.75f);
                ip.quadTo(x + s * 0.5f, y + s * 0.4f, x + s * 0.95f, y + s * 0.65f);
                ip.lineTo(x + s * 0.95f, y - s * 0.65f);
                ip.quadTo(x + s * 0.5f, y - s * 0.95f, x, y - s * 0.6f);
                c.drawPath(ip, p);
                break;
            case "hero":
                c.drawCircle(x, y - s * 0.45f, s * 0.38f, p);
                ir.set(x - s * 0.8f, y + s * 0.15f, x + s * 0.8f, y + s * 1.5f);
                c.drawArc(ir, 180, 180, false, p);
                break;
            case "flask":
                ip.moveTo(x - s * 0.25f, y - s * 0.85f);
                ip.lineTo(x - s * 0.25f, y - s * 0.2f);
                ip.lineTo(x - s * 0.8f, y + s * 0.8f);
                ip.lineTo(x + s * 0.8f, y + s * 0.8f);
                ip.lineTo(x + s * 0.25f, y - s * 0.2f);
                ip.lineTo(x + s * 0.25f, y - s * 0.85f);
                c.drawPath(ip, p);
                c.drawLine(x - s * 0.5f, y + s * 0.3f, x + s * 0.5f, y + s * 0.3f, p);
                break;
            default:
                break;
        }
        p.setStrokeCap(Paint.Cap.BUTT);
        p.setStrokeJoin(Paint.Join.MITER);
    }


    private void drawWheel(Canvas c) {
        float u = unit;
        for (int i = 0; i < wheel.length; i++) {
            double t = Math.toRadians(360.0 * i / wheel.length);
            float x = wheelX + (float) Math.sin(t) * WHEEL_R * u, y = wheelY - (float) Math.cos(t) * WHEEL_R * u;
            disc(c, x, y, WHEEL_ITEM * u, i == wheelPick);
            text.setTextSize((wheel == FIGHT ? 9 : 11.5f) * u);
            text.setColor(alpha(i == wheelPick ? 0xffffffff : TXT, 1f));
            c.drawText(loc(wheel[i]), x, y + text.getTextSize() * 0.35f, text);
        }
    }

    private void drawStick(Canvas c) {
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(alpha(0x662a2118, 1f));
        c.drawCircle(stickX, stickY, stickR, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(1.6f * density);
        edge.setColor(alpha(RIM, stickPointer >= 0 ? 0.95f : 0.7f));
        c.drawCircle(stickX, stickY, stickR, edge);
        for (int i = 0; i < 12; i++) {  // tick marks every 30 degrees, longer on the four directions
            double an = Math.PI / 6 * i;
            float in = stickR * (i % 3 == 0 ? 0.80f : 0.88f);
            c.drawLine(stickX + (float) Math.cos(an) * in, stickY + (float) Math.sin(an) * in,
                    stickX + (float) Math.cos(an) * stickR, stickY + (float) Math.sin(an) * stickR, edge);
        }
        fill.setColor(alpha(stickPointer >= 0 ? 0x90d9822b : 0x806b4a20, 1f));
        c.drawCircle(knobX, knobY, stickR * 0.4f, fill);
        edge.setColor(alpha(PALE, 1f));
        c.drawCircle(knobX, knobY, stickR * 0.4f, edge);
    }

    private void drawPill(Canvas c, RectF r, String label, boolean hot) {
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(hot ? 0xffd9822b : 0xff2a2118);
        c.drawRoundRect(r, r.height() / 2, r.height() / 2, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(1.5f * density);
        edge.setColor(hot ? 0xffe8c583 : 0xb3d9822b);
        c.drawRoundRect(r, r.height() / 2, r.height() / 2, edge);
        text.setTextSize(12 * density);
        text.setColor(0xffffffff);
        drawFit(c, label, r.centerX(), r.centerY() + 4 * density, r.width() - 12 * density);
    }

    private void drawGear(Canvas c) {
        float cx = gearRect.centerX(), cy = gearRect.centerY(), r = gearRect.width() * 0.27f;
        disc(c, cx, cy, gearRect.width() / 2, false);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(r * 0.62f);
        edge.setStrokeCap(Paint.Cap.BUTT);
        edge.setColor(alpha(PALE, 1f));
        for (int i = 0; i < 8; i++) {  // teeth
            double an = Math.PI / 4 * i;
            c.drawLine(cx + (float) Math.cos(an) * r * 1.05f, cy + (float) Math.sin(an) * r * 1.05f,
                    cx + (float) Math.cos(an) * r * 1.5f, cy + (float) Math.sin(an) * r * 1.5f, edge);
        }
        edge.setStrokeWidth(r * 0.38f);
        c.drawCircle(cx, cy, r, edge);
        edge.setStrokeWidth(r * 0.3f);
        edge.setColor(alpha(TXT, 1f));
        c.drawCircle(cx, cy, r * 0.38f, edge);
    }

    private void drawPerf(Canvas c) {
        String line;
        float fps;
        try {
            fps = nativeFps();
            line = String.format("%.0f FPS  %.1f MS  %d MB", fps, nativeFrameMs(), nativeMemoryMiB());
        } catch (UnsatisfiedLinkError e) {
            return;
        }
        // bottom centre: the HUD has the top left, the thumbs the bottom corners
        text.setTextSize(11 * density);
        text.setColor(fps >= 50 ? 0xffffe2b0 : fps >= 28 ? 0xffffd060 : 0xffff7a6a);
        text.setShadowLayer(2 * density, 0, 0, 0xff0a0705);
        c.drawText(line, getWidth() / 2f, getHeight() - 5 * density, text);
        text.clearShadowLayer();
    }

    private String version() {
        try {
            Context x = getContext();
            return x.getPackageManager().getPackageInfo(x.getPackageName(), 0).versionName;
        } catch (Exception e) {
            return "";
        }
    }

    private void drawPanel(Canvas c) {
        c.drawColor(0x99000000);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(0xf017110b);
        c.drawRoundRect(panel, 14 * density, 14 * density, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(2 * density);
        edge.setColor(ACCENT);
        c.drawRoundRect(panel, 14 * density, 14 * density, edge);
        edge.setStrokeWidth(2 * density);
        edge.setColor(0xffe8c583);
        brackets(c, panel, 22 * density, edge);
        float pad = 22 * density;
        text.setTextSize(20 * density);
        text.setColor(ACCENT);
        c.drawText(Lang.tr("SETTINGS", "НАСТРОЙКИ", "НАЛАШТУВАННЯ"), panel.centerX(), panel.top + 30 * density, text);
        text.setTextSize(10 * density);
        text.setColor(MUTED);
        c.drawText(version(), panel.centerX(), panel.top + 45 * density, text);
        text.setTextSize(20 * density);
        text.setTextSize(10 * density);
        text.setColor(MUTED);
        text.setTextAlign(Paint.Align.LEFT);
        c.drawText(SetupActivity.CREDIT, panel.left + pad, panel.top + 34 * density, text);
        text.setTextAlign(Paint.Align.RIGHT);
        text.setColor(0xffe0a050);
        c.drawText(SetupActivity.CREDIT_URL, panel.right - pad, panel.top + 34 * density, text);
        supportRect.set(panel.right - pad - text.measureText(SetupActivity.CREDIT_URL) - 8 * density, panel.top + 14 * density,
                panel.right - pad + 8 * density, panel.top + 44 * density);
        // tabs
        text.setTextAlign(Paint.Align.CENTER);
        text.setTextSize(14 * density);
        float tabTop = panel.top + 50 * density, tabH = 32 * density;
        float tabW = (panel.width() - pad * 2) / TABS.length;
        for (int t = 0; t < TABS.length; t++) {
            RectF r = new RectF(panel.left + pad + t * tabW, tabTop, panel.left + pad + (t + 1) * tabW, tabTop + tabH);
            tabRects[t] = new RectF(r.left, r.top - 6 * density, r.right, r.bottom + 6 * density);  // 44 dp to hit
            boolean on = t == panelTab;
            text.setColor(on ? 0xffffffff : MUTED);
            c.drawText(loc(TAB_NAMES[t]), r.centerX(), r.centerY() + 5 * density, text);
            edge.setStrokeWidth((on ? 2.5f : 0.6f) * density);
            edge.setColor(on ? ACCENT : 0x40ffffff);
            c.drawLine(r.left + 4 * density, r.bottom, r.right - 4 * density, r.bottom, edge);
        }
        // the tab's settings in two columns
        int[] shown = TABS[panelTab];
        int rows = Math.max(2, (shown.length + 1) / 2);
        float top = tabTop + tabH + 8 * density;
        float rowH = Math.min(52 * density, (panel.bottom - 84 * density - top) / rows);
        float colW = (panel.width() - pad * 3) / 2;
        for (RectF r : leftArrows) r.setEmpty();
        for (RectF r : rightArrows) r.setEmpty();
        for (RectF r : rowRects) r.setEmpty();
        text.setTextSize(Math.min(15 * density, rowH * 0.42f));
        for (int k = 0; k < shown.length; k++) {
            int i = shown[k];
            Setting s = settings[i];
            float colLeft = panel.left + pad + (k / rows) * (colW + pad), colRight = colLeft + colW;
            float y = top + rowH * (k % rows) + rowH / 2;
            rowRects[i].set(colLeft, y - rowH / 2, colRight, y + rowH / 2);
            text.setTextAlign(Paint.Align.LEFT);
            text.setColor(0xffe0e0e0);
            String label = loc(s.label) + (s.restart ? " *" : "");
            drawFit(c, label, colLeft, y + 5 * density, colW - 128 * density);  // up to the "<"
            float vx = colRight - 62 * density;
            leftArrows[i].set(vx - 76 * density, y - rowH / 2, vx - 32 * density, y + rowH / 2);
            rightArrows[i].set(vx + 32 * density, y - rowH / 2, vx + 76 * density, y + rowH / 2);
            text.setTextAlign(Paint.Align.CENTER);
            text.setColor(ACCENT);
            c.drawText("<", leftArrows[i].centerX(), y + 5 * density, text);
            c.drawText(">", rightArrows[i].centerX(), y + 5 * density, text);
            text.setColor(0xffffffff);
            String shownValue = loc(s.names[s.index]);
            drawFit(c, shownValue, vx, y + 5 * density, 60 * density);  // between the arrows
            edge.setStrokeWidth(0.6f * density);
            edge.setColor(0x40ffffff);
            c.drawLine(colLeft, y + rowH / 2, colRight, y + rowH / 2, edge);
        }
        text.setTextAlign(Paint.Align.CENTER);
        helpRect.setEmpty();
        if (TABS[panelTab][0] == S_CAM) {  // Controls: the free cell at the end of the second column
            float cx = panel.right - pad - colW / 2, cy = top + rowH * (rows - 0.5f);
            helpRect.set(cx - 90 * density, cy - 17 * density, cx + 90 * density, cy + 17 * density);
            drawPill(c, helpRect, Lang.tr("HOW TO PLAY", "КАК ИГРАТЬ", "ЯК ГРАТИ"), false);
        }
        float by = panel.bottom - 30 * density, gap = 8 * density, ph = 22 * density;
        float pillW = Math.min(140 * density, (panel.width() - gap * 6) / 5);
        float x0 = panel.centerX() - pillW * 2.5f - gap * 2;
        if (hint >= 0) {
            text.setTextSize(12 * density);
            text.setColor(PALE);
            drawFit(c, loc(HINTS[hint]), panel.centerX(), by - ph - 8 * density, panel.width() - pad * 2);
        }
        defaultsRect.set(x0 + (pillW + gap) * 4, by - ph, x0 + (pillW + gap) * 4 + pillW, by + ph);
        drawPill(c, defaultsRect, confirmDefaults ? Lang.tr("TAP AGAIN", "ЕЩЁ РАЗ", "ЩЕ РАЗ")
                : Lang.tr("DEFAULTS", "СБРОС", "СКИНУТИ"), confirmDefaults);
        layoutRect.set(x0, by - ph, x0 + pillW, by + ph);
        drawPill(c, layoutRect, Lang.tr("LAYOUT", "РАСКЛАДКА", "РОЗКЛАДКА"), false);
        logsRect.set(x0 + pillW + gap, by - ph, x0 + pillW * 2 + gap, by + ph);
        drawPill(c, logsRect, Lang.tr("SEND LOGS", "ОТПРАВИТЬ ЛОГИ", "НАДІСЛАТИ ЛОГИ"), false);
        restartRect.set(x0 + (pillW + gap) * 2, by - ph, x0 + (pillW + gap) * 2 + pillW, by + ph);
        if (restartNeeded) {
            drawPill(c, restartRect, Lang.tr("RESTART", "ПЕРЕЗАПУСК", "ПЕРЕЗАПУСК"), true);
        } else {
            text.setTextSize(10 * density);
            text.setColor(MUTED);
            drawFit(c, Lang.tr("* applies after a restart", "* после перезапуска", "* після перезапуску"),
                    restartRect.centerX(), by + 4 * density, pillW);
        }
        closeRect.set(x0 + (pillW + gap) * 3, by - ph, x0 + (pillW + gap) * 3 + pillW, by + ph);
        drawPill(c, closeRect, Lang.tr("CLOSE", "ЗАКРЫТЬ", "ЗАКРИТИ"), false);
    }

    private static final String[] HELP = {  // the words of the button and wheel labels
            "Draw a sword in the Fight wheel: Steel for people, Silver for monsters."
                    + "|Меч - в колесе «Бой»: Стальной против людей, Серебро против чудовищ."
                    + "|Меч - у колесі «Бій»: Сталевий проти людей, Срібло проти чудовиськ.",
            "Turn the camera: put the centre dot on the enemy (his name shows), tap Attack once."
                    + "|Наведите точку в центре на врага (появится его имя) и нажмите «Удар» один раз."
                    + "|Наведіть точку в центрі на ворога (з'явиться його ім'я) та натисніть «Удар» один раз.",
            "When Attack lights up (not on Hard), tap again: the combo goes on. Tapping early breaks it."
                    + "|Когда «Удар» загорится (не на высокой сложности), нажмите снова: серия продолжится. Раньше - сорвётся."
                    + "|Коли «Удар» засвітиться (не на високій складності), натисніть знову: серія триватиме. Раніше - зірветься.",
            "Styles: Strong - armoured, slow foes; Fast - quick ones; Group - several at once."
                    + "|Стили: Силовой - бронированные и медленные, Быстрый - шустрые, Групповой - несколько."
                    + "|Стилі: Силовий - броньовані й повільні, Швидкий - прудкі, Груповий - кілька.",
            "Dodge: tap Dodge; the stick sets the direction."
                    + "|Уворот: кнопка «Уворот», направление задаёт стик."
                    + "|Ухил: кнопка «Ухил», напрямок задає стік.",
            "Sign: choose it in the Wheel, then tap Sign."
                    + "|Знак: выберите в колесе «Знаки», затем нажмите «Знак»."
                    + "|Знак: виберіть у колесі «Знаки», потім натисніть «Знак».",
            "Pause stops time: think and give orders."
                    + "|«Пауза» останавливает время: обдумайте и отдайте приказы."
                    + "|«Пауза» зупиняє час: обдумайте й віддайте накази."};

    private void closeHelp() {
        helpOpen = false;
        helpPointer = -1;
        prefs.edit().putBoolean("help_seen", true).apply();
        invalidate();
    }

    private void drawHelp(Canvas c) {
        c.drawColor(0x99000000);
        float w = Math.min(getWidth() * 0.96f, 760 * density), h = Math.min(getHeight() * 0.96f, 340 * density);
        RectF r = new RectF((getWidth() - w) / 2, (getHeight() - h) / 2, (getWidth() + w) / 2, (getHeight() + h) / 2);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(0xf017110b);
        c.drawRoundRect(r, 14 * density, 14 * density, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(2 * density);
        edge.setColor(ACCENT);
        c.drawRoundRect(r, 14 * density, 14 * density, edge);
        text.setTextAlign(Paint.Align.CENTER);
        text.setTextSize(20 * density);
        text.setColor(ACCENT);
        c.drawText(Lang.tr("HOW TO PLAY", "КАК ИГРАТЬ", "ЯК ГРАТИ"), r.centerX(), r.top + 34 * density, text);
        float top = r.top + 48 * density, row = (r.bottom - 30 * density - top) / HELP.length;
        text.setTextSize(Math.min(16 * density, row * 0.55f));
        float size = text.getTextSize(), widest = 0;
        for (String s : HELP) widest = Math.max(widest, text.measureText(loc(s)));
        float room = w - 56 * density;  // one size for all lines, so the longest fits
        if (widest > room) text.setTextSize(size * room / widest);
        text.setTextAlign(Paint.Align.LEFT);
        for (int i = 0; i < HELP.length; i++) {
            float y = top + row * (i + 0.5f) + text.getTextSize() * 0.35f;
            fill.setColor(ACCENT);
            c.drawCircle(r.left + 22 * density, y - text.getTextSize() * 0.35f, 3 * density, fill);
            text.setColor(i == 2 ? 0xffffd58a : TXT);
            c.drawText(loc(HELP[i]), r.left + 34 * density, y, text);
        }
        text.setTextAlign(Paint.Align.CENTER);
        text.setTextSize(11 * density);
        text.setColor(MUTED);
        c.drawText(Lang.tr("Tap to close. Again: gear, Controls.", "Нажмите, чтобы закрыть. Снова: шестерёнка, «Управление».",
                "Торкніться, щоб закрити. Знову: шестерня, «Керування»."), r.centerX(), r.bottom - 11 * density, text);
    }

    /** A line of text, made smaller when it is wider than `room`. */
    private void drawFit(Canvas c, String s, float x, float y, float room) {
        float size = text.getTextSize(), w = text.measureText(s);
        if (w > room) text.setTextSize(size * room / w);
        c.drawText(s, x, y, text);
        text.setTextSize(size);
    }

    private void drawEditor(Canvas c) {
        c.drawColor(0x66000000);
        drawStick(c);
        for (Button b : buttons) drawButton(c, b);
        float cx = Math.max(getWidth() * 0.5f, 430 * density), top = 146 * density;  // below the two rows of buttons
        text.setTextSize(13 * density);
        text.setColor(TXT);
        drawFit(c, Lang.tr("Drag the buttons and the stick, tap one to resize it",
                "Перетаскивайте кнопки и стик, нажмите на кнопку, чтобы изменить её размер",
                "Перетягуйте кнопки та стик, торкніться кнопки, щоб змінити її розмір"), cx, top + 62 * density,
                2 * Math.min(cx, getWidth() - cx) - 16 * density);
        resetRect.set(cx - 162 * density, top, cx - 12 * density, top + 38 * density);
        doneRect.set(cx + 12 * density, top, cx + 162 * density, top + 38 * density);
        drawPill(c, resetRect, Lang.tr("RESET", "СБРОС", "СКИНУТИ"), false);
        drawPill(c, doneRect, Lang.tr("DONE", "ГОТОВО", "ГОТОВО"), true);
        if (selected != null || selectedStick) {
            float sx = selected != null ? selected.cx : stickHomeX, sy = selected != null ? selected.cy : stickHomeY;
            float sr = selected != null ? selected.r : stickR;
            edge.setStyle(Paint.Style.STROKE);
            edge.setStrokeWidth(2.5f * density);
            edge.setColor(0xffffffff);
            c.drawCircle(sx, sy, sr + 6 * density, edge);
            float y = top + 78 * density, size = selected != null ? selected.size : stickSize;
            smallerRect.set(cx - 150 * density, y, cx - 60 * density, y + 36 * density);
            biggerRect.set(cx + 60 * density, y, cx + 150 * density, y + 36 * density);
            drawPill(c, smallerRect, "\u2212", false);
            drawPill(c, biggerRect, "+", false);
            text.setTextSize(14 * density);
            text.setColor(TXT);
            c.drawText((selected != null ? loc(selected.label) : Lang.tr("STICK", "СТИК", "СТИК")) + "  " + Math.round(size * 100) + "%",
                    cx, y + 23 * density, text);
        } else {
            smallerRect.setEmpty();
            biggerRect.setEmpty();
        }
    }

    @Override
    protected void onDraw(Canvas c) {
        if (editing) {
            drawEditor(c);
            return;
        }
        if (ui) {
            fill.setStyle(Paint.Style.FILL);
            if (paused && !ourPause) drawPill(c, resumeRect, Lang.tr("CONTINUE", "ПРОДОЛЖИТЬ", "ПРОДОВЖИТИ"), true);
            disc(c, kbX, kbY, 17 * density, moreOpen);
            drawIcon(c, "more", kbX, kbY, 9 * density, PALE);
            String[] side = {null, null, Lang.tr("RMB", "ПКМ", "ПКМ"), Lang.tr("BACK", "НАЗАД", "НАЗАД"), Lang.tr("VIEW", "ВИД", "ВИД"), "ABC"};
            for (int i = 0; moreOpen && i < side.length; i++) {
                if (side[i] == null) continue;
                float sx = kbX + SIDE_STEP * i * density;
                disc(c, sx, kbY, 17 * density, i == 2 && rightTap);
                text.setColor(alpha(TXT, 1f));
                text.setTextSize((side[i].length() > 4 ? 8 : 9.5f) * density);
                c.drawText(side[i], sx, kbY + text.getTextSize() * 0.35f, text);
            }
        } else {
            drawAim(c);
            drawStick(c);
            for (Button b : buttons) if (visible(b) && !(wheelOpen && b.right)) drawButton(c, b);
            if (wheelOpen) drawWheel(c);
        }
        if (!gearRect.isEmpty()) drawGear(c);
        if (showFps) drawPerf(c);
        if (panelOpen) drawPanel(c);
        if (helpOpen) drawHelp(c);
    }
}
