package org.ios27.host;

/** JVM contract tests for DeviceOrientation accelerometer classification & hysteresis. */
public final class DeviceOrientationTest {
    private static int checks;
    private static void check(boolean condition, String what) {
        ++checks;
        if (!condition) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        // Basic axis classification
        check(DeviceOrientation.PORTRAIT.equals(DeviceOrientation.classify(0f, 9.8f, 0.5f)),
                "upright portrait recognized");
        check(DeviceOrientation.LANDSCAPE_LEFT.equals(DeviceOrientation.classify(9.7f, 0.2f, 0.5f)),
                "landscape left recognized");
        check(DeviceOrientation.LANDSCAPE_RIGHT.equals(DeviceOrientation.classify(-9.7f, 0.1f, 0.5f)),
                "landscape right recognized");
        // Flat on table & ambiguous 45-degree tilt rejected
        check(DeviceOrientation.classify(0.3f, 0.4f, 9.8f) == null, "flat face-up ignored");
        check(DeviceOrientation.classify(0.2f, 0.2f, -9.8f) == null, "flat face-down ignored");
        check(DeviceOrientation.classify(6.9f, 6.9f, 0f) == null, "45-degree diagonal ignored");
        check(DeviceOrientation.classify(0f, 0f, 0f) == null, "freefall ignored");
        check(DeviceOrientation.classify(Float.NaN, 9.8f, 0f) == null, "NaN ignored");

        // Debounce / hysteresis
        DeviceOrientation tracker = new DeviceOrientation(750L);
        check(tracker.update(0f, 9.8f, 0f, 1000L) == null, "initial portrait emits nothing");
        check(tracker.update(9.5f, 0.3f, 0f, 1100L) == null, "first landscape sample waits for hold");
        check(tracker.update(9.6f, 0.1f, 0f, 1600L) == null, "still under 750ms hold");
        String cmd = tracker.update(9.6f, 0.2f, 0f, 1850L);
        check(DeviceOrientation.LANDSCAPE_LEFT.equals(cmd), "emits landscapeLeft after 750ms hold");
        check(tracker.update(9.7f, 0.0f, 0f, 2500L) == null, "steady landscape does not re-emit");

        // Transient bounce resets debounce timer
        check(tracker.update(0f, 9.8f, 0f, 3000L) == null, "start portrait candidate");
        check(tracker.update(0f, 0f, 9.8f, 3400L) == null, "flat sample clears candidate");
        check(tracker.update(0f, 9.8f, 0f, 3500L) == null, "restarted portrait candidate must wait full hold");
        check(tracker.update(0f, 9.8f, 0f, 4100L) == null, "600ms after restart still held");
        check(DeviceOrientation.PORTRAIT.equals(tracker.update(0f, 9.8f, 0f, 4250L)),
                "emits portrait 750ms after restart");

        tracker.reset(DeviceOrientation.LANDSCAPE_RIGHT);
        check(DeviceOrientation.LANDSCAPE_RIGHT.equals(tracker.current()), "reset updates current");
        boolean rejected = false;
        try { tracker.reset("bogus"); } catch (IllegalArgumentException ignored) { rejected = true; }
        check(rejected, "invalid reset rejected");

        System.out.println("DeviceOrientation: " + checks + " assertions passed");
    }
}
