// PC test of android/java/com/witcherre/game/FolderRepair.java (not as root, which ignores the modes):
//   javac -d /tmp/frt android/java/com/witcherre/game/FolderRepair.java tests/FolderRepairTest.java
//   java -cp /tmp/frt com.witcherre.game.FolderRepairTest
// With an argument (a full or read-only mount, any user): checks that nothing is moved there.
package com.witcherre.game;

import java.io.File;
import java.io.IOException;
import java.nio.file.AccessDeniedException;
import java.nio.file.FileSystemException;
import java.nio.file.Files;
import java.util.Arrays;

public class FolderRepairTest {
    static final String DOCS = "native_c/Users/Player/Documents/The Witcher";

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    static File dir(File root, String rel) {
        File d = new File(root, rel);
        check(d.isDirectory() || d.mkdirs(), "mkdirs " + d);
        return d;
    }

    static File file(File root, String rel) throws IOException {
        dir(root, new File(rel).getParent() == null ? "." : new File(rel).getParent());
        File f = new File(root, rel);
        Files.write(f.toPath(), rel.getBytes());
        return f;
    }

    static void mode(File f, boolean r, boolean w, boolean x) {
        f.setReadable(r, false);
        f.setWritable(w, false);
        f.setExecutable(x, false);
    }

    static File fresh() throws IOException {
        return Files.createTempDirectory("frt").toFile();
    }

    static FolderRepair run(File data) {
        FolderRepair r = new FolderRepair();
        r.run(data);
        return r;
    }

    public static void main(String[] args) throws IOException {
        if (args.length > 0) {
            FolderRepair r = run(new File(args[0]));
            check(r.moved.isEmpty() && r.failed.isEmpty(), "moved on " + args[0] + ": " + r.moved + r.failed);
            System.out.println("ok: nothing moved");
            return;
        }
        check(!FolderRepair.denied(new FileSystemException("p", null, "No space left on device")), "ENOSPC");
        check(!FolderRepair.denied(new FileSystemException("p", null, "Read-only file system")), "EROFS");
        check(FolderRepair.denied(new AccessDeniedException("p")), "EACCES");

        File d = fresh();  // all fine
        file(d, "userdata/registry.txt");
        file(d, DOCS + "/saves/a.TheWitcherSave");
        FolderRepair r = run(d);
        check(r.moved.isEmpty() && r.failed.isEmpty() && r.saves.isEmpty(), "healthy");
        check(dir(d, "userdata").list().length == 1, "probe left behind");

        // mode 000, read-only, other case, name taken; the outermost one is enough
        d = fresh();
        file(d, "userdata/registry.txt");
        file(d, "userdata.locked/old");
        mode(new File(d, "userdata"), false, false, false);
        file(d, "Native_C/Users/Public/Documents/The Witcher/x.adv");
        mode(new File(d, "Native_C/Users/Public/Documents"), false, false, false);
        mode(new File(d, "Native_C/Users/Public"), true, false, true);
        r = run(d);
        check(r.failed.isEmpty() && r.moved.equals(Arrays.asList("userdata -> userdata.locked2",
                "native_c/Users/Public -> Public.locked")), "repair " + r.moved + r.failed);
        check(dir(d, "userdata").list().length == 0, "fresh userdata");
        check(new File(d, "userdata.locked/old").isFile(), "old .locked kept");
        mode(new File(d, "userdata.locked2"), true, true, true);
        check(new File(d, "userdata.locked2/registry.txt").isFile(), "content kept");
        check(new File(d, "Native_C/Users/Public").list().length == 0, "fresh Public");
        r.run(d);
        check(r.moved.size() == 2 && r.failed.isEmpty(), "second run");

        // read-only: what loaded until now still does, adventures stay where they are
        d = fresh();
        File save = file(d, DOCS + "/saves/a.TheWitcherSave");
        save.setLastModified(1000000000000L);
        file(d, "native_c/Users/Public/Documents/The Witcher/x.adv");
        mode(new File(d, "native_c"), true, false, true);
        r = run(d);
        check(r.failed.isEmpty() && r.moved.equals(Arrays.asList("native_c -> native_c.locked")), "read-only " + r.moved);
        check(new String(Files.readAllBytes(save.toPath())).equals(DOCS + "/saves/a.TheWitcherSave")
                && save.lastModified() == 1000000000000L && save.canWrite(), "save copied back");
        check(new File(d, "native_c.locked/" + DOCS.substring(9) + "/saves/a.TheWitcherSave").isFile(), "original kept");
        check(!new File(d, "native_c/Users/Public/Documents/The Witcher/x.adv").exists(), "adventure not copied");

        // files: settings moved aside, an adventure stays, an unreadable save is only named
        d = fresh();
        for (String f : new String[] {"userdata/registry.txt", "userdata/ini/a.ini", "witcherre.ini",
                "native_c/Users/Public/Documents/The Witcher/x.adv", DOCS + "/saves/a.TheWitcherSave"}) {
            mode(file(d, f), false, false, false);
        }
        r = run(d);
        check(r.failed.isEmpty() && r.moved.size() == 3, "files " + r.moved + r.failed);
        check(new File(d, "userdata/registry.txt.locked").exists() && new File(d, "witcherre.ini.locked").exists()
                && new File(d, "userdata/ini/a.ini.locked").exists(), "settings aside");
        check(new File(d, "native_c/Users/Public/Documents/The Witcher/x.adv").exists(), "adv stays");
        check(new File(d, DOCS + "/saves/a.TheWitcherSave").exists() && r.saves.size() == 1, "save named");
        r.run(d);
        check(r.moved.size() == 3, ".locked files are left alone");

        // the parent cannot be written: the rename fails, nothing below is tried
        d = fresh();
        file(d, "userdata/registry.txt");
        mode(new File(d, "userdata"), false, false, false);
        mode(d, true, false, true);
        r = run(d);
        check(r.moved.isEmpty() && r.failed.equals(Arrays.asList("userdata")), "failed " + r.moved + r.failed);
        mode(d, true, true, true);
        System.out.println("ok");
    }
}
