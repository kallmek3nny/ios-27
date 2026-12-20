package org.ios27.oneosdisplay;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.view.Surface;
import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.attribute.BasicFileAttributes;

/**
 * Framework-independent fullscreen SurfaceFlinger BLAST-layer presenter for
 * native iOS 27 inside OneOS (runs via app_process64 while One UI's zygote
 * and system_server are stopped; requires zero ActivityManager/WindowManager).
 *
 * Uses a persistent read-only mmap over framebuffer.ring (zero per-frame open/pread
 * syscalls) and sizes the BLAST buffer to the native iOS frame dimensions while
 * delegating fullscreen aspect-fit scaling to Hardware Composer (SurfaceControl
 * setMatrix + setPosition) for zero-CPU scaling.
 *
 * Usage:
 *   CLASSPATH=/data/local/tmp/oneos/ios27/OneOSIos27Display.dex \
 *     app_process64 /system/bin org.ios27.oneosdisplay.OneOSIos27Display \
 *     <ios27-data-dir> <stop-file> [ready-file] [fps]
 */
public final class OneOSIos27Display {
    private static final int METADATA_SIZE = 272;
    private FileInputStream mappedStream;
    private FileChannel mappedChannel;
    private MappedByteBuffer mappedRing;
    private Object mappedFileKey;
    private long mappedSize = -1;
    private int[] argb;
    private long lastSequence;
    private long lastProducer;
    private long lastFallbackMtime = -1;
    private int frameW, frameH;
    private int ringCheckTick;
    private static boolean neonLoaded;

    private static native long nativeOpenRing(String path);
    private static native void nativeCloseRing(long handle);
    private static native int nativeWaitFrame(long handle, int timeoutMs);
    private static native int nativeDrawSplash(long handle, Surface surface, int width, int height, int tick);
    private static native int nativeBlitRing(long handle, Surface surface, int[] outDims);

    private static boolean tryLoadNeon(String explicitPath) {
        if (neonLoaded) return true;
        String path = (explicitPath != null && !explicitPath.isEmpty())
                ? explicitPath : System.getenv("ONEOS_IOS27_NEON_LIB");
        if (path == null || path.isEmpty()) return false;
        File lib = new File(path);
        if (!lib.isFile()) return false;
        try {
            System.load(lib.getAbsolutePath());
            neonLoaded = true;
            return true;
        } catch (UnsatisfiedLinkError | SecurityException ignored) {
            return false;
        }
    }

    private static Object call(Object o, String name, Class<?>[] types, Object... args) throws Exception {
        return o.getClass().getMethod(name, types).invoke(o, args);
    }

    private void closeMappedRing() {
        mappedRing = null;
        mappedFileKey = null;
        mappedSize = -1;
        if (mappedChannel != null) {
            try { mappedChannel.close(); } catch (IOException ignored) { }
            mappedChannel = null;
        }
        if (mappedStream != null) {
            try { mappedStream.close(); } catch (IOException ignored) { }
            mappedStream = null;
        }
    }

    private boolean ensureMappedRing(File ringFile) throws IOException {
        boolean needCheck = (mappedRing == null || (++ringCheckTick >= 30));
        if (needCheck) {
            ringCheckTick = 0;
            BasicFileAttributes attrs = Files.readAttributes(ringFile.toPath(), BasicFileAttributes.class);
            long sz = attrs.size();
            Object key = attrs.fileKey();
            if (mappedRing != null && sz == mappedSize &&
                    ((key != null && key.equals(mappedFileKey)) || (key == null && mappedFileKey == null))) {
                return true;
            }
            closeMappedRing();
            if (sz < Ios27DisplayMath.RING_HEADER_SIZE) return false;
            mappedStream = new FileInputStream(ringFile);
            mappedChannel = mappedStream.getChannel();
            mappedRing = mappedChannel.map(FileChannel.MapMode.READ_ONLY, 0, sz);
            mappedRing.order(ByteOrder.LITTLE_ENDIAN);
            mappedFileKey = key;
            mappedSize = sz;
        }
        return mappedRing != null;
    }

