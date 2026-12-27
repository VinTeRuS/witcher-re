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
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.hardware.input.InputManager;
import android.os.Build;
import android.os.PowerManager;
import android.os.SystemClock;
import android.view.HapticFeedbackConstants;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.View;
import android.view.ViewGroup;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.Map;
import java.util.function.Consumer;

/**
 * Touch controls over SDL's surface. While the game shows a cursor (menus, inventory, dialogue) the overlay lets every
 * touch through: SDL turns it into the mouse; only ABC, the right-click button, Esc and the gear are ours there. While
 * the mouse turns the camera (the over-the-shoulder view, the port's default) there is a floating stick on the left
 * (W/A/S/D), dragging anywhere else (also from a held button) looks around, a short tap there is a left click (attack,
 * talk, pick up), and buttons do the rest.
 */
public class TouchControls extends View implements SensorEventListener {
    static native boolean nativeMouseLook();         // the mouse turns the camera; false: the game shows a cursor
    static native boolean nativePaused();            // the player's own pause (Space), which shows a cursor
    static native void nativeMouse(int button, boolean down);  // 1 left, 2 right, where the cursor is
    static native void nativePoint(int x, int y);    // puts the cursor at window pixels
    static native void nativeNav(int x, int y, int dir);  // from there to the next item: 0 left, 1 right, 2 up, 3 down
    static native int nativeNavResult();             // -1 searching, -2 stay, -3 step, else y << 16 | x
    static native void nativeCameraDrag(int dx, int dy);  // mouse movement
    static native int nativeAim();                   // 0 nothing, 1 enemy, 2 attack now continues the combo, 3 a blow runs
    static native int nativeSigns();                 // how many signs Geralt knows, -1 unknown
    static native int nativeBelt();                  // a potion in a quick slot: 1, 0, -1 unknown
    static native void nativeTextInput(boolean on);  // soft keyboard on/off (names of saves)
    static native float nativeFps();
    static native float nativeFrameMs();
    static native int nativeMemoryMiB();
    static native void nativeSetFpsLimit(int fps);  // 0 = none, -1 = the ini's; applies at once
    static native void nativeAimHelp(boolean on);    // an enemy near the centre counts as being in it

    // KEY MAP: the game's default bindings (HKCU\\Software\\CD Projekt RED\\Witcher\\Bindings).
    static final int K_FWD = KeyEvent.KEYCODE_W, K_BACK = KeyEvent.KEYCODE_S, K_LEFT = KeyEvent.KEYCODE_A,
            K_RIGHT = KeyEvent.KEYCODE_D, K_PAUSE = KeyEvent.KEYCODE_ESCAPE,
            K_DODGE = -1,  // not a key: a double tap of the direction Geralt moves in
            K_WHEEL = -2,  // not a key: the wheel of signs and quick slots
            K_BELT = -3,   // the wheel of the three quick slots
            K_FIGHT = -4;  // the wheel of swords and fighting styles
    static final int MOUSE_L = 1, MOUSE_R = 2;

    private static final float LOOK_GAIN = 0.7f;   // finger pixels -> mouse movement
    private static final float MOVE_AREA = 0.40f;  // left part of the screen (fraction of the width)
    private static final long MIN_HOLD_MS = 100;
    private static final int ACCENT = 0xffd0a050, RIM = 0xffa87838, INK = 0xff0e0a07,
            TXT = 0xfff0e2c8, MUTED = 0xffa3937b, LEATHER = 0xff1f150d, PALE = 0xffe8c583,  // the game's bronze and leather
            BLOOD = 0xff9c2015;  // its red: pressed, chosen

    // The buttons shown: MAIN always in the game, MORE after the "more" button, EDIT_ONLY never besides the editor.
    private static final int MAIN = 1, MORE = 2;

    /**
     * A round button: key or mouse button, placed from the right / left edge and the bottom / top edge (dp). `name`
     * (English part of the label) is the key of its saved layout; the editor stores fractions of the view.
     */
    static final class Button {
        final String name, label, icon;  // label "English|Русский|Українська"
        final int key, mouse, ctx;
        final boolean right, bottom;
        final float dx, dy, sizeDp;
        float customX = -1, customY = -1, size = 1;
        float cx, cy, r;
        String badge;  // the pad's button for it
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
    final Button[] buttons = {
        new Button("Attack|Удар|Удар", "attack", 0, MOUSE_L, true, 78, true, 78, 42, MAIN),
        new Button("Sign|Знак|Знак", "sign", 0, MOUSE_R, true, 178, true, 62, 29, MAIN),
        new Button("Wheel|Знаки|Знаки", "wheel", K_WHEEL, 0, true, 149, true, 149, 27, MAIN),
        new Button("Belt|Зелья|Зілля", "flask", K_BELT, 0, true, 256, true, 50, 24, MAIN),
        new Button("Dodge|Уворот|Ухил", "dodge", K_DODGE, 0, true, 66, true, 180, 27, MAIN),
        new Button("Fight|Меч|Меч", "steel", K_FIGHT, 0, true, 238, true, 122, 27, MAIN),
        new Button("Menu|Меню|Меню", "menu", K_PAUSE, 0, false, 205, false, 46, 20, MAIN),
        new Button("Pause|Пауза|Пауза", "pause", KeyEvent.KEYCODE_SPACE, 0, false, 305, false, 46, 20, MAIN),
        new Button("Items|Вещи|Речі", "bag", KeyEvent.KEYCODE_I, 0, false, 355, false, 46, 20, MAIN),
        new Button("Map|Карта|Карта", "map", KeyEvent.KEYCODE_M, 0, false, 405, false, 46, 20, MAIN),
        new Button("More|Ещё|Ще", "more", 0, 0, false, 455, false, 46, 20, MAIN),
        new Button("Diary|Дневник|Щоденник", "book", KeyEvent.KEYCODE_J, 0, false, 255, false, 110, 20, MORE),
        new Button("Hero|Герой|Герой", "hero", KeyEvent.KEYCODE_H, 0, false, 305, false, 110, 20, MORE),
        new Button("Alchemy|Алхимия|Алхімія", "flask", KeyEvent.KEYCODE_L, 0, false, 355, false, 110, 20, MORE),
        new Button("Save|Сохран.|Зберегти", "txt", KeyEvent.KEYCODE_F5, 0, false, 405, false, 110, 20, MORE),
        new Button("Load|Загруз.|Завант.", "txt", KeyEvent.KEYCODE_F9, 0, false, 505, false, 110, 20, MORE),
        new Button("Show|Предметы|Предмети", "txt", KeyEvent.KEYCODE_ALT_LEFT, 0, false, 455, false, 110, 20, MORE),
    };

