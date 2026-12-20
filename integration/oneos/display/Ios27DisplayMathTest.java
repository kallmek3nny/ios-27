package org.ios27.oneosdisplay;

/** Host JVM unit tests for Ios27DisplayMath (aspect-fit letterboxing & SFBR ring contracts). */
public final class Ios27DisplayMathTest {
    private static int checks;
    private static void check(boolean cond, String msg) {
        ++checks;
        if (!cond) throw new AssertionError(msg);
    }

    public static void main(String[] args) {
        // Galaxy S25+ (1440x3120) hosting iPhone 17 iOS 27 (1206x2622): height-limited aspect fit
        Ios27DisplayMath.RectI r = Ios27DisplayMath.fitCenter(1440, 3120, 1206, 2622);
        check(r.height() == 3120, "fills full S25+ height: " + r.height());
        check(r.width() == 1435, "preserves iOS 27 aspect ratio width: " + r.width());
        check(r.left == 2 && r.top == 0, "centered horizontally with 2px pillarbox");
        float sc = Ios27DisplayMath.fitCenterScale(1440, 3120, 1206, 2622);
        check(Math.abs(sc - (3120f / 2622f)) < 1e-4f, "HWC portrait scale: " + sc);

        // Landscape iOS frame (2622x1206) inside portrait panel (1440x3120): width-limited
        Ios27DisplayMath.RectI land = Ios27DisplayMath.fitCenter(1440, 3120, 2622, 1206);
        check(land.width() == 1440, "fills width in landscape: " + land.width());
        check(land.height() == 662, "preserves landscape height: " + land.height());
        check(land.left == 0 && land.top == 1229, "centered vertically");

        // Exact match 1:1
        Ios27DisplayMath.RectI exact = Ios27DisplayMath.fitCenter(1206, 2622, 1206, 2622);
        check(exact.left == 0 && exact.top == 0 && exact.width() == 1206 && exact.height() == 2622, "exact 1:1 match");

        // Reject invalid dimensions
        boolean threw = false;
        try { Ios27DisplayMath.fitCenter(0, 100, 100, 100); }
        catch (IllegalArgumentException ignored) { threw = true; }
        check(threw, "zero display width rejected");

        // Frame & SFBR ring validation
        check(Ios27DisplayMath.validFrame(1206, 2622, 4864), "iPhone 17 BGRA stride valid");
        check(!Ios27DisplayMath.validFrame(1206, 2622, 4820), "stride smaller than width*4 rejected");
        check(!Ios27DisplayMath.validFrame(1206, 2622, 4865), "unaligned stride rejected");
        int slotBytes = (4864 * 2622 + 4095) & ~4095;
        long totalSize = Ios27DisplayMath.RING_HEADER_SIZE + 4L * slotBytes;
        check(Ios27DisplayMath.validRingHeader(Ios27DisplayMath.SFBR_MAGIC, 2, 4, slotBytes, totalSize),
                "SFBR v2 ring header valid");
        check(!Ios27DisplayMath.validRingHeader(0x12345678, 2, 4, slotBytes, totalSize), "bad magic rejected");
        check(!Ios27DisplayMath.validRingHeader(Ios27DisplayMath.SFBR_MAGIC, 3, 4, slotBytes, totalSize), "bad version rejected");
        check(!Ios27DisplayMath.validRingHeader(Ios27DisplayMath.SFBR_MAGIC, 2, 4, slotBytes, totalSize - 1), "truncated ring rejected");

        System.out.println("Ios27DisplayMath: " + checks + " assertions passed");
    }
}