    private boolean readRing(File ringFile) throws IOException {
        if (!ensureMappedRing(ringFile)) return false;
        MappedByteBuffer buf = mappedRing;
        int magic = buf.getInt(0);
        int version = buf.getInt(4);
        int nslots = buf.getInt(8);
        int slotBytes = buf.getInt(12);
        if (!Ios27DisplayMath.validRingHeader(magic, version, nslots, slotBytes, mappedSize)) {
            closeMappedRing();
            return false;
        }
        long seq = buf.getLong(32);
        int latest = buf.getInt(40);
        long producer = buf.getLong(264);
        if (seq == 0 || latest < 0 || latest >= Ios27DisplayMath.RING_SLOTS) return false;
        int slotOff = 64 + latest * 32;
        long slotSeq = buf.getLong(slotOff);
        if (slotSeq != seq) return false;
        if (seq == lastSequence && producer == lastProducer) return false;
        int w = buf.getInt(slotOff + 16);
        int h = buf.getInt(slotOff + 20);
        int stride = buf.getInt(slotOff + 24);
        if (!Ios27DisplayMath.validFrame(w, h, stride)) return false;
        int len = stride * h;
        if (len > slotBytes) return false;

        long slotMeta0 = buf.getLong(slotOff);
        long slotMeta1 = buf.getLong(slotOff + 8);
        long slotMeta2 = buf.getLong(slotOff + 16);
        long slotMeta3 = buf.getLong(slotOff + 24);

        if (argb == null || argb.length != w * h) argb = new int[w * h];
        int dataOff = Ios27DisplayMath.RING_HEADER_SIZE + latest * slotBytes;
        IntBuffer words = ((MappedByteBuffer) buf.duplicate().order(ByteOrder.LITTLE_ENDIAN).position(dataOff).limit(dataOff + len))
                .asIntBuffer();
        int strideWords = stride / 4;
        if (strideWords == w) {
            words.get(argb, 0, w * h);
        } else {
            for (int y = 0; y < h; y++) {
                words.position(y * strideWords);
                words.get(argb, y * w, w);
            }
        }

        // Verify seqlock header & slot metadata stayed unchanged across the copy.
        if (buf.getLong(32) != seq || buf.getInt(40) != latest || buf.getLong(264) != producer) {
            return false;
        }
        if (buf.getLong(slotOff) != slotMeta0 || buf.getLong(slotOff + 8) != slotMeta1 ||
                buf.getLong(slotOff + 16) != slotMeta2 || buf.getLong(slotOff + 24) != slotMeta3) {
            return false;
        }
        frameW = w;
        frameH = h;
        lastSequence = seq;
        lastProducer = producer;
        return true;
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

    private static Canvas lockFastCanvas(Surface surface, boolean[] hwAllowed) {
        if (hwAllowed[0]) {
            try {
                return surface.lockHardwareCanvas();
            } catch (Throwable ignored) {
                hwAllowed[0] = false;
            }
        }
        return surface.lockCanvas(null);
    }

    private void applyLayerTransform(Object tx, Class<?> sc, Object layer, int panelW, int panelH, int bufW, int bufH) {
        try {
            Ios27DisplayMath.RectI dst = Ios27DisplayMath.fitCenter(panelW, panelH, bufW, bufH);
            float scale = Ios27DisplayMath.fitCenterScale(panelW, panelH, bufW, bufH);
            call(tx, "setPosition", new Class<?>[]{sc, float.class, float.class}, layer, (float) dst.left, (float) dst.top);
            call(tx, "setMatrix", new Class<?>[]{sc, float.class, float.class, float.class, float.class},
                    layer, scale, 0f, 0f, scale);
            call(tx, "apply", new Class<?>[]{});
        } catch (Exception ignored) { }
    }

    private static void requestHighRefreshRate(Surface surface, Object tx, Class<?> sc, Object layer, float hz) {
        // Tell Samsung LTPO SurfaceFlinger to stay at 120 Hz (or targetFps) instead of idling down to 24 Hz.
        float want = Math.max(60f, Math.min(120f, hz));
        try {
            call(surface, "setFrameRate", new Class<?>[]{float.class, int.class, int.class}, want, 1, 1);
        } catch (Exception ignored) {
            try {
                call(surface, "setFrameRate", new Class<?>[]{float.class, int.class}, want, 1);
            } catch (Exception ignored2) { }
        }
        try {
            call(tx, "setFrameRate", new Class<?>[]{sc, float.class, int.class, int.class}, layer, want, 1, 1);
            call(tx, "apply", new Class<?>[]{});
        } catch (Exception ignored) {
            try {
                call(tx, "setFrameRate", new Class<?>[]{sc, float.class, int.class}, layer, want, 1);
                call(tx, "apply", new Class<?>[]{});
            } catch (Exception ignored2) { }
        }
    }

    private void runLoop(File dataDir, File stopFile, File readyFile, int targetFps, String neonLibPath, String ringOverride) throws Exception {
        boolean useNeon = tryLoadNeon(neonLibPath);
        long neonHandle = 0L;
        int[] neonDims = new int[2];
        Class<?> sc = Class.forName("android.view.SurfaceControl");
        Class<?> builderCls = Class.forName("android.view.SurfaceControl$Builder");

        // Solid black OLED backdrop layer right behind the HWC-scaled iOS layer.
        Object bgLayer = null;
        try {
            Object bgBuilder = builderCls.getConstructor().newInstance();
            call(bgBuilder, "setName", new Class<?>[]{String.class}, "OneOS iOS 27 Backdrop");
            call(bgBuilder, "setColorLayer", new Class<?>[]{});
            bgLayer = call(bgBuilder, "build", new Class<?>[]{});
        } catch (Exception ignored) { }

        Object builder = builderCls.getConstructor().newInstance();
        call(builder, "setName", new Class<?>[]{String.class}, "OneOS iOS 27 Display");
        call(builder, "setBLASTLayer", new Class<?>[]{});
        Object layer = call(builder, "build", new Class<?>[]{});

        Object tx = Class.forName("android.view.SurfaceControl$Transaction").getConstructor().newInstance();
        if (bgLayer != null) {
            try {
                call(tx, "setLayer", new Class<?>[]{sc, int.class}, bgLayer, 1_999_999_999);
                call(tx, "setLayerStack", new Class<?>[]{sc, int.class}, bgLayer, 0);
                call(tx, "setColor", new Class<?>[]{sc, float[].class}, bgLayer, new float[]{0f, 0f, 0f});
                call(tx, "show", new Class<?>[]{sc}, bgLayer);
            } catch (Exception ignored) { }
        }
        call(tx, "setLayer", new Class<?>[]{sc, int.class}, layer, 2_000_000_000);
        call(tx, "setLayerStack", new Class<?>[]{sc, int.class}, layer, 0);
        call(tx, "show", new Class<?>[]{sc}, layer);
        call(tx, "apply", new Class<?>[]{});

        int[] size = panelDimensions();
        int bufW = size[0], bufH = size[1];
        Class<?> blast = Class.forName("android.graphics.BLASTBufferQueue");
        Object queue;
        try {
            queue = blast.getConstructor(String.class, sc, int.class, int.class, int.class)
                    .newInstance("OneOS iOS 27 Buffers", layer, bufW, bufH, 1);
        } catch (NoSuchMethodException changed) {
            queue = blast.getConstructor(String.class, boolean.class)
                    .newInstance("OneOS iOS 27 Buffers", false);
            call(queue, "update", new Class<?>[]{sc, int.class, int.class, int.class},
                    layer, bufW, bufH, 1);
        }
        Surface surface = (Surface) call(queue, "createSurface", new Class<?>[]{});
        float panelTargetHz = Math.max(120f, (float) targetFps);
        requestHighRefreshRate(surface, tx, sc, layer, panelTargetHz);

        String envRing = (ringOverride != null && !ringOverride.isEmpty())
                ? ringOverride : System.getenv("ONEOS_IOS27_RING_PATH");
        File ringFile = (envRing != null && !envRing.isEmpty())
                ? new File(envRing) : new File(dataDir, "framebuffer.ring");
        File bgraFile = new File(dataDir, "framebuffer.bgra");
        Paint paint = new Paint();
        Bitmap bitmap = null;
        long framePeriodMs = Math.max(8L, 1000L / Math.max(1, targetFps));
        // Never call surface.lockHardwareCanvas() before nativeBlitRing()!
        // lockHardwareCanvas() binds NATIVE_WINDOW_API_EGL to the BLASTBufferQueue Surface,
        // causing ANativeWindow_lock() (NATIVE_WINDOW_API_CPU) to fail with -EINVAL.
        // Instead, nativeDrawSplash() paints an animated boot spinner & progress bar via CPU
        // ANativeWindow_lock() immediately (<50 ms) until iOS 27 publishes Frame #1.
        boolean splashDrawn = useNeon;
        boolean gotFirstIosFrame = false;
        int splashTick = 0;
        boolean readyMarked = false;
        boolean[] hwAllowed = new boolean[]{true};
        int dimCheckTick = 0;
        long fpsWindowStartNs = System.nanoTime();
        int fpsWindowFrames = 0;

        try {
            if (useNeon) {
                neonHandle = nativeOpenRing(ringFile.getAbsolutePath());
                if (neonHandle == 0L) useNeon = false;
            }
            System.out.println("OneOSIos27Display: started neon=" + useNeon
                    + " ring=" + ringFile.getAbsolutePath()
                    + " panel=" + size[0] + "x" + size[1] + " targetHz=" + panelTargetHz);
            if (useNeon && neonHandle != 0L) {
                // Draw initial animated boot splash immediately so screen never sits dark/silent.
                nativeDrawSplash(neonHandle, surface, size[0], size[1], splashTick++);
                if (!readyMarked) {
                    writeReady(readyFile);
                    readyMarked = true;
                }
            }
            while (!stopFile.exists()) {
                long t0 = System.nanoTime();
                if (++dimCheckTick >= 120) {
                    dimCheckTick = 0;
                    try {
                        int[] cur = panelDimensions();
                        if (cur[0] != size[0] || cur[1] != size[1]) {
                            size = cur;
                            applyLayerTransform(tx, sc, layer, size[0], size[1], bufW, bufH);
                        }
                    } catch (Exception ignored) { }
                }

                boolean gotFrame = false;
                boolean postedNative = false;
                if (useNeon && neonHandle != 0L) {
                    int nrc = nativeBlitRing(neonHandle, surface, neonDims);
                    if (nrc > 0) {
                        gotFrame = true;
                        postedNative = true;
                        gotFirstIosFrame = true;
                        fpsWindowFrames++;
                        if (neonDims[0] > 0 && neonDims[1] > 0 && (bufW != neonDims[0] || bufH != neonDims[1])) {
                            bufW = neonDims[0];
                            bufH = neonDims[1];
                            try {
                                call(queue, "update", new Class<?>[]{sc, int.class, int.class, int.class},
                                        layer, bufW, bufH, 1);
                            } catch (Exception ignored) { }
                            applyLayerTransform(tx, sc, layer, size[0], size[1], bufW, bufH);
                            requestHighRefreshRate(surface, tx, sc, layer, panelTargetHz);
                        }
                        if (!readyMarked) {
                            writeReady(readyFile);
                            readyMarked = true;
                        }
                    } else if (nrc < 0) {
                        // Fall back cleanly to Java MappedByteBuffer path if ANativeWindow rejected geometry.
                        useNeon = false;
                    } else if (!gotFirstIosFrame) {
                        // Keep animated CPU-API boot spinner alive at ~30 FPS until iOS 27 Frame #1 lands.
                        nativeDrawSplash(neonHandle, surface, size[0], size[1], splashTick++);
                        Thread.sleep(33L);
                        continue;
                    }
                }

                if (!useNeon) {
                    try {
                        if (ringFile.isFile()) {
                            gotFrame = readRing(ringFile);
                        } else if (bgraFile.isFile()) {
                            gotFrame = readFallback(bgraFile);
                        }
                    } catch (IOException ignored) {
                        closeMappedRing();
                    }
                }

                if (gotFrame && !postedNative) {
                    fpsWindowFrames++;
                    if (bufW != frameW || bufH != frameH) {
                        bufW = frameW;
                        bufH = frameH;
                        call(queue, "update", new Class<?>[]{sc, int.class, int.class, int.class},
                                layer, bufW, bufH, 1);
                        applyLayerTransform(tx, sc, layer, size[0], size[1], bufW, bufH);
                        requestHighRefreshRate(surface, tx, sc, layer, panelTargetHz);
                    }
                    if (bitmap == null || bitmap.getWidth() != frameW || bitmap.getHeight() != frameH) {
                        if (bitmap != null) bitmap.recycle();
                        bitmap = Bitmap.createBitmap(frameW, frameH, Bitmap.Config.ARGB_8888);
                    }
                    bitmap.setPixels(argb, 0, frameW, 0, 0, frameW, frameH);
                    Canvas canvas = lockFastCanvas(surface, hwAllowed);
                    try {
                        // 1:1 native blit; Hardware Composer scales to panel via SurfaceControl matrix.
                        canvas.drawBitmap(bitmap, 0f, 0f, null);
                    } finally {
                        surface.unlockCanvasAndPost(canvas);
                    }
                    if (!readyMarked) {
                        writeReady(readyFile);
                        readyMarked = true;
                    }
                } else if (!splashDrawn && !gotFrame) {
                    Canvas canvas = lockFastCanvas(surface, hwAllowed);
                    try {
                        canvas.drawColor(Color.BLACK);
                        paint.setAntiAlias(true);
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setStrokeWidth(Math.max(4f, bufW * 0.008f));
                        paint.setColor(0xff3a3a3c);
                        float r = Math.min(bufW, bufH) * 0.055f;
                        canvas.drawCircle(bufW / 2f, bufH / 2f, r, paint);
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

                long nowNs = System.nanoTime();
                if (nowNs - fpsWindowStartNs >= 5_000_000_000L) {
                    if (fpsWindowFrames > 0) {
                        double fps = fpsWindowFrames * 1e9 / (nowNs - fpsWindowStartNs);
                        System.out.printf("OneOSIos27Display: neon=%s %.1f fps (%dx%d -> %dx%d)%n",
                                useNeon ? "1" : "0", fps, bufW, bufH, size[0], size[1]);
                    }
                    fpsWindowFrames = 0;
                    fpsWindowStartNs = nowNs;
                }

                if (useNeon && neonHandle != 0L) {
                    // Event-driven FUTEX_WAIT on ring->seq: wakes in <50 us when SimFramebuffer publishes,
                    // zero polling jitter, zero idle CPU.
                    if (!gotFrame) {
                        nativeWaitFrame(neonHandle, 50);
                    }
                } else {
                    long spentMs = (System.nanoTime() - t0) / 1_000_000L;
                    long sleepMs = gotFrame ? Math.max(1L, framePeriodMs - spentMs) : 8L;
                    Thread.sleep(sleepMs);
                }
            }
        } finally {
            if (neonHandle != 0L) nativeCloseRing(neonHandle);
            closeMappedRing();
            if (bitmap != null) bitmap.recycle();
            try {
                call(tx, "remove", new Class<?>[]{sc}, layer);
                if (bgLayer != null) call(tx, "remove", new Class<?>[]{sc}, bgLayer);
                call(tx, "apply", new Class<?>[]{});
            } catch (Exception ignored) { }
            surface.release();
            try { call(queue, "destroy", new Class<?>[]{}); } catch (Exception ignored) { }
            if (readyFile != null && readyFile.exists()) {
                try { Files.deleteIfExists(readyFile.toPath()); } catch (IOException ignored) { }
            }
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length < 2) {
            System.err.println("usage: OneOSIos27Display <ios27-data-dir> <stop-file> [ready-file] [fps] [neon-lib] [ring-path]");
            System.exit(2);
        }
        File dataDir = new File(args[0]);
        File stopFile = new File(args[1]);
        File readyFile = (args.length >= 3 && !args[2].isEmpty()) ? new File(args[2]) : null;
        int fps = 60;
        if (args.length >= 4) {
            try { fps = Math.max(1, Math.min(120, Integer.parseInt(args[3]))); }
            catch (NumberFormatException ignored) { }
        }
        String neonLib = (args.length >= 5) ? args[4] : null;
        String ringPath = (args.length >= 6) ? args[5] : null;
        new OneOSIos27Display().runLoop(dataDir, stopFile, readyFile, fps, neonLib, ringPath);
    }
}
