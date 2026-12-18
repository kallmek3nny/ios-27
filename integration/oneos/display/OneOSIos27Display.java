package org.ios27.oneosdisplay;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.view.Surface;
import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/**
 * Framework-independent fullscreen SurfaceFlinger BLAST-layer presenter for
 * native iOS 27 inside OneOS (runs via app_process64 while One UI's zygote
 * and system_server are stopped; requires zero ActivityManager/WindowManager).
 *
 * Usage:
 *   CLASSPATH=/data/local/tmp/oneos/ios27/OneOSIos27Display.dex \
 *     app_process64 /system/bin org.ios27.oneosdisplay.OneOSIos27Display \
 *     <ios27-data-dir> <stop-file> [ready-file] [fps]
 */
public final class OneOSIos27Display {
    private static final int METADATA_SIZE = 272;
    private final ByteBuffer before = ByteBuffer.allocateDirect(METADATA_SIZE).order(ByteOrder.LITTLE_ENDIAN);
    private final ByteBuffer after = ByteBuffer.allocateDirect(METADATA_SIZE).order(ByteOrder.LITTLE_ENDIAN);
    private ByteBuffer pixels;
    private int[] argb;
    private long lastSequence;
    private long lastProducer;
    private long lastFallbackMtime = -1;
    private int frameW, frameH;

    private static Object call(Object o, String name, Class<?>[] types, Object... args) throws Exception {
        return o.getClass().getMethod(name, types).invoke(o, args);
    }

    private static void readFully(FileChannel ch, ByteBuffer dst, long offset) throws IOException {
        while (dst.hasRemaining()) {
            int n = ch.read(dst, offset);
            if (n <= 0) throw new IOException("Truncated ring");
            offset += n;
        }
        dst.flip();
    }

    private boolean readRing(File ringFile) throws IOException {
        try (FileInputStream in = new FileInputStream(ringFile); FileChannel ch = in.getChannel()) {
            before.clear();
            readFully(ch, before, 0);
            int magic = before.getInt(0);
            int version = before.getInt(4);
            int nslots = before.getInt(8);
            int slotBytes = before.getInt(12);
            if (!Ios27DisplayMath.validRingHeader(magic, version, nslots, slotBytes, ch.size())) {
                return false;
            }
            long seq = before.getLong(32);
            int latest = before.getInt(40);
            long producer = before.getLong(264);
            if (seq == 0 || latest < 0 || latest >= Ios27DisplayMath.RING_SLOTS) return false;
            int slotOff = 64 + latest * 32;
            if (before.getLong(slotOff) != seq) return false;
            if (seq == lastSequence && producer == lastProducer) return false;
            int w = before.getInt(slotOff + 16);
            int h = before.getInt(slotOff + 20);
            int stride = before.getInt(slotOff + 24);
            if (!Ios27DisplayMath.validFrame(w, h, stride)) return false;
            int len = stride * h;
            if (len > slotBytes) return false;
            if (pixels == null || pixels.capacity() != len) {
                pixels = ByteBuffer.allocateDirect(len).order(ByteOrder.LITTLE_ENDIAN);
            }
            pixels.clear();
            readFully(ch, pixels, Ios27DisplayMath.RING_HEADER_SIZE + (long) latest * slotBytes);
            after.clear();
            readFully(ch, after, 0);
            if (after.getLong(32) != seq || after.getInt(40) != latest || after.getLong(264) != producer) {
                return false;
            }
            for (int o = 0; o < 32; o += 8) {
                if (after.getLong(slotOff + o) != before.getLong(slotOff + o)) return false;
            }
            if (argb == null || argb.length != w * h) argb = new int[w * h];
            IntBuffer words = pixels.asIntBuffer();
            int strideWords = stride / 4;
            for (int y = 0; y < h; y++) {
                words.position(y * strideWords);
                words.get(argb, y * w, w);
            }
            frameW = w;
            frameH = h;
            lastSequence = seq;
            lastProducer = producer;
            return true;
        }
    }

