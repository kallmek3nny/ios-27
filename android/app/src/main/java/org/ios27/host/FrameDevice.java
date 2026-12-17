package org.ios27.host;

import java.io.File;

/**
 * Chooses the simulator device directory (under the app's files directory)
 * whose framebuffer the preview shows.
 *
 * An explicit, valid name is used as given. Otherwise the preview follows the
 * staged device that published a frame most recently; with no frame yet it
 * waits on the SpringBoard UI device, then the minimal device, whichever is
 * staged, and finally on the UI device's name.
 */
public final class FrameDevice {
    /** The device the SpringBoard UI boot uses (simulator-device-ui.json). */
    public static final String UI = "ios27-device-ui";
    /** The minimal device used by the earlier simulator bootstrap. */
    public static final String MINIMAL = "ios27-device-min";
    private static final String[] KNOWN = {UI, MINIMAL};

    private FrameDevice() {}

    public static boolean validName(String name) {
        return name != null && name.matches("[A-Za-z0-9_-]{1,64}");
    }

    /** @return the device to read, or null if the requested name is invalid */
    public static String choose(File filesDir, String requested) {
        if (requested != null) return validName(requested) ? requested : null;
        String newest = null;
        long newestTime = Long.MIN_VALUE;
        for (String name : KNOWN) {
            File data = new File(new File(filesDir, name), "data");
            for (String frame : new String[]{"framebuffer.ring", "framebuffer.bgra"}) {
                File file = new File(data, frame);
                long modified = file.isFile() ? file.lastModified() : 0;
                if (modified > 0 && modified > newestTime) {
                    newest = name;
                    newestTime = modified;
                }
            }
        }
        if (newest != null) return newest;
        for (String name : KNOWN) {
            if (new File(filesDir, name).isDirectory()) return name;
        }
        return UI;
    }
}
