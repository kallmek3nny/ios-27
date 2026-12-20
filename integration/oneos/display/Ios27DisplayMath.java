package org.ios27.oneosdisplay;

/**
 * Pure aspect-fit layout and SFBR v1/v2 ring header math shared by
 * OneOSIos27Display (SurfaceFlinger BLAST-layer fullscreen presenter).
 * Kept free of Android framework classes so it is unit-tested on host JVM.
 */
public final class Ios27DisplayMath {
    public static final int SFBR_MAGIC = 0x52424653; // "SFBR" little-endian
    public static final int RING_HEADER_SIZE = 4096;
    public static final int RING_SLOTS = 4;
    public static final int MAX_DIM = 8192;
    public static final long MAX_PIXELS = 16777216L;
    public static final int MAX_STRIDE = 32768;
    public static final long MAX_SLOT_BYTES = 134217728L;

    public static final class RectI {
        public final int left, top, right, bottom;
        public RectI(int left, int top, int right, int bottom) {
            this.left = left; this.top = top; this.right = right; this.bottom = bottom;
        }
        public int width() { return right - left; }
        public int height() { return bottom - top; }
    }

    private Ios27DisplayMath() {}

    /**
     * Computes a centered aspect-fit rectangle inside a {@code displayW x displayH}
     * physical panel for an iOS {@code frameW x frameH} framebuffer.
     */
    public static RectI fitCenter(int displayW, int displayH, int frameW, int frameH) {
        if (displayW <= 0 || displayH <= 0 || frameW <= 0 || frameH <= 0) {
            throw new IllegalArgumentException("Non-positive display/frame dimensions");
        }
        double scale = fitCenterScale(displayW, displayH, frameW, frameH);
        int drawW = Math.max(1, (int) Math.round(frameW * scale));
        int drawH = Math.max(1, (int) Math.round(frameH * scale));
        if (drawW > displayW) drawW = displayW;
        if (drawH > displayH) drawH = displayH;
        int left = (displayW - drawW) / 2;
        int top = (displayH - drawH) / 2;
        return new RectI(left, top, left + drawW, top + drawH);
    }

    /** Uniform Hardware Composer scale factor fitting {@code frameW x frameH} inside {@code displayW x displayH}. */
    public static float fitCenterScale(int displayW, int displayH, int frameW, int frameH) {
        if (displayW <= 0 || displayH <= 0 || frameW <= 0 || frameH <= 0) {
            throw new IllegalArgumentException("Non-positive display/frame dimensions");
        }
        return (float) Math.min((double) displayW / frameW, (double) displayH / frameH);
    }

    public static boolean validFrame(int width, int height, int stride) {
        return width > 0 && height > 0 && width <= MAX_DIM && height <= MAX_DIM
                && (long) width * height <= MAX_PIXELS
                && stride >= width * 4 && stride <= MAX_STRIDE && (stride & 3) == 0
                && (long) stride * height <= MAX_SLOT_BYTES;
    }

    public static boolean validRingHeader(int magic, int version, int nslots, int slotBytes, long fileSize) {
        return magic == SFBR_MAGIC
                && (version == 1 || version == 2)
                && nslots == RING_SLOTS
                && slotBytes > 0 && slotBytes <= MAX_SLOT_BYTES
                && (slotBytes & 4095) == 0
                && fileSize == RING_HEADER_SIZE + (long) RING_SLOTS * slotBytes;
    }
}