    private boolean readFallback(File bgraFile) throws IOException {
        long mtime = bgraFile.lastModified();
        if (mtime <= 0 || mtime == lastFallbackMtime) return false;
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(new FileInputStream(bgraFile)))) {
            int w = Integer.reverseBytes(in.readInt());
            int h = Integer.reverseBytes(in.readInt());
            int stride = Integer.reverseBytes(in.readInt());
            long seq = Integer.toUnsignedLong(Integer.reverseBytes(in.readInt()));
            if (!Ios27DisplayMath.validFrame(w, h, stride)) return false;
            if (argb == null || argb.length != w * h) argb = new int[w * h];
            byte[] row = new byte[stride];
            for (int y = 0; y < h; y++) {
                in.readFully(row);
                int base = y * w;
                for (int x = 0; x < w; x++) {
                    int p = x * 4;
                    argb[base + x] = (row[p] & 255) | ((row[p + 1] & 255) << 8)
                            | ((row[p + 2] & 255) << 16) | ((row[p + 3] & 255) << 24);
                }
            }
            frameW = w;
            frameH = h;
            lastSequence = seq;
            lastFallbackMtime = mtime;
            return true;
        }
    }

    private static int[] panelDimensions() throws Exception {
        try {
            Class<?> dm = Class.forName("android.hardware.display.DisplayManagerGlobal");
            Object inst = dm.getMethod("getInstance").invoke(null);
            Object info = dm.getMethod("getDisplayInfo", int.class).invoke(inst, 0);
            int w = info.getClass().getField("logicalWidth").getInt(info);
            int h = info.getClass().getField("logicalHeight").getInt(info);
            if (w > 0 && h > 0) return new int[]{w, h};
        } catch (Exception ignored) {
            // Expected when system_server is stopped in OneOS container mode.
        }
        Class<?> sc = Class.forName("android.view.SurfaceControl");
        long[] ids = (long[]) sc.getMethod("getPhysicalDisplayIds").invoke(null);
        Object info = sc.getMethod("getDynamicDisplayInfo", long.class).invoke(null, ids[0]);
        int active = info.getClass().getField("activeDisplayModeId").getInt(info);
        Object[] modes = (Object[]) info.getClass().getField("supportedDisplayModes").get(info);
        for (Object mode : modes) {
            if (mode.getClass().getField("id").getInt(mode) == active) {
                return new int[]{
                        mode.getClass().getField("width").getInt(mode),
                        mode.getClass().getField("height").getInt(mode),
                };
            }
        }
        throw new IllegalStateException("No active physical display mode found");
    }

    private static void writeReady(File readyFile) {
        if (readyFile == null) return;
        File tmp = new File(readyFile.getParentFile(), readyFile.getName() + ".tmp");
        try (FileWriter out = new FileWriter(tmp, StandardCharsets.UTF_8)) {
            out.write(android.os.Process.myPid() + "\n");
        } catch (IOException ignored) {
            return;
        }
        tmp.renameTo(readyFile);
    }

    private void runLoop(File dataDir, File stopFile, File readyFile, int targetFps) throws Exception {
        Class<?> sc = Class.forName("android.view.SurfaceControl");
        Object builder = Class.forName("android.view.SurfaceControl$Builder").getConstructor().newInstance();
        call(builder, "setName", new Class<?>[]{String.class}, "OneOS iOS 27 Display");
        call(builder, "setBLASTLayer", new Class<?>[]{});
        Object layer = call(builder, "build", new Class<?>[]{});

        Object tx = Class.forName("android.view.SurfaceControl$Transaction").getConstructor().newInstance();
        call(tx, "setLayer", new Class<?>[]{sc, int.class}, layer, 2_000_000_000);
        call(tx, "setLayerStack", new Class<?>[]{sc, int.class}, layer, 0);
        call(tx, "show", new Class<?>[]{sc}, layer);
        call(tx, "apply", new Class<?>[]{});

        int[] size = panelDimensions();
        Class<?> blast = Class.forName("android.graphics.BLASTBufferQueue");
        Object queue;
        try {
            queue = blast.getConstructor(String.class, sc, int.class, int.class, int.class)
                    .newInstance("OneOS iOS 27 Buffers", layer, size[0], size[1], 1);
        } catch (NoSuchMethodException changed) {
            queue = blast.getConstructor(String.class, boolean.class)
                    .newInstance("OneOS iOS 27 Buffers", false);
            call(queue, "update", new Class<?>[]{sc, int.class, int.class, int.class},
                    layer, size[0], size[1], 1);
        }
        Surface surface = (Surface) call(queue, "createSurface", new Class<?>[]{});

        File ringFile = new File(dataDir, "framebuffer.ring");
        File bgraFile = new File(dataDir, "framebuffer.bgra");
        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
        Bitmap bitmap = null;
        long framePeriodMs = Math.max(8L, 1000L / Math.max(1, targetFps));
        boolean splashDrawn = false;
        boolean readyMarked = false;
        int dimCheckTick = 0;

        try {
            while (!stopFile.exists()) {
                long t0 = System.nanoTime();
                if (++dimCheckTick >= 60) {
                    dimCheckTick = 0;
                    try {
                        int[] cur = panelDimensions();
                        if (cur[0] != size[0] || cur[1] != size[1]) {
                            size = cur;
                            call(queue, "update", new Class<?>[]{sc, int.class, int.class, int.class},
                                    layer, size[0], size[1], 1);
                        }
                    } catch (Exception ignored) { }
                }

                boolean gotFrame = false;
                try {
                    if (ringFile.isFile()) {
                        gotFrame = readRing(ringFile);
                    } else if (bgraFile.isFile()) {
                        gotFrame = readFallback(bgraFile);
                    }
                } catch (IOException ignored) { }

                if (gotFrame) {
                    if (bitmap == null || bitmap.getWidth() != frameW || bitmap.getHeight() != frameH) {
                        if (bitmap != null) bitmap.recycle();
                        bitmap = Bitmap.createBitmap(frameW, frameH, Bitmap.Config.ARGB_8888);
                    }
                    bitmap.setPixels(argb, 0, frameW, 0, 0, frameW, frameH);
                    Ios27DisplayMath.RectI dst = Ios27DisplayMath.fitCenter(size[0], size[1], frameW, frameH);
                    Canvas canvas = surface.lockCanvas(null);
                    try {
                        canvas.drawColor(Color.BLACK);
                        canvas.drawBitmap(bitmap, null, new Rect(dst.left, dst.top, dst.right, dst.bottom), paint);
                    } finally {
                        surface.unlockCanvasAndPost(canvas);
                    }
                    if (!readyMarked) {
                        writeReady(readyFile);
                        readyMarked = true;
                    }
                } else if (!splashDrawn) {
                    // Initial clean black frame with subtle Apple-like ring so the screen is immediately alive.
                    Canvas canvas = surface.lockCanvas(null);
                    try {
                        canvas.drawColor(Color.BLACK);
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setStrokeWidth(Math.max(4f, size[0] * 0.008f));
                        paint.setColor(0xff3a3a3c);
                        float r = Math.min(size[0], size[1]) * 0.055f;
                        canvas.drawCircle(size[0] / 2f, size[1] / 2f, r, paint);
                        paint.setStyle(Paint.Style.FILL);
                    } finally {
                        surface.unlockCanvasAndPost(canvas);
                    }
                    splashDrawn = true;
                    if (!readyMarked) {
                        writeReady(readyFile);
                        readyMarked = true;
                    }
                }

                long spentMs = (System.nanoTime() - t0) / 1_000_000L;
                long sleepMs = gotFrame ? Math.max(2L, framePeriodMs - spentMs) : Math.max(framePeriodMs, 33L);
                Thread.sleep(sleepMs);
            }
        } finally {
            if (bitmap != null) bitmap.recycle();
            try {
                call(tx, "remove", new Class<?>[]{sc}, layer);
                call(tx, "apply", new Class<?>[]{});
            } catch (Exception ignored) { }
            surface.release();
            try { call(queue, "destroy", new Class<?>[]{}); } catch (Exception ignored) { }
            if (readyFile != null && readyFile.exists()) {
                try { Files.deleteIfExists(readyFile.toPath()); } catch (IOException ignored) { }
            }
        }
    }

    public static void main(String[] args) {
        if (args.length < 2) {
            System.err.println("usage: OneOSIos27Display <dataDir> <stopFile> [readyFile] [fps]");
            System.exit(2);
        }
        File dataDir = new File(args[0]);
        File stopFile = new File(args[1]);
        File readyFile = (args.length >= 3 && !args[2].isEmpty()) ? new File(args[2]) : null;
        int fps = 60;
        if (args.length >= 4) {
            try { fps = Integer.parseInt(args[3]); } catch (NumberFormatException ignored) { }
        }
        try {
            new OneOSIos27Display().runLoop(dataDir, stopFile, readyFile, fps);
        } catch (Throwable err) {
            err.printStackTrace(System.err);
            System.exit(1);
        }
    }
}
