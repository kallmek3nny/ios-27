package org.ios27.host;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

/** Standalone JVM contract test; does not need an Android activity or device. */
public final class FrameDeviceTest {
    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
    private static File frame(File files, String device, String name, long modified) throws IOException {
        File data = new File(new File(files, device), "data");
        if (!data.isDirectory() && !data.mkdirs()) throw new IOException("mkdirs " + data);
        File file = new File(data, name);
        Files.write(file.toPath(), new byte[]{1});
        if (!file.setLastModified(modified)) throw new IOException("setLastModified " + file);
        return file;
    }
    private static void delete(File file) {
        File[] children = file.listFiles();
        if (children != null) for (File child : children) delete(child);
        if (!file.delete() && file.exists()) throw new AssertionError("cannot delete " + file);
    }
    public static void main(String[] args) throws Exception {
        File files = Files.createTempDirectory("frame-device").toFile();
        try {
            // nothing staged yet: wait on the SpringBoard UI device
            check(FrameDevice.UI.equals(FrameDevice.choose(files, null)), "default without devices");
            // an explicit valid name always wins; an invalid one is refused
            check("custom-1".equals(FrameDevice.choose(files, "custom-1")), "explicit device");
            check(FrameDevice.choose(files, "../escape") == null, "path traversal accepted");
            check(FrameDevice.choose(files, "") == null, "empty name accepted");
            check(FrameDevice.choose(files, "a/b") == null, "separator accepted");
            // only the minimal device is staged, without frames
            check(new File(files, FrameDevice.MINIMAL).mkdirs(), "mkdir minimal");
            check(FrameDevice.MINIMAL.equals(FrameDevice.choose(files, null)), "staged minimal device");
            // the UI device staged too: prefer it while neither has a frame
            check(new File(files, FrameDevice.UI).mkdirs(), "mkdir ui");
            check(FrameDevice.UI.equals(FrameDevice.choose(files, null)), "prefer UI device");
            // follow the device that published most recently, ring or snapshot
            frame(files, FrameDevice.MINIMAL, "framebuffer.bgra", 2_000_000_000_000L);
            check(FrameDevice.MINIMAL.equals(FrameDevice.choose(files, null)), "minimal frame only");
            frame(files, FrameDevice.UI, "framebuffer.ring", 2_000_000_100_000L);
            check(FrameDevice.UI.equals(FrameDevice.choose(files, null)), "newer UI ring");
            frame(files, FrameDevice.MINIMAL, "framebuffer.ring", 2_000_000_200_000L);
            check(FrameDevice.MINIMAL.equals(FrameDevice.choose(files, null)), "newer minimal ring");
            System.out.println("Frame device selection: 10 contracts passed");
        } finally {
            delete(files);
        }
    }
}