    // The wheels, clockwise from the top: hold and slide to an entry, or tap the button and then an entry.
    static final String[] SIGNS = {"Aard|Аард|Аард", "Quen|Квен|Квен", "Yrden|Ирден|Ірден", "Igni|Игни|Ігні",
            "Axii|Аксий|Аксій"};  // keys 1 - 5
    static final String[] BELT = {"Slot 1|Слот 1|Слот 1", "Slot 2|Слот 2|Слот 2", "Slot 3|Слот 3|Слот 3"};  // keys 6 - 8
    private static final String[] SIGN_ICONS = {"aard", "quen", "yrden", "igni", "axii"},
            FIGHT_ICONS = {"steel", "silver", "strong", "fast", "group"};
    static final String[] FIGHT = {"Steel|Стальной|Сталевий", "Silver|Серебро|Срібло", "Strong|Силовой|Силовий",
            "Fast|Быстрый|Швидкий", "Group|Групповой|Груповий"};
    private static final int[] FIGHT_KEYS = {KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_E, KeyEvent.KEYCODE_Z, KeyEvent.KEYCODE_X,
            KeyEvent.KEYCODE_C};
    // only the pad's: the panels and the quick save
    static final String[] PANELS = {"Map|Карта|Карта", "Items|Вещи|Речі", "Diary|Дневник|Щоденник", "Hero|Герой|Герой",
            "Alchemy|Алхимия|Алхімія", "Save|Сохран.|Зберегти"};
    static final int[] PANEL_KEYS = {KeyEvent.KEYCODE_M, KeyEvent.KEYCODE_I, KeyEvent.KEYCODE_J, KeyEvent.KEYCODE_H,
            KeyEvent.KEYCODE_L, KeyEvent.KEYCODE_F5};
    private static final String[] PANEL_ICONS = {"map", "bag", "book", "hero", "flask", "menu"};
    String[] wheel = SIGNS;
    private static final float WHEEL_R = 86, WHEEL_ITEM = 25;  // dp
    boolean wheelOpen;
    private boolean wheelMoved;
    int wheelPointer = -1, wheelPick = -1;
    float wheelX, wheelY;
    private float wheelDownX, wheelDownY;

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
            S_LABELS = 11, S_DXVK = 12, S_VKDRV = 13, S_HEAT = 14, S_BATTERY = 15, S_ANISO = 16, S_GYRO = 17, S_STICK = 18,
            S_COMBO = 19, S_AIMHELP = 20, S_PAD = 21, S_TEXT = 22, S_DOT = 23;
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
        // the choice is stored by index: new values and settings go to the end
        new Setting("Overheat guard|Защита от перегрева|Захист від перегріву", "ui_heat", new String[] {OFF, ON}, new int[] {0, 1}, 1, false, false),
        new Setting("Battery saver|Экономия батареи|Економія батареї", "battery_saver", new String[] {OFF, ON}, new int[] {0, 1}, 0, true, true),
        new Setting("Anisotropy|Анизотропия|Анізотропія", "max_aniso", new String[] {"As in the game|Как в игре|Як у грі", "8x", "4x", "2x"},
                new int[] {16, 8, 4, 2}, 0, true, true),
        new Setting("Gyro camera|Гироскоп|Гіроскоп", "ui_gyro", new String[] {OFF, ON}, new int[] {0, 1}, 0, false, false),
        new Setting("Stick|Стик|Стік", "ui_stick_fixed", new String[] {"Floating|Плавающий|Плаваючий", "Fixed|На месте|На місці"},
                new int[] {0, 1}, 0, false, false),
        new Setting("Combo|Серия ударов|Серія ударів", "ui_combo", new String[] {"By taps|Нажатиями|Дотиками", "Hold Attack|Держать удар|Тримати удар"},
                new int[] {0, 1}, 1, false, false),
        new Setting("Aim help|Помощь в прицеле|Допомога прицілу", "ui_aim_help", new String[] {OFF, ON}, new int[] {0, 1}, 1, false, false),
        new Setting("Hide with a gamepad|Скрывать с геймпадом|Ховати з геймпадом", "ui_pad_hide", new String[] {OFF, ON}, new int[] {0, 1}, 1, false, false),
        new Setting("Game text|Текст игры|Текст гри", "gui_scale", new String[] {"Normal|Обычный|Звичайний", "Large|Крупный|Великий"},
                new int[] {100, 140}, 1, true, true),
        new Setting("Centre dot|Точка в центре|Точка в центрі", "ui_dot", new String[] {OFF, ON}, new int[] {0, 1}, 1, false, false),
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
            "Graphics driver. Change only if the game does not start or looks wrong.|Графический драйвер. Менять, только если игра не идёт или картинка битая.|Графічний драйвер. Міняйте, лише якщо гра не йде або картинка зіпсована.",
            "On a hot phone the limit drops to 30 until it cools: even, instead of sudden drops.|Горячий телефон держит 30 кадров, пока не остынет: ровно, без обвалов.|Гарячий телефон тримає 30 кадрів, доки не охолоне: рівно, без обвалів.",
            "Lets the system use slower cores: less heat and battery, fewer frames.|Система берёт ядра помедленнее: меньше нагрев и расход, меньше кадров.|Система бере повільніші ядра: менше нагрівання й витрати, менше кадрів.",
            "Sharpness of the ground at a distance: lower is faster.|Чёткость земли вдали: меньше - быстрее.|Чіткість землі вдалині: менше - швидше.",
            "Turning the phone turns the camera, together with dragging.|Поворот телефона вращает камеру, вместе с движением пальца.|Поворот телефона обертає камеру, разом із рухом пальця.",
            "Floating: under your thumb. Fixed: stays in its place.|Плавающий: появляется под пальцем. На месте: не двигается.|Плаваючий: з'являється під пальцем. На місці: не рухається.",
            "Hold Attack: the next blow of the combo comes by itself, when the game allows it.|Держите «Удар»: следующий удар серии пойдёт сам, когда игра разрешит.|Тримайте «Удар»: наступний удар серії піде сам, коли гра дозволить.",
            "An enemy next to the centre dot can be hit: no exact aiming.|Врага рядом с точкой уже можно бить: точно целиться не нужно.|Ворога поруч із точкою вже можна бити: точно цілитися не треба.",
            "No touch buttons while a gamepad is connected.|Без кнопок на экране, пока подключён геймпад.|Без кнопок на екрані, доки під'єднано геймпад.",
            "Lines of dialogue and tips.|Реплики в разговорах и подсказки.|Репліки в розмовах і підказки.",
            "Shows what Attack aims at.|Показывает, куда придётся удар.|Показує, куди піде удар.",
    };
    // The panel's tabs and the settings (indices above) each shows, in order.
    private static final String[] TAB_NAMES = {"Graphics|Графика|Графіка", "Controls|Управление|Керування",
            "Interface|Интерфейс|Інтерфейс", "System|Система|Система"};
    private static final int[][] TABS = {
        {0, 1, S_HEAT, S_BATTERY, 3, S_ANISO, 2},
        {S_CAM, S_INVERT, S_GYRO, S_STICK, S_COMBO, S_AIMHELP, S_VIBRATE, S_PAD},
        {S_LANG, S_TEXT, S_OPACITY, S_SCALE, S_LABELS, S_DOT, S_FPS},
        {S_DXVK, S_VKDRV},
    };
    private static final int ROWS = 24;  // = settings.length
    private int panelTab = 0, hint = -1;
    private boolean confirmDefaults;
    private final RectF defaultsRect = new RectF();
    private final RectF[] rowRects = new RectF[ROWS];
    private final RectF[] tabRects = new RectF[TABS.length];
    private final SharedPreferences prefs;
    // The top row starts below the game's health bars, which reach this far down (a part of the screen's height).
    private static final float HUD_BARS = 0.082f;
    private float topShift;
    private float unit;  // pixels per layout dp: density times the size setting, capped to what the screen holds
    private float opacity = 1f, scale = 1f;
    float camGain = LOOK_GAIN;
    boolean invertY;
    private boolean vibrate = true, showFps, showLabels = true, stickFixed, holdCombo, hideWithPad, dot;
    boolean helpOpen;
    private boolean comboLit;
    int aim;
    private int helpPointer = -1;
    private final RectF helpRect = new RectF();
    boolean panelOpen;
    private boolean restartNeeded, moreOpen, rightTap;  // rightTap: the next touch is a right click
    private final RectF gearRect = new RectF(), panel = new RectF(), closeRect = new RectF(), restartRect = new RectF(),
            logsRect = new RectF(), supportRect = new RectF(), layoutRect = new RectF();
    private final RectF[] leftArrows = new RectF[ROWS], rightArrows = new RectF[ROWS];
    private int gearPointer = -1;

