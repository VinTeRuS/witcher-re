package com.witcherre.game;

import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;
import android.view.View;
import android.view.ViewGroup;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.util.TypedValue;
import android.widget.FrameLayout;
import android.widget.TextView;
import android.widget.Toast;
import android.view.WindowManager;

import java.io.IOException;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

/** SDL's activity running the native port (libmain.so: the recompiled engine and its platform layer). */
public class GameActivity extends SDLActivity {
    static boolean running;

    @Override
    protected String[] getLibraries() {
        return DeviceLibs.libraries(this);
    }

    private static final int PICK_DRIVER = 7;
    private TouchControls controls;

    /** The user's Vulkan driver in Android/data/<package>/files/driver/ (SetupActivity installs it), or null. */
    java.io.File customDriver() {
        java.io.File base = getExternalFilesDir(null);
        java.io.File[] found = base == null ? null
                : new java.io.File(base, "driver").listFiles((d, name) -> name.endsWith(".so"));
        return found == null || found.length == 0 ? null : found[0];
    }

    /** Settings panel: a custom GPU driver (PanVK for Mali, a Turnip build) as a .so or a driver pack .zip holding one. */
    void pickDriver() {
        android.content.Intent i = new android.content.Intent(android.content.Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(android.content.Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        try {
            startActivityForResult(i, PICK_DRIVER);
        } catch (android.content.ActivityNotFoundException e) {
            Toast.makeText(this, Lang.tr("No file picker on this phone", "На телефоне нет выбора файлов", "На телефоні немає вибору файлів"), Toast.LENGTH_LONG).show();
        }
    }

    @Override
    protected void onActivityResult(int request, int result, android.content.Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_DRIVER || result != RESULT_OK || data == null || data.getData() == null) return;
        java.io.File dir = new java.io.File(getExternalFilesDir(null), "driver");
        dir.mkdirs();
        java.io.File dest = new java.io.File(dir, "custom.so"), tmp = new java.io.File(dir, "custom.tmp");
        boolean ok = false;
        try (java.io.InputStream raw = getContentResolver().openInputStream(data.getData());
             java.io.BufferedInputStream in = new java.io.BufferedInputStream(raw)) {
            in.mark(4);
            byte[] magic = new byte[4];
            int n = in.read(magic);
            in.reset();
            java.io.InputStream src = in;
            if (n == 4 && magic[0] == 'P' && magic[1] == 'K') {  // a zip: its first .so
                java.util.zip.ZipInputStream zip = new java.util.zip.ZipInputStream(in);
                java.util.zip.ZipEntry e;
                while ((e = zip.getNextEntry()) != null && !(e.getName().endsWith(".so") && !e.isDirectory())) {}
                src = e == null ? null : zip;
            } else if (!(n == 4 && magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F')) {
                src = null;
            }
            if (src != null) {
                try (java.io.OutputStream out = new java.io.FileOutputStream(tmp)) {
                    byte[] buf = new byte[1 << 16];
                    for (int k; (k = src.read(buf)) > 0;) out.write(buf, 0, k);
                }
                java.io.File old = customDriver();
                if (old != null) old.delete();
                ok = tmp.renameTo(dest);
            }
        } catch (IOException | SecurityException e) {
            ok = false;
        }
        tmp.delete();
        Toast.makeText(this, ok
                ? Lang.tr("GPU driver installed: restart the game to use it", "Драйвер установлен: перезапустите игру",
                        "Драйвер встановлено: перезапустіть гру")
                : Lang.tr("Not a Vulkan driver (.so) or a .zip with one", "Это не драйвер Vulkan (.so) и не .zip с ним",
                        "Це не драйвер Vulkan (.so) і не .zip з ним"), Toast.LENGTH_LONG).show();
    }

    @Override
    protected SDLSurface createSDLSurface(Context context) {
        return new GameSurface(context);
    }

    /**
     * The engine runs once per process: a new start of the game gets a fresh process. SDL's onDestroy waits on the UI
     * thread for the game thread to return, which the engine's shutdown can make long enough for an ANR, so a
     * finishing activity ends the process before that.
     */
    @Override
    protected void onDestroy() {
        if (isFinishing() && !redirected) android.os.Process.killProcess(android.os.Process.myPid());
        super.onDestroy();
    }

    /**
     * Presents wait for the display (FIFO). On a 90 Hz screen a frame then shows for 2 or 3 refreshes (22 or 33 ms)
     * by turns, which judders even at a fair frame rate, and 60 fps cannot be even there. The game's window asks for the
     * 60 Hz mode (60 and 30 fps are whole refreshes); with the 45 fps limit it asks for 90 Hz (45 is every second one).
     */
    void pickRefreshRate() {
        android.view.Display display = getWindowManager().getDefaultDisplay();
        if (display == null) return;
        // the settings panel stores the index of the choice: Нет, 30, 45, 60
        int limitIndex = getSharedPreferences("controls", Context.MODE_PRIVATE).getInt("s_fps_limit", 0);
        float want = limitIndex == 2 ? 90f : 60f;
        android.view.Display.Mode current = display.getMode();
        android.view.Display.Mode best = null;
        for (android.view.Display.Mode m : display.getSupportedModes()) {
            if (m.getPhysicalWidth() != current.getPhysicalWidth() || m.getPhysicalHeight() != current.getPhysicalHeight()) continue;
            if (best == null || Math.abs(m.getRefreshRate() - want) < Math.abs(best.getRefreshRate() - want)) best = m;
        }
        if (best == null) return;
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.preferredDisplayModeId = best.getModeId();
        getWindow().setAttributes(lp);
    }

    // Set when this process was started without SetupActivity (recreated from recents after the system killed it).
    private boolean redirected;

    /** Skips loading the native libraries when redirecting: SDL then takes its "broken libraries" path and runs no native code. */
    @Override
    public void loadLibraries() {
        if (redirected) throw new UnsatisfiedLinkError("redirected to setup");
        super.loadLibraries();
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // The game folder and driver env come from SetupActivity; a process that lacks them goes through it first.
        redirected = Os.getenv("WITCHERRE_SETUP") == null;
        if (redirected) {
            super.onCreate(savedInstanceState);  // required by Activity; loadLibraries is skipped above
            startActivity(new Intent(this, SetupActivity.class));
            finish();
            return;
        }
        // The native side loads the bundled Vulkan driver (Turnip, on Adreno) from the extracted libraries.
        try {
            Os.setenv("WITCHERRE_NATIVE_LIB_DIR", getApplicationInfo().nativeLibraryDir, true);
            Os.setenv("WITCHERRE_CREDIT", SetupActivity.CREDIT, true);
            java.io.File files = getExternalFilesDir(null);
            if (files != null) Os.setenv("WITCHERRE_DATA_DIR", files.getAbsolutePath(), true);
        } catch (ErrnoException ignored) {
            // the system Vulkan driver is used
        }
        running = true;
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);  // no dimming while playing
        pickRefreshRate();
        // On-screen controls above SDL's surface; they feed SDL keyboard and mouse input.
        controls = new TouchControls(this);
        addPart(controls.stickBase);
        addPart(controls.stickKnob);
        addContentView(controls, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        addPart(controls.perfView);
        addPart(controls.gamepad.pointer);
        // The author's credit: on start, and small in a corner for the whole game (it lets touches through).
        Toast.makeText(this, SetupActivity.CREDIT, Toast.LENGTH_LONG).show();
        TextView mark = new TextView(this);
        mark.setText(SetupActivity.CREDIT);
        mark.setTextSize(TypedValue.COMPLEX_UNIT_SP, 8);
        mark.setTextColor(0x99ffffff);
        mark.setShadowLayer(3, 1, 1, 0xcc000000);
        mark.setClickable(false);
        mark.setFocusable(false);
        int pad = (int) (6 * getResources().getDisplayMetrics().density);
        mark.setPadding(pad, pad, pad, pad);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        addContentView(mark, lp);
    }

    /** A small view of the controls: it sizes and moves itself from the top left corner. */
    private void addPart(View part) {
        addContentView(part, new FrameLayout.LayoutParams(0, 0, Gravity.TOP | Gravity.LEFT));
    }

    // A gamepad goes to the controls before SDL, whose joystick handling the game never reads.
    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        return controls != null && controls.gamepad.key(e) || super.dispatchKeyEvent(e);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent e) {
        return controls != null && controls.gamepad.motion(e) || super.dispatchGenericMotionEvent(e);
    }

    @Override
    public void onBackPressed() {
        // the game's own menu / back, instead of leaving the app
        if (controls != null) controls.back();
    }
}
