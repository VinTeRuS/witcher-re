package com.witcherre.game;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.util.TypedValue;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Launcher: finds the game files and starts GameActivity, or explains where to put them. The game can live in the
 * app's own folder (Android/data/com.witcherre.game/files/game, which file managers often cannot open on Android 11+)
 * or in /sdcard/The Witcher, which needs "all files access" (storage permission before Android 11).
 */
public class SetupActivity extends Activity {
    /** Shown on the setup screen and in the in-game settings panel. */
    // The native library checks CREDIT (GameActivity hands it over): a build without it does not start.
    static final String CREDIT = "The Witcher Android port by VinTeRuS";
    static final String CREDIT_URL = "Telegram: @vinterusports";
    static final String SUPPORT_URL = "https://t.me/vinterusports";

    /** Opens the author's Telegram channel in the browser. */
    static void openSupport(android.content.Context context) {
        try {
            context.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(SUPPORT_URL))
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } catch (Exception ignored) {
            // no browser
        }
    }

    private static final String EXE = "System/witcher.exe";
    private static final int REQUEST_STORAGE = 1;

    private File appGame() {
        File base = getExternalFilesDir(null);  // also creates Android/data/<package>/files
        return base == null ? null : new File(base, "game");
    }

    private static File sharedGame() {
        return new File(Environment.getExternalStorageDirectory(), "The Witcher");
    }

    private boolean hasSharedAccess() {
        if (Build.VERSION.SDK_INT >= 30) return Environment.isExternalStorageManager();
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    @Override
    protected void onResume() {
        super.onResume();
        Lang.initLang(this);
        check();  // also after coming back from the permission screen
    }

    /** Files the game needs: the installed game's System and Data folders, plus extra/ with the three Microsoft DLLs. */
    private static final String[] REQUIRED = {EXE, "System/mss32.dll", "System/binkw32.dll", "System/commonlibs.dll",
        "extra/d3dx9_35.dll", "extra/msvcr80.dll", "extra/msvcp80.dll",
        "Data/main.key", "Data/textures00.bif", "Data/textures01.bif", "Data/meshes00.bif", "Data/languages.2da"};

    /** `rel` under `dir`, each path component matched ignoring case (as the game does on Windows); null if absent. */
    private static File find(File dir, String rel) {
        File cur = dir;
        for (String part : rel.split("/")) {
            String[] names = cur == null ? null : cur.list();
            File next = null;
            if (names != null) {
                for (String n : names) {
                    if (n.equalsIgnoreCase(part)) {
                        next = new File(cur, n);
                        break;
                    }
                }
            }
            if (next == null) return null;
            cur = next;
        }
        return cur;
    }

    /** The required files missing from `dir`. */
    private static java.util.List<String> missing(File dir) {
        java.util.List<String> out = new java.util.ArrayList<>();
        for (String r : REQUIRED) if (find(dir, r) == null) out.add(r);
        return out;
    }

    private void check() {
        File app = appGame();
        if (app != null) app.mkdirs();
        File shared = sharedGame();
        if (hasSharedAccess()) shared.mkdirs();
        File found = null;
        if (app != null && find(app, EXE) != null) found = app;
        else if (hasSharedAccess() && find(shared, EXE) != null) found = shared;
        if (found == null) {
            showHelp(app, shared, null);
            return;
        }
        java.util.List<String> lack = missing(found);
        if (!lack.isEmpty()) {
            showHelp(app, shared, found.getAbsolutePath() + Lang.tr(" is missing: ", ": не хватает файлов: ", ": бракує файлів: ")
                    + String.join(", ", lack));
            return;
        }
        File shared2 = found == app ? null : shared;
        if (!showStorage(found, shared2)) start(shared2);
    }

    /** What FolderRepair found, kept until the player has seen it. */
    private static FolderRepair repair;
    /** The same for the native log. */
    private static String storageNote;
    private android.app.AlertDialog storageDialog;

    /**
     * Folders and settings files that another app (a file manager) created in the data folder are moved aside before
     * the game starts. True when a dialog says so (or that it failed); its button goes on with the start.
     */
    private boolean showStorage(File gameFiles, File gameDir) {
        if (storageDialog != null) storageDialog.dismiss();
        File data = getExternalFilesDir(null);  // null: storage not mounted
        if (data == null || GameActivity.running) return false;
        if (repair == null) repair = new FolderRepair();
        repair.run(data);
        if (repair.moved.isEmpty() && repair.failed.isEmpty() && repair.saves.isEmpty()) return false;
        storageNote = "moved " + repair.moved + ", cannot use " + repair.failed + ", unreadable saves in " + repair.saves;
        String in = data.getAbsolutePath();
        String game = gameFiles.getAbsolutePath();
        StringBuilder m = new StringBuilder();
        if (!repair.moved.isEmpty()) {
            String list = String.join("\n", repair.moved);
            if (repair.failed.isEmpty()) {
                m.append(Lang.tr("Settings and saves work again. ", "Настройки и сохранения снова работают. ",
                        "Налаштування та збереження знову працюють. "));
            }
            m.append(Lang.tr(
                    "Another app had created these in " + in + ", so the game could not "
                    + "use them. They are kept under a new name:\n" + list + "\nWhat the game could "
                    + "read was copied back, the rest is only there. .adv files go into the game folder next to System and Data: " + game,
                    "Эти папки или файлы в " + in + " создало другое приложение, "
                    + "и игра не могла ими пользоваться. Они сохранены под новым именем:\n" + list + "\nВсё, что игра "
                    + "смогла прочитать, скопировано обратно, остальное только там. Файлы .adv кладите в папку игры рядом с System и "
                    + "Data: " + game,
                    "Ці теки або файли в " + in + " створив інший застосунок, "
                    + "і гра не могла ними користуватися. Їх збережено під новою назвою:\n" + list + "\nУсе, що гра "
                    + "змогла прочитати, скопійовано назад, решта лише там. Файли .adv кладіть у теку гри поруч із System і "
                    + "Data: " + game)).append("\n\n");
        }
        if (!repair.failed.isEmpty()) {
            String list = String.join("\n", repair.failed);
            m.append(Lang.tr(
                    "The game cannot use these in " + in + ":\n" + list + "\nAnother app created them, so settings, "
                    + "saves and adventures in them do not work. Move them away or delete them with the same file "
                    + "manager and start the game again. .adv files go into the game folder next to System and Data: "
                    + game,
                    "Игра не может пользоваться этим в " + in + ":\n" + list + "\nЭто создано другим приложением, поэтому "
                    + "настройки, сохранения и приключения там не работают. Уберите или удалите это тем же файловым "
                    + "менеджером и запустите игру снова. Файлы .adv кладите в папку игры рядом с System и Data: " + game,
                    "Гра не може користуватися цим у " + in + ":\n" + list + "\nЦе створив інший застосунок, тому "
                    + "налаштування, збереження та пригоди там не працюють. Приберіть або видаліть це тим самим файловим "
                    + "менеджером і запустіть гру знову. Файли .adv кладіть у теку гри поруч із System і Data: " + game))
                    .append("\n\n");
        }
        if (!repair.saves.isEmpty()) {
            String list = String.join("\n", repair.saves);
            m.append(Lang.tr(
                    "The game cannot read some saves in " + in + ":\n" + list + "\nAnother app put them there. They are "
                    + "left as they are.",
                    "Игра не может прочитать часть сохранений в " + in + ":\n" + list + "\nИх положило туда другое "
                    + "приложение. Они оставлены как есть.",
                    "Гра не може прочитати частину збережень у " + in + ":\n" + list + "\nЇх поклав туди інший "
                    + "застосунок. Їх залишено як є."));
        }
        String button = repair.failed.isEmpty() && repair.saves.isEmpty() ? "OK"
                : Lang.tr("Start anyway", "Всё равно запустить", "Усе одно запустити");
        storageDialog = new android.app.AlertDialog.Builder(this)
                .setTitle(Lang.tr("Files of another app", "Файлы другого приложения", "Файли іншого застосунку"))
                .setMessage(m.toString().trim())
                .setPositiveButton(button, (d, w) -> {
                    repair = null;
                    start(gameDir);
                })
                .setCancelable(false)
                .show();
        return true;
    }

    /** The rest of the start: what happened last time, then the game. */
    private void start(File shared2) {
        if (showExitCode(shared2)) return;
        if (crashedLastTime()) {
            new android.app.AlertDialog.Builder(this)
                    .setTitle(Lang.tr("The game crashed last time", "Игра в прошлый раз вылетела", "Минулого разу гра вилетіла"))
                    .setMessage(Lang.tr("Send the logs to the developer? They help to fix the crash.",
                            "Отправить логи разработчику? По ним можно найти причину.",
                            "Надіслати логи розробнику? За ними можна знайти причину."))
                    .setPositiveButton(Lang.tr("Send logs", "Отправить логи", "Надіслати логи"), (d, w) -> LogSender.send(this))
                    .setNegativeButton(Lang.tr("Play", "Играть", "Грати"), (d, w) -> launch(shared2))
                    .setCancelable(false)
                    .show();
            return;
        }
        launch(shared2);
    }

    /** True once after the game's process died of a crash (Android 11+ keeps the exit reasons). */
    private boolean crashedLastTime() {
        if (android.os.Build.VERSION.SDK_INT < 30) return false;
        try {
            android.app.ActivityManager am = (android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE);
            java.util.List<android.app.ApplicationExitInfo> exits = am.getHistoricalProcessExitReasons(null, 0, 1);
            if (exits.isEmpty()) return false;
            android.app.ApplicationExitInfo last = exits.get(0);
            int r = last.getReason();
            if (r != android.app.ApplicationExitInfo.REASON_CRASH && r != android.app.ApplicationExitInfo.REASON_CRASH_NATIVE
                    && r != android.app.ApplicationExitInfo.REASON_ANR) return false;
            android.content.SharedPreferences p = getSharedPreferences("controls", MODE_PRIVATE);
            if (p.getLong("crash_seen", 0) >= last.getTimestamp()) return false;  // asked about this one already
            p.edit().putLong("crash_seen", last.getTimestamp()).apply();
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
    }

    /**
     * The game stopped early on its own (the native ExitProcess wrote exit_reason.txt with its non-zero code): say so,
     * once, instead of the app just closing. True when the dialog is up; OK starts the game as usual.
     */
    private boolean showExitCode(File gameDir) {
        File base = getExternalFilesDir(null);
        File f = base == null ? null : new File(base, "exit_reason.txt");
        if (f == null || !f.exists()) return false;
        String code = "?";
        try {
            code = new String(java.nio.file.Files.readAllBytes(f.toPath()), java.nio.charset.StandardCharsets.UTF_8).trim();
        } catch (IOException e) {
            // unreadable: the message shows no code
        }
        f.delete();
        new android.app.AlertDialog.Builder(this)
                .setTitle(Lang.tr("The game stopped", "Игра остановилась", "Гра зупинилася"))
                .setMessage(Lang.tr("The game closed by itself (exit code " + code + "). The details are in the game log.",
                        "Игра закрылась сама (код выхода " + code + "). Подробности в журнале игры.",
                        "Гра закрилася сама (код виходу " + code + "). Подробиці в журналі гри."))
                .setPositiveButton("OK", (d, w) -> launch(gameDir))
                .setNeutralButton(Lang.tr("Send logs", "Отправить логи", "Надіслати логи"), (d, w) -> LogSender.send(this))
                .setCancelable(false)
                .show();
        return true;
    }

    private void launch(File gameDir) {
        Intent game = new Intent(this, GameActivity.class);
        if (GameActivity.running) {  // the game is already up
            startActivity(game);
            finish();
            return;
        }
        try {
            if (gameDir == null) Os.unsetenv("WITCHERRE_GAME");
            else Os.setenv("WITCHERRE_GAME", gameDir.getAbsolutePath(), true);
        } catch (ErrnoException ignored) {
            // the native side falls back to the app folder
        }
        // "GPU-драйвер: Встроенный" ignores a driver in files/driver/ without deleting it
        boolean own = getSharedPreferences("controls", MODE_PRIVATE).getInt("gpu_driver", 1) != 0;
        File driver = own ? installCustomDriver() : null;
        try {
            if (driver == null) Os.unsetenv("WITCHERRE_CUSTOM_DRIVER");
            else Os.setenv("WITCHERRE_CUSTOM_DRIVER", driver.getAbsolutePath(), true);
        } catch (ErrnoException ignored) {
            // the bundled drivers are used
        }
        try {
            if (storageNote != null) Os.setenv("WITCHERRE_STORAGE", storageNote, true);
            Os.setenv("WITCHERRE_SETUP", "1", true);  // tells GameActivity that the env above was set in this process
        } catch (ErrnoException ignored) {
        }
        startActivity(game);
        finish();
    }

    /**
     * A user-supplied Vulkan driver (an Adreno driver .so, e.g. a Turnip build made for emulators) in
     * Android/data/com.witcherre.game/files/driver/: copied into the app's private storage, where the linker may load
     * it from (not from shared storage). Returns the private copy, or null when there is none (the copy is removed
     * when the user removes the driver).
     */
    private File installCustomDriver() {
        File base = getExternalFilesDir(null);
        File[] found = base == null ? null : new File(base, "driver").listFiles((d, name) -> name.endsWith(".so"));
        File dest = new File(new File(getFilesDir(), "driver"), "libvulkan_custom.so");
        if (found == null || found.length == 0) {
            dest.delete();
            return null;
        }
        File src = found[0];
        if (dest.exists() && dest.length() == src.length() && dest.lastModified() >= src.lastModified()) return dest;
        dest.getParentFile().mkdirs();
        try (InputStream in = new FileInputStream(src); OutputStream out = new FileOutputStream(dest)) {
            byte[] buf = new byte[1 << 16];
            for (int n; (n = in.read(buf)) > 0;) out.write(buf, 0, n);
        } catch (IOException e) {
            dest.delete();
            return null;
        }
        return dest;
    }

    private void requestAccess() {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        } else {
            requestPermissions(new String[] {Manifest.permission.READ_EXTERNAL_STORAGE}, REQUEST_STORAGE);
        }
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        check();
    }

    private int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    private TextView text(String s, float sp, boolean bold) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextColor(Color.rgb(230, 230, 230));
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        if (bold) t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setPadding(0, 0, 0, dp(12));
        return t;
    }

    private Button button(String label, Runnable action) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setOnClickListener(v -> action.run());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.setMargins(0, 0, dp(12), 0);
        b.setLayoutParams(lp);
        return b;
    }

    private void showHelp(File app, File shared, String problem) {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(32), dp(24), dp(32), dp(24));
        col.addView(text(problem == null
                ? Lang.tr("Game files not found", "Файлы игры не найдены", "Файли гри не знайдено")
                : Lang.tr("Some game files are missing", "Не все файлы игры на месте", "Не всі файли гри на місці"), 22, true));
        if (problem != null) {
            TextView p = text(problem, 15, true);
            p.setTextColor(Color.rgb(255, 120, 100));
            col.addView(p);
        }
        col.addView(text(Lang.tr(
                "Copy the System and Data folders of your installed The Witcher: Enhanced Edition from the PC, plus "
                + "an extra folder with d3dx9_35.dll, msvcr80.dll and msvcp80.dll, to one of these places:",
                "Скопируйте с ПК папки System и Data установленной игры The Witcher: Enhanced Edition и папку extra "
                + "с файлами d3dx9_35.dll, msvcr80.dll и msvcp80.dll в одно из этих мест:",
                "Скопіюйте з ПК теки System і Data встановленої гри The Witcher: Enhanced Edition і теку extra "
                + "з файлами d3dx9_35.dll, msvcr80.dll і msvcp80.dll в одне з цих місць:"), 15, false));
        col.addView(text("1. " + (app != null ? app.getAbsolutePath() : "Android/data/" + getPackageName()
                + "/files/game") + "\n   " + Lang.tr(
                "The folder exists now. On Android 11+ most file managers cannot open Android/data; copy from a PC "
                + "over USB, or use option 2.",
                "Папка уже создана. На Android 11+ большинство файловых менеджеров не открывают Android/data: "
                + "копируйте с ПК по USB или используйте вариант 2.",
                "Теку вже створено. На Android 11+ більшість файлових менеджерів не відкривають Android/data: "
                + "копіюйте з ПК через USB або скористайтеся варіантом 2."), 14, false));
        String access = hasSharedAccess() ? Lang.tr("access granted", "доступ разрешён", "доступ надано")
                : Lang.tr("needs file access: tap the button below", "нужен доступ к файлам: кнопка ниже",
                        "потрібен доступ до файлів: кнопка нижче");
        col.addView(text("2. " + shared.getAbsolutePath() + "\n   " + Lang.tr("Any file manager can open it",
                "Её открывает любой файловый менеджер", "Її відкриває будь-який файловий менеджер") + " (" + access + ").",
                14, false));
        col.addView(text(Lang.tr("Then tap Check again.", "Потом нажмите «Проверить снова».",
                "Потім натисніть «Перевірити знову»."), 15, false));

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.START);
        row.addView(button(Lang.tr("Check again", "Проверить снова", "Перевірити знову"), this::check));
        if (!hasSharedAccess()) row.addView(button(Lang.tr("Allow file access", "Разрешить доступ", "Надати доступ"), this::requestAccess));
        row.addView(button(Lang.tr("Exit", "Выход", "Вихід"), this::finish));
        row.addView(button("Telegram", () -> openSupport(this)));
        col.addView(row);
        TextView credit = text(CREDIT + " \u00b7 " + CREDIT_URL, 12, false);
        credit.setTextColor(Color.rgb(150, 150, 150));
        credit.setPadding(0, dp(24), 0, 0);
        col.addView(credit);

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.rgb(18, 18, 18));
        scroll.addView(col);
        setContentView(scroll);
    }
}
