package org.ios27.host;

/**
 * Classifies Android accelerometer readings (m/s^2) into iOS SimulatorHID
 * orientation commands with flat-table rejection and time-based hysteresis.
 */
final class DeviceOrientation {
    static final String PORTRAIT = "orientation portrait";
    static final String LANDSCAPE_LEFT = "orientation landscapeLeft";
    static final String LANDSCAPE_RIGHT = "orientation landscapeRight";

    private static final float MIN_GRAVITY_SQ = 5.0f * 5.0f;
    private static final float MAX_FLAT_Z = 7.8f;
    private static final float DOMINANT_AXIS = 6.2f;
    private static final float MINOR_AXIS_CAP = 4.5f;

    private final long holdMillis;
    private String current = PORTRAIT;
    private String candidate;
    private long candidateSinceMs;

    DeviceOrientation(long holdMillis) {
        if (holdMillis < 0) throw new IllegalArgumentException("Negative holdMillis");
        this.holdMillis = holdMillis;
    }

    /** Pure classification of one gravity vector, or null if ambiguous/flat. */
    static String classify(float ax, float ay, float az) {
        if (!Float.isFinite(ax) || !Float.isFinite(ay) || !Float.isFinite(az)) return null;
        float magSq = ax * ax + ay * ay + az * az;
        if (magSq < MIN_GRAVITY_SQ) return null;
        if (Math.abs(az) > MAX_FLAT_Z) return null;
        float absX = Math.abs(ax), absY = Math.abs(ay);
        if (ay >= DOMINANT_AXIS && absX <= MINOR_AXIS_CAP) return PORTRAIT;
        if (ax >= DOMINANT_AXIS && absY <= MINOR_AXIS_CAP) return LANDSCAPE_LEFT;
        if (ax <= -DOMINANT_AXIS && absY <= MINOR_AXIS_CAP) return LANDSCAPE_RIGHT;
        return null;
    }

    /**
     * Feed a sensor sample at {@code nowMs}. Returns a new simhid orientation
     * command when the device orientation changes cleanly, or null otherwise.
     */
    String update(float ax, float ay, float az, long nowMs) {
        String next = classify(ax, ay, az);
        if (next == null || next.equals(current)) {
            candidate = null;
            return null;
        }
        if (!next.equals(candidate)) {
            candidate = next;
            candidateSinceMs = nowMs;
            if (holdMillis > 0) return null;
        }
        if (nowMs - candidateSinceMs < holdMillis) return null;
        current = next;
        candidate = null;
        return current;
    }

    String current() { return current; }

    void reset(String orientation) {
        if (!(PORTRAIT.equals(orientation) || LANDSCAPE_LEFT.equals(orientation) || LANDSCAPE_RIGHT.equals(orientation))) {
            throw new IllegalArgumentException("Unknown orientation: " + orientation);
        }
        current = orientation;
        candidate = null;
    }
}
