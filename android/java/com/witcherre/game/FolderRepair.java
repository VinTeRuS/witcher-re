package com.witcherre.game;

import java.io.File;
import java.io.IOException;
import java.nio.file.AccessDeniedException;
import java.nio.file.FileSystemException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;

/**
 * A file manager that creates folders or files under Android/data/<package>/files leaves them to another uid: the app
 * cannot use them. Those are renamed to <name>.locked (nothing is deleted or overwritten), made anew, and what can be read is copied back.
 * No Android classes: the PC test runs it as it is (tests/FolderRepairTest.java).
 */
final class FolderRepair {
    /** Relative paths: "userdata -> userdata.locked"; what stays unusable; folders with unreadable saves. */
    final List<String> moved = new ArrayList<>(), failed = new ArrayList<>(), saves = new ArrayList<>();

    private static final String DOCS = "native_c/Users/Player/Documents/The Witcher";

    /** Parents first. */
    private static final String[] DIRS = {"userdata", "userdata/ini", "native_c", "native_c/Users",
        "native_c/Users/Player", "native_c/Users/Public", "native_c/Users/Player/Documents",
        "native_c/Users/Public/Documents", DOCS, "native_c/Users/Public/Documents/The Witcher", DOCS + "/saves",
        "native_c/Users/Player/AppData", "native_c/Users/Player/AppData/Local",
        "native_c/Users/Player/AppData/Local/The Witcher"};

    /** `moved` adds up over calls, the rest is what holds now. */
    void run(File data) {
        failed.clear();
        saves.clear();
        for (String rel : DIRS) {
            File dir = find(data, rel);
            if (dir == null || !dir.isDirectory() || under(failed, rel) || !refused(dir)) continue;
            File old = moveAside(dir, rel);
            if (old == null || !dir.mkdir()) failed.add(rel);
            else copyBack(old, dir);
        }
        settings(data, "");
        for (String rel : new String[] {"userdata", "userdata/ini"}) settings(data, rel);
        File dir = find(data, DOCS + "/saves");
        File[] list = dir == null ? null : dir.listFiles();
        if (list != null) {
            for (File f : list) {
                if (f.isFile() && refused(f, StandardOpenOption.READ)) {
                    saves.add(DOCS + "/saves");
                    break;
                }
            }
        }
    }

    /** Settings files in `rel` (in the data folder itself only witcherre.ini) that cannot be opened. */
    private void settings(File data, String rel) {
        File dir = rel.isEmpty() ? data : find(data, rel);
        File[] list = dir == null || under(failed, rel) ? null : dir.listFiles();
        if (list == null) return;
        for (File f : list) {
            String name = f.getName();
            // ".locked": moved before
            if (rel.isEmpty() ? !name.equals("witcherre.ini") : name.contains(".locked")) continue;
            if (!f.isFile() || !refused(f, StandardOpenOption.READ, StandardOpenOption.WRITE)) continue;
            String path = rel.isEmpty() ? name : rel + "/" + name;
            File old = moveAside(f, path);
            if (old == null) failed.add(path);
            else copyBack(old, f);
        }
    }

    /** The new name; null: not possible. */
    private File moveAside(File f, String rel) {
        File to = new File(f.getParentFile(), f.getName() + ".locked");
        for (int i = 2; Files.exists(to.toPath(), LinkOption.NOFOLLOW_LINKS); i++) {
            if (i > 99) return null;
            to = new File(f.getParentFile(), f.getName() + ".locked" + i);
        }
        // rename(2): Files.move refuses a folder that cannot be written. The exists() above keeps it from overwriting.
        if (!f.renameTo(to)) return null;
        moved.add(rel + " -> " + to.getName());
        return to;
    }

    /** What can be read (a folder may only refuse writing) goes on working: saves that loaded until now still do. */
    private static void copyBack(File from, File to) {
        if (from.isDirectory()) {
            File[] list = from.listFiles();
            if (list == null || !to.isDirectory() && !to.mkdir()) return;
            for (File f : list) copyBack(f, new File(to, f.getName()));
        } else if (!from.getName().toLowerCase(java.util.Locale.ROOT).endsWith(".adv")) {  // big, and read from the game folder
            try (java.io.InputStream in = Files.newInputStream(from.toPath())) {
                Files.copy(in, to.toPath());
                to.setLastModified(from.lastModified());  // the game sorts saves by it
            } catch (IOException e) {
                if (to.exists()) to.delete();  // half a file (full disk); the original is still there
            }
        }
    }

    private static boolean under(List<String> dirs, String rel) {
        for (String d : dirs) if (rel.equals(d) || rel.startsWith(d + "/")) return true;
        return false;
    }

    /** Access really refused: not a full disk, a read-only or missing storage. */
    static boolean denied(IOException e) {
        return e instanceof AccessDeniedException || (e instanceof FileSystemException
                && "Operation not permitted".equals(((FileSystemException) e).getReason()));
    }

    /** A folder that cannot be listed or written into. */
    private static boolean refused(File dir) {
        try {
            Files.newDirectoryStream(dir.toPath()).close();
            Files.delete(Files.createTempFile(dir.toPath(), ".probe", null));
            return false;
        } catch (IOException e) {
            return denied(e);
        }
    }

    private static boolean refused(File file, StandardOpenOption... how) {
        try {
            Files.newByteChannel(file.toPath(), how).close();
            return false;
        } catch (IOException e) {
            return denied(e);
        }
    }

    /** `rel` under `dir`, each component matched ignoring case (as the native side does); null if absent. */
    private static File find(File dir, String rel) {
        File cur = dir;
        for (String part : rel.split("/")) {
            File next = new File(cur, part);
            if (!next.exists()) {
                String[] names = cur.list();
                next = null;
                if (names != null) {
                    for (String n : names) if (n.equalsIgnoreCase(part)) next = new File(cur, n);
                }
                if (next == null) return null;
            }
            cur = next;
        }
        return cur;
    }
}
