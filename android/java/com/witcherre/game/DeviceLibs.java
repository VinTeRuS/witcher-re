package com.witcherre.game;

import android.content.Context;
import android.system.ErrnoException;
import android.system.Os;

import java.io.BufferedReader;
import java.io.FileReader;
import java.io.IOException;
import java.util.Arrays;
import java.util.List;

/**
 * Which native libraries this phone gets (from the Outlast port's GameActivity): DXVK 2.x, 1.10.3 or 1.9.2 and the
 * ARMv8.2 or ARMv8.0 build. The native half (Turnip, crash markers) is src/native/vulkan_driver.cpp. Environment
 * variables set here must be set before the libraries are loaded.
 */
final class DeviceLibs {
    /** For SDLActivity.getLibraries(): SDL2, the DXVK build and the port's library for this phone. */
    static String[] libraries(Context context) {
        boolean v80 = new java.io.File(context.getApplicationInfo().nativeLibraryDir, "libmain_v80.so").exists();
        String dxvk = dxvkLibrary(context);
        if (!modernCpu() && v80) return new String[] {"SDL2", dxvk, "main_v80"};
        return new String[] {"SDL2", dxvk, "main"};
    }

    /**
     * DXVK 2.x needs Vulkan 1.3. Where the system driver has less (older Mali, PowerVR) the APK's libdxvk_d3d9_110.so
     * (DXVK 1.10.3) or libdxvk_d3d9_19.so (DXVK 1.9.2) is loaded instead; both are Vulkan 1.1 builds with the soname
     * libdxvk_d3d9.so, so libmain links to whichever is loaded. 1.10 comes first, 1.9 is the fallback after a 1.10 run
     * that crashed before frame 300 (dxvk110_failed, see vulkan_driver.cpp). Not on Adreno, where the bundled Turnip
     * brings Vulkan 1.3, nor with the user's own driver (PanVK, Turnip) from the launcher. Except Adreno 610 to 619:
     * DXVK 1.9 there on any driver (2.x draws no character bodies, 1.10 black tiles) until it crashes (dxvk19_failed).
     */
    private static String dxvkLibrary(Context context) {
        java.io.File libs = new java.io.File(context.getApplicationInfo().nativeLibraryDir);
        boolean has110 = new java.io.File(libs, "libdxvk_d3d9_110.so").exists();
        boolean has19 = new java.io.File(libs, "libdxvk_d3d9_19.so").exists();
        if (!has110 && !has19) return "dxvk_d3d9";
        // witcherre.ini (settings panel → DXVK): 0/auto (default), 110 or 1.10, 19 or 1.9, 2
        String forced = iniValue(context, "dxvk_version");
        if (forced.equals("2")) return "dxvk_d3d9";
        java.io.File ext = context.getExternalFilesDir(null);
        boolean f110 = forced.equals("110") || forced.equals("1.10");
        boolean f19 = forced.equals("19") || forced.equals("1.9");
        // vulkan_driver.cpp puts libvulkan_purple.so first on the same GPUs; after a 1.9 crash, the usual choice below
        boolean a61x = !f110 && !f19 && has19 && gpuModel().matches("Adreno61\\d(\\D.*)?");
        if (a61x && ext != null) {
            java.io.File failed = new java.io.File(ext, "dxvk19_failed");
            if (failed.exists() && !newerThanApk(context, failed)) failed.delete();  // a new version tries again
            a61x = !failed.exists();
        }
        f19 |= a61x;
        // vulkan_driver.cpp leaves dxvk19_auto where ARM's driver is r38 or older (DXVK 2.x draws garbage there)
        boolean oldArm = ext != null && new java.io.File(ext, "dxvk19_auto").exists();
        // DXVK 2.x crashed or got no device here (vulkan_driver.cpp): 1.x, unless 1.9 crashed too or the app is newer
        boolean failed2 = ext != null && newerThanApk(context, new java.io.File(ext, "dxvk2_failed"))
                && !new java.io.File(ext, "dxvk19_failed").exists();
        // That crash was on the system driver (one on Turnip writes turnip_failed): with Turnip 2.x stays the choice,
        // 1.10 and 1.9 draw garbage on Adreno 7xx.
        String driver = iniValue(context, "vulkan_driver");
        if (failed2 && !driver.equals("system") && new java.io.File("/dev/kgsl-3d0").exists()
                && (driver.equals("turnip") || !newerThanApk(context, new java.io.File(ext, "turnip_failed")))) {
            failed2 = false;
        }
        if (!f110 && !f19 && !failed2 && !(oldArm && Os.getenv("WITCHERRE_CUSTOM_DRIVER") == null)) {
            // Adreno: Turnip brings Vulkan 1.3, unless it failed on this GPU (Adreno 5xx: Qualcomm's own 1.1 driver only)
            // (a marker from an older APK does not count: the native side tries Turnip again then)
            boolean turnipFailed = ext != null && newerThanApk(context, new java.io.File(ext, "turnip_failed"));
            if ((new java.io.File("/dev/kgsl-3d0").exists() && !turnipFailed) || Os.getenv("WITCHERRE_CUSTOM_DRIVER") != null) return "dxvk_d3d9";
            android.content.pm.PackageManager pm = context.getPackageManager();
            // 0x403000 = Vulkan 1.3; a phone without the feature at all has no Vulkan the game could use anyway
            if (!pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x401000)
                    || pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x403000)) {
                return "dxvk_d3d9";
            }
        }
        // Vulkan 1.1-only drivers (Mali r2x, e.g. Kirin 820E): DXVK 1.10 crashes in vkCreateGraphicsPipelines, so 1.9 first
        boolean vk11only = !context.getPackageManager().hasSystemFeature(
                android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x402000);
        boolean failed110 = (ext != null && new java.io.File(ext, "dxvk110_failed").exists()) || (vk11only && !f110);
        boolean use110 = has110 && !f19 && (f110 || !failed110 || !has19);
        if (!use110 && !has19) return "dxvk_d3d9";
        try {
            Os.setenv(use110 ? "WITCHERRE_DXVK110" : "WITCHERRE_DXVK19", "1", true);
        } catch (ErrnoException e) {
            return "dxvk_d3d9";
        }
        return use110 ? "dxvk_d3d9_110" : "dxvk_d3d9_19";
    }

    /** The GPU's model from KGSL ("Adreno619v2"), "" where not readable (GpuModel() in vulkan_driver.cpp). */
    private static String gpuModel() {
        try (BufferedReader r = new BufferedReader(new FileReader("/sys/class/kgsl/kgsl-3d0/gpu_model"))) {
            String line = r.readLine();
            return line == null ? "" : line;
        } catch (IOException e) {
            return "";
        }
    }

    private static boolean newerThanApk(Context context, java.io.File marker) {
        try {
            return marker.lastModified()
                    > context.getPackageManager().getPackageInfo(context.getPackageName(), 0).lastUpdateTime;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    /**
     * libmain.so is built for ARMv8.2 with RCpc (LDAPR keeps the emulated x86 memory ordering cheap) and LSE atomics;
     * older cores (Cortex-A53/A73, e.g. Snapdragon 6xx) get libmain_v80.so, built for ARMv8.0. Every core must have
     * both features: big.LITTLE phones list each core's features separately.
     */
    private static boolean modernCpu() {
        int cores = 0;
        try (BufferedReader r = new BufferedReader(new FileReader("/proc/cpuinfo"))) {
            for (String line; (line = r.readLine()) != null;) {
                if (!line.startsWith("Features")) continue;
                List<String> features = Arrays.asList(line.substring(line.indexOf(':') + 1).trim().split("\\s+"));
                if (!features.contains("atomics") || !features.contains("lrcpc")) return false;
                ++cores;
            }
        } catch (IOException e) {
            return false;
        }
        return cores > 0;
    }

    /** A value from witcherre.ini (the native side reads the same file), "" when unset. */
    private static String iniValue(Context context, String key) {
        java.io.File dir = context.getExternalFilesDir(null);
        if (dir == null) return "";
        try (BufferedReader r = new BufferedReader(new FileReader(new java.io.File(dir, "witcherre.ini")))) {
            for (String line; (line = r.readLine()) != null;) {
                line = line.split("[#;]", 2)[0];
                int eq = line.indexOf('=');
                if (eq > 0 && line.substring(0, eq).trim().equals(key)) return line.substring(eq + 1).trim();
            }
        } catch (IOException e) {
            // no ini: defaults
        }
        return "";
    }
}
