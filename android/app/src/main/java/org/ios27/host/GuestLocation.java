package org.ios27.host;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.Locale;

/**
 * Atomic, throttled bridge forwarding Android GPS fixes into the in-guest
 * openurl helper (<data>/tmp/x86sim-openurl) for CoreLocation / Apple Maps.
 */
final class GuestLocation {
    private static final double EARTH_RADIUS_M = 6371000.0;

    private final File tmpDir;
    private final long minIntervalMs;
    private final double minDistanceM;
    private long lastSentMs = Long.MIN_VALUE;
    private double lastLat = Double.NaN;
    private double lastLon = Double.NaN;
    private int seq;

    GuestLocation(File dataDir, long minIntervalMs, double minDistanceM) {
        if (dataDir == null) throw new IllegalArgumentException("dataDir required");
        if (minIntervalMs < 0 || minDistanceM < 0) throw new IllegalArgumentException("Negative throttle");
        this.tmpDir = new File(dataDir, "tmp");
        this.minIntervalMs = minIntervalMs;
        this.minDistanceM = minDistanceM;
    }

    static double distanceMeters(double lat1, double lon1, double lat2, double lon2) {
        double dLat = Math.toRadians(lat2 - lat1);
        double dLon = Math.toRadians(lon2 - lon1);
        double a = Math.sin(dLat / 2) * Math.sin(dLat / 2)
                + Math.cos(Math.toRadians(lat1)) * Math.cos(Math.toRadians(lat2))
                * Math.sin(dLon / 2) * Math.sin(dLon / 2);
        return 2.0 * EARTH_RADIUS_M * Math.atan2(Math.sqrt(a), Math.sqrt(Math.max(0.0, 1.0 - a)));
    }

    static boolean validCoords(double lat, double lon) {
        return Double.isFinite(lat) && Double.isFinite(lon)
                && lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0;
    }

    /**
     * Atomically writes a simulated location request if coordinates are valid
     * and either this is the first fix or both time & distance thresholds elapsed.
     */
    synchronized boolean publish(double lat, double lon, long nowMs) throws IOException {
        if (!validCoords(lat, lon)) return false;
        if (lastSentMs != Long.MIN_VALUE) {
            if (nowMs - lastSentMs < minIntervalMs) return false;
            if (distanceMeters(lastLat, lastLon, lat, lon) < minDistanceM) return false;
        }
        String rid = String.format(Locale.ROOT, "gps%05x", (++seq) & 0xfffff);
        String line = String.format(Locale.ROOT,
                "req %s {\"cmd\":\"location\",\"lat\":%.6f,\"lon\":%.6f}\n", rid, lat, lon);
        writeAtomic(line);
        lastSentMs = nowMs;
        lastLat = lat;
        lastLon = lon;
        return true;
    }

    synchronized void clear() throws IOException {
        String rid = String.format(Locale.ROOT, "clr%05x", (++seq) & 0xfffff);
        writeAtomic("req " + rid + " {\"cmd\":\"location\",\"clear\":true}\n");
        lastSentMs = Long.MIN_VALUE;
        lastLat = Double.NaN;
        lastLon = Double.NaN;
    }

    private void writeAtomic(String content) throws IOException {
        if (!tmpDir.isDirectory() && !tmpDir.mkdirs() && !tmpDir.isDirectory()) {
            throw new IOException("Unable to create " + tmpDir);
        }
        File staging = new File(tmpDir, "x86sim-openurl.new");
        File target = new File(tmpDir, "x86sim-openurl");
        try (FileOutputStream out = new FileOutputStream(staging)) {
            out.write(content.getBytes(StandardCharsets.UTF_8));
            out.getFD().sync();
        }
        Files.move(staging.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }
}
