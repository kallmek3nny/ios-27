package org.ios27.host;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/** JVM contract tests for GuestLocation atomic GPS bridge & throttling. */
public final class GuestLocationTest {
    private static int checks;
    private static void check(boolean condition, String what) {
        ++checks;
        if (!condition) throw new AssertionError(what);
    }

    public static void main(String[] args) throws Exception {
        check(GuestLocation.validCoords(37.3346, -122.0090), "Apple Park coords valid");
        check(!GuestLocation.validCoords(91.0, 0.0), "latitude > 90 rejected");
        check(!GuestLocation.validCoords(0.0, -181.0), "longitude < -180 rejected");
        check(!GuestLocation.validCoords(Double.NaN, 0.0), "NaN rejected");
        double d = GuestLocation.distanceMeters(37.3346, -122.0090, 37.3355, -122.0090);
        check(d > 95.0 && d < 105.0, "haversine ~100m accuracy: " + d);

        File temp = Files.createTempDirectory("ios27-gps-test").toFile();
        try {
            GuestLocation bridge = new GuestLocation(temp, 2000L, 5.0);
            check(!bridge.publish(999.0, 0.0, 1000L), "invalid fix ignored");
            check(bridge.publish(37.334600, -122.009000, 1000L), "first valid fix written");
            File trigger = new File(new File(temp, "tmp"), "x86sim-openurl");
            String body = new String(Files.readAllBytes(trigger.toPath()), StandardCharsets.UTF_8);
            check(body.startsWith("req gps00001 ") && body.contains("\"lat\":37.334600") && body.contains("\"lon\":-122.009000"),
                    "trigger JSON matches openurl protocol: " + body);

            // Throttled by time (< 2000ms)
            check(!bridge.publish(37.340000, -122.009000, 2500L), "fix inside minInterval skipped");
            // Throttled by distance (< 5m)
            check(!bridge.publish(37.334610, -122.009000, 4000L), "sub-5m jitter skipped");
            // Accepted once both time & distance pass
            check(bridge.publish(37.335600, -122.010000, 4500L), "moved fix accepted");
            String body2 = new String(Files.readAllBytes(trigger.toPath()), StandardCharsets.UTF_8);
            check(body2.contains("\"lat\":37.335600"), "second fix atomically replaced trigger");

            bridge.clear();
            String body3 = new String(Files.readAllBytes(trigger.toPath()), StandardCharsets.UTF_8);
            check(body3.contains("\"clear\":true"), "clear writes clear command");
            check(bridge.publish(37.335600, -122.010000, 4600L), "post-clear publish succeeds immediately");
        } finally {
            File tmp = new File(temp, "tmp");
            File[] kids = tmp.listFiles();
            if (kids != null) for (File f : kids) f.delete();
            tmp.delete();
            temp.delete();
        }
        System.out.println("GuestLocation: " + checks + " assertions passed");
    }
}