    // ---- layout editor ----
    boolean editing;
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
        stickFixed = settings[S_STICK].value() != 0;
        holdCombo = settings[S_COMBO].value() != 0;
        hideWithPad = settings[S_PAD].value() != 0;
        dot = settings[S_DOT].value() != 0;
        updateGyro();
        try {
            nativeAimHelp(settings[S_AIMHELP].value() != 0);
        } catch (UnsatisfiedLinkError ignored) {
            // the desktop harness, or the library is not loaded
        }
        if (getWidth() > 0) onSizeChanged(getWidth(), getHeight(), 0, 0);
    }

    /** The overlay's colour with its alpha scaled by the opacity setting. */
    private int a(int color) {
        return (Math.round((color >>> 24) * opacity) << 24) | (color & 0xffffff);
    }

    private int alpha(int color, float f) {
        return Color.argb(Math.round(Color.alpha(color) * f * opacity), Color.red(color), Color.green(color), Color.blue(color));
    }

    void buzz() {
        if (vibrate && !gamepad.rumble()) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
    }

    // ---- gyroscope: the phone's turn rate moves the camera like a drag, with the same speed and Invert Y ----
    private boolean gyroOn;
    private long gyroLast;
    private float gyroRestX, gyroRestY;

    private void updateGyro() {
        SensorManager sm = (SensorManager) getContext().getSystemService(Context.SENSOR_SERVICE);
        Sensor gyro = sm == null ? null : sm.getDefaultSensor(Sensor.TYPE_GYROSCOPE);
        boolean want = gyro != null && settings[S_GYRO].value() != 0 && getWindowVisibility() == VISIBLE;
        if (want == gyroOn) return;
        gyroOn = want;
        gyroLast = 0;
        if (want) sm.registerListener(this, gyro, SensorManager.SENSOR_DELAY_GAME);
        else sm.unregisterListener(this);
    }

    @Override
    protected void onWindowVisibilityChanged(int visibility) {
        super.onWindowVisibilityChanged(visibility);
        updateGyro();
    }

    @Override
    public void onSensorChanged(SensorEvent e) {
        long last = gyroLast;
        gyroLast = e.timestamp;
        if (last == 0 || ui || panelOpen || editing || helpOpen) return;
        float dt = Math.min((e.timestamp - last) * 1e-9f, 0.1f);
        // device axes to the landscape screen's: rotation 90 has the device's top on the left, 270 on the right
        boolean r270 = getDisplay() != null && getDisplay().getRotation() == Surface.ROTATION_270;
        float aroundRight = r270 ? -e.values[1] : e.values[1], aroundUp = r270 ? e.values[0] : -e.values[0];
        float g = 800f * camGain * dt;  // pixels a radian, like a fast drag
        float fx = gyroRestX - aroundUp * g, fy = gyroRestY - aroundRight * g * (invertY ? -1 : 1);
        int ix = Math.round(fx), iy = Math.round(fy);
        gyroRestX = fx - ix;
        gyroRestY = fy - iy;
        if (ix != 0 || iy != 0) nativeCameraDrag(ix, iy);
    }

    @Override
    public void onAccuracyChanged(Sensor sensor, int accuracy) {}

    // ---- gamepads ----
    private boolean padConnected() {
        InputManager im = (InputManager) getContext().getSystemService(Context.INPUT_SERVICE);
        if (im == null) return false;
        for (int id : im.getInputDeviceIds()) if (PadControls.isPad(im.getInputDevice(id))) return true;
        return false;
    }

    private boolean pad;  // buttons hidden: a gamepad is connected and the setting is on
    private boolean padOn;  // a gamepad is connected: the help page is the pad's

    void checkPad() {
        padOn = padConnected();
        boolean now = hideWithPad && padOn;
        if (now == pad) return;
        if (now) releaseAll();
        pad = now;
        invalidate();
    }

    // ---- heat ----
    private static final int COOL_FPS = 30;
    private static final long COOL_MS = 30000;
    private boolean hot;
    private long hotAt = -COOL_MS, heatNoteUntil;

    /**
     * Every two seconds. A phone the system already reports as warm soon cuts its fast cores and the GPU, and the frame
     * rate falls by half: fewer frames before that keep it even. Back to the player's limit after COOL_MS without heat.
     */
    private void followHeat() {
        PowerManager pm = (PowerManager) getContext().getSystemService(Context.POWER_SERVICE);
        long now = SystemClock.uptimeMillis();
        if (pm != null && pm.getCurrentThermalStatus() >= PowerManager.THERMAL_STATUS_LIGHT) hotAt = now;
        int limit = settings[1].value();
        boolean want = settings[S_HEAT].value() != 0 && now - hotAt < COOL_MS && (limit == 0 || limit > COOL_FPS);
        if (want == hot) return;
        hot = want;
        applyFpsLimit();
        if (hot) heatNoteUntil = now + 5000;
        invalidate();
    }

    private void applyFpsLimit() {
        nativeSetFpsLimit(hot ? COOL_FPS : prefs.contains("s_fps_limit") ? settings[1].value() : -1);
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
    final float density;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), edge = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path ip = new Path();
    private final RectF ir = new RectF();
    boolean paused;  // by the player: the only way back is the same key
    private boolean ourPause;  // by us, under the panel, the editor or the help page
    private long pauseKeyAt = -1000;
    private final RectF resumeRect = new RectF();
    boolean ui = true;  // the game shows a cursor: menus pass the touch through
    private static final float KB_R = 20f, SIDE_STEP = 46;  // dp, the small buttons in menus
    private float kbX, kbY;
    private boolean kbOn;

    // stick
    private float stickHomeX, stickHomeY, knobX, knobY;
    float stickX, stickY, stickR;
    int stickPointer = -1;
    private final boolean[] dirDown = new boolean[4];  // W A S D
    private static final long BLOW_MS = 1000;  // measured: a blow is cut by a step up to 0.5-0.9 s after its press
    private boolean stand;  // the stick moves nobody while a blow runs
    private boolean swinging;  // the game's cursor says a blow of a sequence runs
    private long blowAt;
    int signs = -1, belt = -1;
    private static final int[] DIR_KEYS = {K_FWD, K_LEFT, K_BACK, K_RIGHT};
    // look / tap
    private int lookPointer = -1;
    private float lookX, lookY, lookRestX, lookRestY;
    private boolean lookMoved;  // past the slop: a drag, no longer a tap
    private long lookDownAt;
    private static final float SLOP = 10;  // dp
    private static final long TAP_MS = 220;
    private final Map<Integer, Button> pointerButton = new HashMap<>();

    // What changes often has small views of its own, which GameActivity adds around this one: a redraw of this view is
    // the whole screen again, for the UI and render threads. The stick moves by translation and is not redrawn at all.
    final View stickBase, stickKnob;  // under this view
    final View perfView;              // over it
    final PadControls gamepad;
    private String perfLine;
    private int perfColor;
    private long perfAt;

    View part(Consumer<Canvas> draw) {
        View v = new View(getContext()) {
            @Override
            protected void onDraw(Canvas c) {
                draw.accept(c);
            }
        };
        v.setVisibility(INVISIBLE);
        return v;
    }

    private static int stickHalf(float r, float density) {  // the rivets and rims reach past the circle
        return (int) Math.ceil(r + 9 * density);
    }

    private int knobHalf() {
        return stickHalf(stickR * 0.42f * 1.2f, density);
    }

    private static void resize(View v, int w, int h) {
        ViewGroup.LayoutParams lp = v.getLayoutParams();
        if (lp == null || lp.width == w && lp.height == h) return;
        lp.width = w;
        lp.height = h;
        v.setLayoutParams(lp);
    }

    /** After a layout: a view's size cannot change inside one. */
    private void sizeParts() {
        if (perfView == null) return;
        int base = 2 * stickHalf(stickR, density), knob = 2 * knobHalf();
        resize(stickBase, base, base);
        resize(stickKnob, knob, knob);
        resize(perfView, Math.round(260 * density), Math.round(22 * density));
        resize(gamepad.pointer, Math.round(17 * density), Math.round(23 * density));
        invalidate();
    }

    private void placeStick() {
        int shown = !ui && !editing && !pad ? VISIBLE : INVISIBLE;
        stickBase.setVisibility(shown);
        stickKnob.setVisibility(shown);
        stickBase.setTranslationX(stickX - stickHalf(stickR, density));
        stickBase.setTranslationY(stickY - stickHalf(stickR, density));
        stickKnob.setTranslationX(knobX - knobHalf());
        stickKnob.setTranslationY(knobY - knobHalf());
    }

    void redrawStick() {
        placeStick();
        stickBase.invalidate();
        stickKnob.invalidate();
    }

    @Override
    public void invalidate() {
        super.invalidate();
        if (perfView == null) return;  // View's own constructor
        redrawStick();
        // under the panel and the help page the line is drawn by onDraw, below their shade
        perfView.setVisibility(showFps && !editing && !panelOpen && !helpOpen ? VISIBLE : INVISIBLE);
        perfView.setTranslationX(getWidth() / 2f - Math.round(260 * density) / 2f);
        perfView.setTranslationY(getHeight() - Math.round(22 * density));
        perfView.invalidate();
    }

    /** The FPS line, read at most twice a second; a redraw only when it changes. */
    private void updatePerf() {
        long now = SystemClock.uptimeMillis();
        if (perfLine != null && now - perfAt < 500) return;
        perfAt = now;
        String line;
        int color;
        try {
            float fps = nativeFps();
            line = String.format("%.0f FPS  %.1f MS  %d MB", fps, nativeFrameMs(), nativeMemoryMiB());
            color = fps >= 50 ? 0xffffe2b0 : fps >= 28 ? 0xffffd060 : 0xffff7a6a;
        } catch (UnsatisfiedLinkError e) {
            return;
        }
        if (line.equals(perfLine) && color == perfColor) return;
        perfLine = line;
        perfColor = color;
        if (panelOpen || helpOpen) invalidate();
        else perfView.invalidate();
    }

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
        for (int i = 0; i < ROWS; i++) {
            leftArrows[i] = new RectF();
            rightArrows[i] = new RectF();
            rowRects[i] = new RectF();
        }
        gamepad = new PadControls(this);
        loadLayout();
        applyUiSettings();
        text.setTypeface(Typeface.create("serif", Typeface.BOLD));
        text.setTextAlign(Paint.Align.CENTER);
        setHapticFeedbackEnabled(true);
        stickBase = part(c -> drawStick(c, stickHalf(stickR, density), stickHalf(stickR, density)));
        stickKnob = part(c -> drawKnob(c, knobHalf(), knobHalf()));
        perfView = part(c -> drawPerf(c, Math.round(260 * density) / 2f, Math.round(22 * density)));
        postDelayed(new Runnable() {
            @Override
            public void run() {
                boolean now, pause = false;
                try {
                    now = !nativeMouseLook();
                    pause = nativePaused();
                    int known = nativeSigns();
                    int potions = nativeBelt();
                    if (known != signs || potions != belt) {
                        signs = known;
                        belt = potions;
                        invalidate();
                    }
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
                    gamepad.viewChanged();
                    rightTap = false;
                    moreOpen = editing;  // the editor shows both rows
                    placeGear();
                    invalidate();
                }
                if (showFps) updatePerf();
                if (!ui && !editing && !panelOpen && !helpOpen && !prefs.getBoolean(helpSeen(), false)) {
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
        postDelayed(new Runnable() {
            @Override
            public void run() {
                followHeat();
                checkPad();
                if (heatNoteUntil != 0 && SystemClock.uptimeMillis() > heatNoteUntil) {
                    heatNoteUntil = 0;
                    invalidate();
                }
                postDelayed(this, 2000);
            }
        }, 2000);
        post(this::checkPad);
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
        swinging = now == 3;
        if (swinging) now = 1;  // drawn and treated as an enemy in the centre
        endStand(now);
        if (now == aim) return;
        if (now == 2) {
            buzz();
            if (holdCombo) for (Button b : buttons) if (b.mouse == MOUSE_L && b.pointer >= 0) strikeAgain(b);
        }
        aim = now;
        comboLit = now == 2;
        invalidate();
    }

    /** The held Attack let go and pressed anew. */
    private void strikeAgain(Button b) {
        nativeMouse(MOUSE_L, false);
        postDelayed(() -> { if (b.pointer >= 0) strike(MOUSE_L); }, 40);
    }

    /**
     * A dot marks the screen centre, what Attack and a tap on the world act on (the game shows nothing there until
     * something is under it); a ring makes the game's small flaming sword visible on a phone.
     */
    private void drawAim(Canvas c) {
        float x = getWidth() / 2f, y = getHeight() / 2f;
        if (aim == 0) {
            if (!dot) return;
            fill.setStyle(Paint.Style.FILL);
            fill.setColor(0x90000000);
            c.drawCircle(x, y, 3.5f * density, fill);
            fill.setColor(0xe0ffffff);
            c.drawCircle(x, y, 2 * density, fill);
        } else if (aim == 1) {  // Attack will hit: red corners
            edge.setStyle(Paint.Style.STROKE);
            edge.setStrokeWidth(2 * density);
            edge.setColor(0xffd8402c);
            ir.set(x - 13 * density, y - 13 * density, x + 13 * density, y + 13 * density);
            brackets(c, ir, 7 * density, edge);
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
            gamepad.clear();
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
        topShift = Math.max(0, h * HUD_BARS + 4 * u - 26 * u);
        for (Button b : buttons) {
            b.r = b.sizeDp * u * b.size;
            if (b.customX >= 0) {
                b.cx = b.customX * w;
                b.cy = b.customY * h;
            } else {
                b.cx = b.right ? w - b.dx * u : b.dx * u;
                b.cy = b.bottom ? h - b.dy * u : b.dy * u + topShift;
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
        post(this::sizeParts);
    }

    /** The gear is in the "..." row in menus and sits next to MENU in the game. */
    private void placeGear() {
        if (ui && !editing && !moreOpen) {
            gearRect.setEmpty();
            return;
        }
        float r = (ui && !editing ? 16 : 20) * density, cx = ui && !editing ? kbX + SIDE_STEP * density : 255 * unit, cy = ui && !editing ? kbY : 46 * unit + topShift;
        gearRect.set(cx - r, cy - r, cx + r, cy + r);
    }

    // ---- output ----
    private void key(int code, boolean down) {
        if (code == 0) return;
        if (down) gamepad.sawKey(code);
        if (down) SDLActivity.onNativeKeyDown(code);
        else SDLActivity.onNativeKeyUp(code);
    }

    private void tap(int code) {
        key(code, true);
        postDelayed(() -> key(code, false), 60);
    }

    /** A tap in the game, which reads keys once a frame. */
    void tapKey(int code) {
        key(code, true);
        postDelayed(() -> key(code, false), MIN_HOLD_MS);
    }

    private static boolean isWheel(Button b) {
        return b.key == K_WHEEL || b.key == K_FIGHT || b.key == K_BELT;
    }

    private boolean visible(Button b) {
        if (!editing && signs == 0 && (b.mouse == MOUSE_R || b.key == K_WHEEL)) return false;  // none learned yet
        if (!editing && belt == 0 && b.key == K_BELT) return false;  // the quick slots are empty
        return editing || !(pad && b.bottom) && ((b.ctx & MAIN) != 0 || moreOpen);
    }

    void press(Button b, int pointer) {
        b.pointer = pointer;
        b.downAt = SystemClock.uptimeMillis();
        pointerButton.put(pointer, b);
        buzz();
        if (b.key == 0 && b.mouse == 0) {  // MORE: opens the extra row
            moreOpen = !moreOpen;
            return;
        }
        if (isWheel(b)) {
            wheel = b.key == K_FIGHT ? FIGHT : b.key == K_BELT ? BELT : SIGNS;
            wheelOpen = true;
            wheelMoved = false;
            wheelPointer = pointer;
            wheelPick = -1;
            float room = (WHEEL_R + WHEEL_ITEM) * unit;
            wheelX = Math.max(room, Math.min(getWidth() - room, b.cx));
            wheelY = Math.max(room, Math.min(getHeight() - room, b.cy));
            return;
        }
        if (b.mouse != 0) strike(b.mouse);
        else if (b.key == K_DODGE) dodge();
        else key(b.key, true);
    }

    /** Dodge: the held direction (else backwards) let go and tapped twice; it stays held while the stick holds it. */
    private void dodge() {
        setStand(false);
        int d = 2;
        for (int i = 0; i < 4; i++) if (dirDown[i]) d = i;
        final int dir = d, code = DIR_KEYS[d];
        key(code, false);
        postDelayed(() -> key(code, true), 40);
        postDelayed(() -> key(code, false), 90);
        postDelayed(() -> key(code, true), 140);
        postDelayed(() -> { if (!dirDown[dir]) key(code, false); }, 200);
    }

    void release(Button b) {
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
    int wheelAt(float x, float y) {
        float dx = x - wheelX, dy = y - wheelY;
        if (Math.hypot(dx, dy) < WHEEL_R * 0.4f * unit) return -1;
        return (int) Math.round(Math.toDegrees(Math.atan2(dx, -dy)) * wheel.length / 360 + wheel.length) % wheel.length;
    }

    void closeWheel(int pick) {
        wheelOpen = false;
        wheelPointer = wheelPick = -1;
        if (pick < 0) return;
        buzz();
        tapKey(wheel == PANELS ? PANEL_KEYS[pick] : wheel == FIGHT ? FIGHT_KEYS[pick] : (wheel == BELT ? KeyEvent.KEYCODE_6 : KeyEvent.KEYCODE_1) + pick);
    }

    private void startLook(int pointer, float x, float y) {
        lookPointer = pointer;
        lookX = x;
        lookY = y;
        lookRestX = lookRestY = 0;
        lookMoved = false;
        lookDownAt = SystemClock.uptimeMillis();
    }

    private float movedX, movedY;  // the knob as the last redraw for a move drew it

    private int dirMask() {
        return (dirDown[0] ? 1 : 0) | (dirDown[1] ? 2 : 0) | (dirDown[2] ? 4 : 0) | (dirDown[3] ? 8 : 0);
    }

    void updateStick(float x, float y) {
        float dx = x - stickX, dy = y - stickY;
        float len = (float) Math.sqrt(dx * dx + dy * dy);
        if (len > stickR) {
            if (!stickFixed) {  // the base follows the thumb, so turning back answers at once
                stickX += dx * (1 - stickR / len);
                stickY += dy * (1 - stickR / len);
            }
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
                if (!stand) key(DIR_KEYS[i], want[i]);
            }
        }
    }

    /** The game drops a blow as soon as Geralt walks, and a thumb rests on the stick: he stands until the blow is over. */
    private void setStand(boolean on) {
        if (on) blowAt = SystemClock.uptimeMillis();
        if (on == stand) return;
        stand = on;
        for (int i = 0; i < 4; i++) if (dirDown[i]) key(DIR_KEYS[i], !on);
    }

    private void endStand(int now) {
        if (!stand || SystemClock.uptimeMillis() - blowAt < BLOW_MS) return;
        // A later blow of a combo ends 1.8 s after its press, and a step there or in the window after it ends the combo.
        if (swinging || now == 2) return;
        if (now != 0) for (Button b : buttons) if (b.mouse == MOUSE_L && b.pointer >= 0) return;
        setStand(false);
    }

    /** A press of the game's mouse button: a blow or a sign when an enemy is under the cursor. */
    private void strike(int button) {
        if (aim != 0) setStand(true);
        nativeMouse(button, true);
    }

    void releaseStick() {
        stickPointer = -1;
        updateStick(stickX, stickY);
        stickX = knobX = stickHomeX;
        stickY = knobY = stickHomeY;
    }

    void releaseAll() {
        for (Button b : buttons) if (b.pointer >= 0) release(b);
        pointerButton.clear();
        if (stickPointer >= 0) releaseStick();
        lookPointer = -1;
        wheelOpen = false;
        wheelPointer = wheelPick = -1;
        gamepad.drop();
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
        if (action == MotionEvent.ACTION_DOWN) gamepad.touched(x, y);
        if (helpOpen) {  // one tap closes it; a finger that was already down does not
            if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) helpPointer = id;
            else if ((action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) && id == helpPointer) closeHelp();
            return true;
        }
        if (panelOpen) {
            if (action == MotionEvent.ACTION_UP) {  // nothing in the panel follows a moving finger
                panelTap(x, y);
                invalidate();
            }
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
                } else if (!pad && (stickFixed ? Math.hypot(x - stickHomeX, y - stickHomeY) < stickR * 1.5f
                        : x < getWidth() * MOVE_AREA && y > getHeight() * 0.25f)) {
                    if (stickPointer < 0) {
                        stickPointer = id;
                        if (!stickFixed) {  // the stick centres where the thumb lands
                            stickX = x;
                            stickY = y;
                        }
                        updateStick(x, y);
                        movedX = knobX;
                        movedY = knobY;
                    }
                } else if (lookPointer < 0) {
                    startLook(id, x, y);
                }
                if (hit != null) invalidate();
                else redrawStick();  // nothing else of this view changed
                return true;
            }
            case MotionEvent.ACTION_MOVE: {
                int pick = wheelPick, dirs = dirMask();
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
                // A redraw costs the UI and render threads milliseconds: not for a camera drag or a thumb's tremble.
                if (wheelPick != pick) invalidate();
                if (dirMask() != dirs) stickBase.invalidate();  // the rivets
                if (dirMask() != dirs || Math.abs(knobX - movedX) >= 1 || Math.abs(knobY - movedY) >= 1) {
                    movedX = knobX;
                    movedY = knobY;
                    placeStick();
                }
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL: {
                boolean button = action == MotionEvent.ACTION_CANCEL || pointerButton.containsKey(id);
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
                        // the game's HUD corners, as large as ui_hud.h makes them: medallion, minimap
                        float h = getHeight();
                        if (y < h * 0.26f && x < h * 0.26f) tapKey(KeyEvent.KEYCODE_H);
                        else if (y < h * 0.31f && x > getWidth() - h * 0.49f) tapKey(KeyEvent.KEYCODE_M);
                        else {
                            strike(MOUSE_L);  // the native side holds it long enough for the game to see
                            nativeMouse(MOUSE_L, false);
                        }
                    }
                }
                if (button) invalidate();
                else redrawStick();
                return true;
            }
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
            hot = false;  // followHeat sets it again
            applyFpsLimit();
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
                String v = s.key.equals("vulkan_driver") ? new String[] {"auto", "system", "turnip", "auto"}[s.value()]
                        : s.key.equals("gui_scale") ? "" + s.value() / 100f : "" + s.value();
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

    /** A small bronze lozenge, the game's rivet. */
    private void stud(Canvas c, float x, float y, float s, int color) {
        ip.reset();
        ip.moveTo(x, y - s);
        ip.lineTo(x + s, y);
        ip.lineTo(x, y + s);
        ip.lineTo(x - s, y);
        ip.close();
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(color);
        c.drawPath(ip, fill);
    }

    /** A medallion: dark leather in a worn bronze ring with four rivets; red when pressed. */
    private void disc(Canvas c, float x, float y, float r, boolean down) {
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(alpha(down ? 0xd0000000 | (BLOOD & 0xffffff) : 0xa8000000 | (INK & 0xffffff), 1f));
        c.drawCircle(x, y, r, fill);
        fill.setColor(alpha(down ? 0x60ff6a30 : 0x404a321c, 1f));
        c.drawCircle(x, y, r * 0.72f, fill);
        float band = Math.max(2.2f * density, r * 0.11f);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(band + 2 * density);
        edge.setColor(alpha(0xc0080503, 1f));
        c.drawCircle(x, y, r, edge);
        edge.setStrokeWidth(band);
        edge.setColor(alpha(down ? ACCENT : 0xff6f4c22, 1f));
        c.drawCircle(x, y, r, edge);
        edge.setStrokeWidth(0.9f * density);
        edge.setColor(alpha(PALE, down ? 1f : 0.75f));
        c.drawCircle(x, y, r + band * 0.32f, edge);
        if (r < 19 * density) return;
        for (int i = 0; i < 4; i++) {
            float dx = i % 2 == 0 ? 0 : i - 2, dy = i % 2 == 0 ? i - 1 : 0;
            stud(c, x + dx * r, y + dy * r, band * 1.15f, alpha(INK, 1f));
            stud(c, x + dx * r, y + dy * r, band * 0.8f, alpha(PALE, 1f));
        }
    }

    /** The wolf's head of the medallion, +-s around (x, y). */
    private void wolf(Canvas c, float x, float y, float s, int color, int eyes) {
        float[] q = {-0.78f, -1, -0.38f, -0.5f, 0, -0.62f, 0.38f, -0.5f, 0.78f, -1, 0.8f, -0.2f, 1, 0.2f, 0.62f, 0.28f,
                0.55f, 0.55f, 0.3f, 0.5f, 0.24f, 0.95f, 0, 1.08f, -0.24f, 0.95f, -0.3f, 0.5f, -0.55f, 0.55f, -0.62f, 0.28f, -1, 0.2f, -0.8f, -0.2f};
        ip.reset();
        for (int i = 0; i < q.length; i += 2) {
            if (i == 0) ip.moveTo(x + q[0] * s, y + q[1] * s);
            else ip.lineTo(x + q[i] * s, y + q[i + 1] * s);
        }
        ip.close();
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(color);
        c.drawPath(ip, fill);
        for (int k = -1; k <= 1; k += 2) {  // slanted eyes
            ip.reset();
            ip.moveTo(x + k * 0.16f * s, y + 0.1f * s);
            ip.lineTo(x + k * 0.6f * s, y - 0.2f * s);
            ip.lineTo(x + k * 0.46f * s, y + 0.12f * s);
            ip.close();
            fill.setColor(eyes);
            c.drawPath(ip, fill);
        }
        ip.reset();  // nose
        ip.moveTo(x - 0.14f * s, y + 0.72f * s);
        ip.lineTo(x + 0.14f * s, y + 0.72f * s);
        ip.lineTo(x, y + 0.9f * s);
        ip.close();
        fill.setColor(INK);
        c.drawPath(ip, fill);
    }

    private void drawButton(Canvas c, Button b) {
        boolean down = b.pointer >= 0 || (b.key == 0 && b.mouse == 0 && moreOpen);
        float x = b.cx, y = b.cy;
        if (comboLit && b.mouse == MOUSE_L) {  // full strength whatever the opacity setting
            fill.setStyle(Paint.Style.FILL);
            fill.setColor(0xf0b8281a);
            c.drawCircle(x, y, b.r * 1.2f, fill);
            fill.setColor(0x90ff8a30);
            c.drawCircle(x, y, b.r * 0.9f, fill);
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
            drawIcon(c, b.icon, x, y, b.r * (b.icon.equals("attack") ? 0.6f : 0.46f), down ? 0xffffffff : TXT);
            if (showLabels) {  // the button's name under it
                text.setTextSize(Math.max(8 * density, b.r * 0.34f));
                text.setColor(alpha(PALE, 0.95f));
                text.setShadowLayer(2 * density, 0, 0, 0xff0a0705);
                c.drawText(loc(b.label), x, y + b.r + text.getTextSize(), text);
                text.clearShadowLayer();
            }
        }
        if (gamepad.used && !editing && b.badge != null) drawBadge(c, x + b.r * 0.75f, y - b.r * 0.75f, b.badge);
    }

    /** The pad's button, on the rim of the overlay's. */
    private void drawBadge(Canvas c, float x, float y, String s) {
        text.setTextSize(9 * density);
        float half = Math.max(8 * density, text.measureText(s) / 2 + 4 * density);
        ir.set(x - half, y - 8 * density, x + half, y + 8 * density);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(a(0xf00e0a07));
        c.drawRoundRect(ir, 8 * density, 8 * density, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(1.5f * density);
        edge.setColor(a(ACCENT));
        c.drawRoundRect(ir, 8 * density, 8 * density, edge);
        text.setColor(alpha(TXT, 1f));
        c.drawText(s, x, y + 3.2f * density, text);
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
            case "attack":  // crossed: steel and silver
                blade(c, x, y, s, 1, color, false);
                blade(c, x, y, s, -1, color, true);
                break;
            case "steel": case "silver": case "strong": case "fast":
                blade(c, x, y, icon.equals("strong") ? s * 1.15f : s, 1, color, icon.equals("silver"));
                p.setColor(alpha(color, 1f));
                p.setStrokeWidth(Math.max(1.5f * density, s * 0.14f));
                if (icon.equals("strong")) {  // one heavy cut
                    ir.set(x - s * 1.1f, y - s * 1.1f, x + s * 1.1f, y + s * 1.1f);
                    c.drawArc(ir, 10, 70, false, p);
                } else if (icon.equals("fast")) {
                    c.drawLine(x - s, y - s * 0.75f, x - s * 0.15f, y - s * 0.75f, p);
                    c.drawLine(x - s * 1.05f, y - s * 0.35f, x - s * 0.45f, y - s * 0.35f, p);
                }
                break;
            case "igni":  // the signs: triangles, as on the game's icons only in spirit
            case "aard": {
                float k = icon.equals("igni") ? 1 : -1;
                triangle(x, y, s, k);
                c.drawPath(ip, p);
                if (k < 0) c.drawLine(x - s * 0.52f, y + s * 0.1f, x + s * 0.52f, y + s * 0.1f, p);
                break;
            }
            case "yrden":
                ip.moveTo(x - s * 0.8f, y - s * 0.8f);
                ip.lineTo(x + s * 0.8f, y - s * 0.8f);
                ip.lineTo(x - s * 0.8f, y + s * 0.8f);
                ip.lineTo(x + s * 0.8f, y + s * 0.8f);
                ip.close();
                c.drawPath(ip, p);
                break;
            case "quen":
                triangle(x, y, s, -1);
                c.drawPath(ip, p);
                c.drawCircle(x, y - s * 0.25f, s * 0.2f, fill);
                break;
            case "axii":
                ip.moveTo(x, y - s);
                ip.lineTo(x + s * 0.75f, y);
                ip.lineTo(x, y + s);
                ip.lineTo(x - s * 0.75f, y);
                ip.close();
                c.drawPath(ip, p);
                c.drawLine(x - s * 0.75f, y, x + s * 0.75f, y, p);
                break;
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


    private void triangle(float x, float y, float s, float up) {
        ip.reset();
        ip.moveTo(x, y - s * 0.9f * up);
        ip.lineTo(x + s * 0.95f, y + s * 0.7f * up);
        ip.lineTo(x - s * 0.95f, y + s * 0.7f * up);
        ip.close();
    }

    /** A sword, point up right (dir 1) or up left; the silver one has a dark fuller with runes. */
    private void blade(Canvas c, float x, float y, float s, int dir, int color, boolean silver) {
        float[] q = {1, -1, 0.94f, -0.74f, -0.26f, 0.46f, -0.46f, 0.26f, 0.74f, -0.94f};
        ip.reset();
        for (int i = 0; i < q.length; i += 2) {
            if (i == 0) ip.moveTo(x + q[0] * s * dir, y + q[1] * s);
            else ip.lineTo(x + q[i] * s * dir, y + q[i + 1] * s);
        }
        ip.close();
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(alpha(color, 1f));
        c.drawPath(ip, fill);
        edge.setStrokeWidth(s * 0.08f);
        edge.setColor(alpha(INK, 0.9f));
        if (silver) for (int i = 0; i < 4; i++) {
            float o = -0.05f + i * 0.2f;
            c.drawLine(x + (o - 0.05f) * s * dir, y - (o + 0.05f) * s, x + (o + 0.07f) * s * dir, y - (o - 0.07f) * s, edge);
        } else c.drawLine(x - 0.2f * s * dir, y + 0.2f * s, x + 0.6f * s * dir, y - 0.6f * s, edge);
        edge.setColor(alpha(ACCENT, 1f));
        edge.setStrokeWidth(s * 0.19f);
        c.drawLine(x - 0.68f * s * dir, y + 0.04f * s, x - 0.04f * s * dir, y + 0.68f * s, edge);
        edge.setStrokeWidth(s * 0.15f);
        c.drawLine(x - 0.4f * s * dir, y + 0.4f * s, x - 0.82f * s * dir, y + 0.82f * s, edge);
        fill.setColor(alpha(ACCENT, 1f));
        c.drawCircle(x - 0.86f * s * dir, y + 0.86f * s, s * 0.14f, fill);
    }

    private void drawWheel(Canvas c) {
        float u = unit;
        for (int i = 0; i < wheel.length; i++) {
            double t = Math.toRadians(360.0 * i / wheel.length);
            float x = wheelX + (float) Math.sin(t) * WHEEL_R * u, y = wheelY - (float) Math.cos(t) * WHEEL_R * u;
            disc(c, x, y, WHEEL_ITEM * u, i == wheelPick);
            int ink = i == wheelPick ? 0xffffffff : TXT;
            drawIcon(c, wheel == PANELS ? PANEL_ICONS[i] : wheel == BELT ? "flask" : (wheel == FIGHT ? FIGHT_ICONS : SIGN_ICONS)[i], x, y, 11 * u, ink);
            text.setTextSize(9.5f * u);
            text.setColor(alpha(ink, 1f));
            text.setShadowLayer(2 * density, 0, 0, 0xff0a0705);
            c.drawText(loc(wheel[i]), x, y + (WHEEL_ITEM + 11) * u, text);
            text.clearShadowLayer();
        }
    }

    private void drawStick(Canvas c, float x, float y) {
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(alpha(0x59000000 | (INK & 0xffffff), 1f));
        c.drawCircle(x, y, stickR, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(4 * density);
        edge.setColor(alpha(0xff6f4c22, stickPointer >= 0 ? 0.95f : 0.7f));
        c.drawCircle(x, y, stickR, edge);
        edge.setStrokeWidth(0.9f * density);
        edge.setColor(alpha(PALE, 0.7f));
        c.drawCircle(x, y, stickR + 1.4f * density, edge);
        for (int i = 0; i < 4; i++) {  // a rivet for each direction, red while Geralt walks there
            float dx = i == 1 ? -1 : i == 3 ? 1 : 0, dy = i == 0 ? -1 : i == 2 ? 1 : 0;
            stud(c, x + dx * stickR, y + dy * stickR, 7 * density, alpha(INK, 1f));
            stud(c, x + dx * stickR, y + dy * stickR, 5 * density, alpha(dirDown[i] ? 0xffe0442c : PALE, 1f));
        }
    }

    private void drawKnob(Canvas c, float x, float y) {
        float k = stickR * 0.42f;
        disc(c, x, y, k, stickPointer >= 0);
        wolf(c, x, y, k * 0.52f, alpha(TXT, 0.9f), alpha(BLOOD, 1f));
    }

    /** A plate with cut corners, `cut` pixels, as a path in ip. */
    private void plate(RectF r, float cut) {
        ip.reset();
        ip.moveTo(r.left + cut, r.top);
        ip.lineTo(r.right - cut, r.top);
        ip.lineTo(r.right, r.top + cut);
        ip.lineTo(r.right, r.bottom - cut);
        ip.lineTo(r.right - cut, r.bottom);
        ip.lineTo(r.left + cut, r.bottom);
        ip.lineTo(r.left, r.bottom - cut);
        ip.lineTo(r.left, r.top + cut);
        ip.close();
    }

    private void drawPill(Canvas c, RectF r, String label, boolean hot) {
        plate(r, 9 * density);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(hot ? BLOOD : LEATHER);
        c.drawPath(ip, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(1.6f * density);
        edge.setColor(hot ? PALE : RIM);
        c.drawPath(ip, edge);
        stud(c, r.left, r.centerY(), 4 * density, PALE);
        stud(c, r.right, r.centerY(), 4 * density, PALE);
        text.setTextSize(12 * density);
        text.setColor(hot ? 0xffffffff : TXT);
        drawFit(c, label, r.centerX(), r.centerY() + 4 * density, r.width() - 18 * density);
    }

    /** The settings' and the help page's sheet: leather in a double bronze frame, the wolf above the title. */
    private void drawSheet(Canvas c, RectF r, String title) {
        c.drawColor(0xa8000000);
        plate(r, 16 * density);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(0xf5140d08);
        c.drawPath(ip, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(3 * density);
        edge.setColor(0xff6f4c22);
        c.drawPath(ip, edge);
        ir.set(r.left + 5 * density, r.top + 5 * density, r.right - 5 * density, r.bottom - 5 * density);
        plate(ir, 14 * density);
        edge.setStrokeWidth(0.8f * density);
        edge.setColor(0x99d0a050);
        c.drawPath(ip, edge);
        for (int i = 0; i < 4; i++) stud(c, i % 2 == 0 ? r.left + 9 * density : r.right - 9 * density,
                i < 2 ? r.top + 9 * density : r.bottom - 9 * density, 5 * density, ACCENT);
        text.setTextAlign(Paint.Align.CENTER);
        text.setTextSize(21 * density);
        text.setColor(ACCENT);
        float y = r.top + 33 * density, half = text.measureText(title) / 2;
        c.drawText(title, r.centerX(), y, text);
        for (int k = -1; k <= 1; k += 2) {
            wolf(c, r.centerX() + k * (half + 24 * density), y - 8 * density, 10 * density, ACCENT, BLOOD);
            edge.setStrokeWidth(density);
            edge.setColor(RIM);
            c.drawLine(r.centerX() + k * (half + 42 * density), y - 8 * density, r.centerX() + k * (half + 96 * density), y - 8 * density, edge);
            stud(c, r.centerX() + k * (half + 98 * density), y - 8 * density, 3 * density, RIM);
        }
    }

    /** A pointed arrow of a setting's row, dir -1 left, 1 right. */
    private void arrow(Canvas c, float x, float y, int dir) {
        float s = 6 * density;
        ip.reset();
        ip.moveTo(x + dir * s, y);
        ip.lineTo(x - dir * s * 0.7f, y - s);
        ip.lineTo(x - dir * s * 0.2f, y);
        ip.lineTo(x - dir * s * 0.7f, y + s);
        ip.close();
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(ACCENT);
        c.drawPath(ip, fill);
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

    private void drawPerf(Canvas c, float x, float bottom) {
        if (perfLine == null) return;
        // bottom centre: the HUD has the top left, the thumbs the bottom corners
        text.setTextSize(11 * density);
        text.setColor(perfColor);
        text.setShadowLayer(2 * density, 0, 0, 0xff0a0705);
        c.drawText(perfLine, x, bottom - 5 * density, text);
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
        drawSheet(c, panel, Lang.tr("SETTINGS", "НАСТРОЙКИ", "НАЛАШТУВАННЯ"));
        float pad = 22 * density;
        text.setTextSize(10 * density);
        text.setColor(MUTED);
        text.setTextAlign(Paint.Align.LEFT);
        c.drawText(SetupActivity.CREDIT, panel.left + pad, panel.top + 34 * density, text);
        text.setTextAlign(Paint.Align.RIGHT);
        text.setColor(ACCENT);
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
            edge.setStrokeWidth((on ? 2.5f : 0.8f) * density);
            edge.setColor(on ? 0xffc0301f : 0x66a87838);
            c.drawLine(r.left + 4 * density, r.bottom, r.right - 4 * density, r.bottom, edge);
            if (on) stud(c, r.centerX(), r.bottom, 5 * density, PALE);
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
            text.setColor(i == hint ? PALE : TXT);
            String label = loc(s.label) + (s.restart ? " *" : "");
            drawFit(c, label, colLeft, y + 5 * density, colW - 128 * density);  // up to the "<"
            float vx = colRight - 62 * density;
            leftArrows[i].set(vx - 76 * density, y - rowH / 2, vx - 32 * density, y + rowH / 2);
            rightArrows[i].set(vx + 32 * density, y - rowH / 2, vx + 76 * density, y + rowH / 2);
            text.setTextAlign(Paint.Align.CENTER);
            arrow(c, leftArrows[i].centerX(), y, -1);
            arrow(c, rightArrows[i].centerX(), y, 1);
            text.setColor(s.index == s.def ? TXT : 0xffffc060);  // changed by the player
            String shownValue = loc(s.names[s.index]);
            drawFit(c, shownValue, vx, y + 5 * density, 60 * density);  // between the arrows
            edge.setStrokeWidth(0.6f * density);
            edge.setColor(0x55a87838);
            c.drawLine(colLeft, y + rowH / 2, colRight, y + rowH / 2, edge);
        }
        text.setTextAlign(Paint.Align.CENTER);
        helpRect.setEmpty();
        if (TABS[panelTab][0] == S_DXVK) {  // System: below its few rows
            float cx = panel.centerX(), cy = top + rowH * rows + 4 * density;
            text.setTextSize(12 * density);
            text.setColor(MUTED);
            c.drawText(version() + "   \u2022   " + Build.MODEL + "   \u2022   Android " + Build.VERSION.RELEASE, cx, cy + 58 * density, text);
            helpRect.set(cx - 100 * density, cy, cx + 100 * density, cy + 40 * density);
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
            "Sword: draw it in the Sword wheel. Steel for people, Silver for monsters."
                    + "|Меч: достаньте в колесе «Меч». Стальной - против людей, Серебро - против чудовищ."
                    + "|Меч: дістаньте в колесі «Меч». Сталевий - проти людей, Срібло - проти чудовиськ.",
            "Attack: turn the camera to the enemy. Red corners in the centre: the blow will reach him."
                    + "|Удар: поверните камеру к врагу. Красные уголки в центре - удар попадёт."
                    + "|Удар: поверніть камеру до ворога. Червоні кутики в центрі - удар влучить.",
            "Combo: hold Attack, the next blow comes by itself. By taps: tap when Attack lights up."
                    + "|Серия: держите «Удар», следующий удар пойдёт сам. Нажатиями - когда «Удар» загорится."
                    + "|Серія: тримайте «Удар», наступний удар піде сам. Дотиками - коли «Удар» засвітиться.",
            "On Hard the game gives no cue: tap Attack in rhythm, at the end of each blow."
                    + "|На высокой сложности подсказки нет: нажимайте «Удар» в ритм, в конце каждого взмаха."
                    + "|На високій складності підказки немає: тисніть «Удар» у ритм, наприкінці кожного змаху.",
            "Styles, in the Sword wheel: Strong - armoured, Fast - quick, Group - several at once."
                    + "|Стили, в колесе «Меч»: Силовой - бронированные, Быстрый - шустрые, Групповой - толпа."
                    + "|Стилі, у колесі «Меч»: Силовий - броньовані, Швидкий - прудкі, Груповий - юрба.",
            "Sign: choose it in the Signs wheel, then tap Sign. Potions: the belt's three slots."
                    + "|Знак: выберите в колесе «Знаки», затем «Знак». «Зелья» - три слота пояса."
                    + "|Знак: виберіть у колесі «Знаки», потім «Знак». «Зілля» - три слоти пояса.",
            "Dodge jumps where the stick points. Pause stops time to think."
                    + "|«Уворот» прыгает туда, куда смотрит стик. «Пауза» даёт подумать."
                    + "|«Ухил» стрибає туди, куди дивиться стік. «Пауза» дає подумати.",
            "Tap the minimap for the map, the wolf medallion for the hero."
                    + "|Нажмите на миникарту - откроется карта, на медальон волка - герой."
                    + "|Торкніться мінікарти - відкриється карта, медальйона вовка - герой."};

    private static final String[] PAD_HELP = {
            "Left stick: walk. Right stick: camera. RT or A: attack, talk, pick up."
                    + "|Левый стик - идти, правый - камера. RT или A - удар, разговор, подобрать."
                    + "|Лівий стік - іти, правий - камера. RT або A - удар, розмова, підібрати.",
            "LT: cast the sign. Hold LB and point with a stick to choose it."
                    + "|LT - знак. Держите LB и стиком выберите, какой."
                    + "|LT - знак. Тримайте LB і стіком оберіть, який.",
            "B: dodge where the left stick points. R3: turn around. D-pad up: pause."
                    + "|B - уворот туда, куда смотрит левый стик. R3 - разворот. Крестовина вверх - пауза."
                    + "|B - ухил туди, куди дивиться лівий стік. R3 - розворот. Хрестовина вгору - пауза.",
            "X: fast style. Y: strong style. Hold RB: swords and all styles."
                    + "|X - быстрый стиль, Y - силовой. Держите RB - мечи и все стили."
                    + "|X - швидкий стиль, Y - силовий. Тримайте RB - мечі та всі стилі.",
            "D-pad left: steel sword, right: silver. Hold down: potions. L3: show items."
                    + "|Крестовина: влево - стальной меч, вправо - серебряный, вниз (держать) - зелья. L3 - предметы."
                    + "|Хрестовина: вліво - сталевий меч, вправо - срібний, вниз (тримати) - зілля. L3 - предмети.",
            "Select: map. Hold it: items, diary, hero, alchemy, quick save. Start: menu."
                    + "|Select - карта. Держать: вещи, дневник, герой, алхимия, быстрое сохранение. Start - меню."
                    + "|Select - карта. Тримати: речі, щоденник, герой, алхімія, швидке збереження. Start - меню.",
            "Menus: D-pad jumps, stick moves. A: click, X: right click, B: back, LB/RB: panel."
                    + "|В меню: крестовина - по пунктам, стик - курсор, A - клик, X - правый, B - назад, LB/RB - панели."
                    + "|У меню: хрестовина - по пунктах, стік - курсор, A - клік, X - правий, B - назад, LB/RB - панелі."};

    private String helpSeen() {
        return padOn ? "pad_help_seen" : "help_seen";
    }

    private void closeHelp() {
        helpOpen = false;
        helpPointer = -1;
        prefs.edit().putBoolean(helpSeen(), true).apply();
        invalidate();
    }

    private void drawHelp(Canvas c) {
        float w = Math.min(getWidth() * 0.96f, 760 * density), h = Math.min(getHeight() * 0.96f, 380 * density);
        RectF r = new RectF((getWidth() - w) / 2, (getHeight() - h) / 2, (getWidth() + w) / 2, (getHeight() + h) / 2);
        String[] lines = padOn ? PAD_HELP : HELP;
        drawSheet(c, r, padOn ? Lang.tr("GAMEPAD", "ГЕЙМПАД", "ГЕЙМПАД") : Lang.tr("HOW TO PLAY", "КАК ИГРАТЬ", "ЯК ГРАТИ"));
        float top = r.top + 48 * density, row = (r.bottom - 30 * density - top) / lines.length;
        text.setTextSize(Math.min(16 * density, row * 0.55f));
        float size = text.getTextSize(), widest = 0;
        for (String s : lines) widest = Math.max(widest, text.measureText(loc(s)));
        float room = w - 56 * density;  // one size for all lines, so the longest fits
        if (widest > room) text.setTextSize(size * room / widest);
        text.setTextAlign(Paint.Align.LEFT);
        for (int i = 0; i < lines.length; i++) {
            float y = top + row * (i + 0.5f) + text.getTextSize() * 0.35f;
            boolean warn = i == 2 && !padOn;
            stud(c, r.left + 24 * density, y - text.getTextSize() * 0.35f, 4 * density, warn ? 0xffe0442c : ACCENT);
            text.setColor(warn ? 0xffffd58a : TXT);
            c.drawText(loc(lines[i]), r.left + 34 * density, y, text);
        }
        text.setTextAlign(Paint.Align.CENTER);
        text.setTextSize(11 * density);
        text.setColor(MUTED);
        c.drawText(Lang.tr("Tap to close. Again: gear, System.", "Нажмите, чтобы закрыть. Снова: шестерёнка, «Система».",
                "Торкніться, щоб закрити. Знову: шестерня, «Система»."), r.centerX(), r.bottom - 11 * density, text);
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
        drawStick(c, stickX, stickY);
        drawKnob(c, knobX, knobY);
        for (Button b : buttons) drawButton(c, b);
        float cx = Math.max(getWidth() * 0.5f, 430 * density), top = 146 * density + topShift;  // below the two rows of buttons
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
                String badge = i == 2 ? "X" : i == 3 ? "B" : i == 4 ? "R3" : null;
                if (gamepad.used && badge != null) drawBadge(c, sx, kbY - 20 * density, badge);
            }
        } else {
            drawAim(c);
            for (Button b : buttons) if (visible(b) && !(wheelOpen && b.right)) drawButton(c, b);
            if (wheelOpen) drawWheel(c);
        }
        if (!gearRect.isEmpty()) drawGear(c);
        if (heatNoteUntil != 0 && !panelOpen) {
            text.setTextSize(12 * density);
            text.setColor(PALE);
            text.setShadowLayer(2 * density, 0, 0, 0xff0a0705);
            c.drawText(Lang.tr("The phone is hot: 30 FPS until it cools", "Телефон горячий: 30 FPS, пока не остынет",
                    "Телефон гарячий: 30 FPS, доки не охолоне"), getWidth() / 2f, getHeight() - 22 * density, text);
            text.clearShadowLayer();
        }
        if (showFps && (panelOpen || helpOpen)) drawPerf(c, getWidth() / 2f, getHeight());
        if (panelOpen) drawPanel(c);
        if (helpOpen) drawHelp(c);
    }
}
