package org.ios27.host;

import android.Manifest;
import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.graphics.Rect;
import android.graphics.drawable.GradientDrawable;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.media.AudioManager;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Looper;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

/** Debug preview of frames actually submitted to the native simulator bridge. */
public final class NativeFrameActivity extends Activity {
    private static final int REQ_LOCATION_PERMISSION = 2701;
    private final ScheduledExecutorService reader = Executors.newSingleThreadScheduledExecutor();
    private final ExecutorService bridgeIo = Executors.newSingleThreadExecutor();
    private TouchStream input;
    private GuestKeyboard keyboard;
    private GuestAudio audio;
    private GuestLocation guestLocation;
    private LocationManager locationManager;
    private boolean gpsEnabled;
    private boolean autoRotateEnabled;
    private final DeviceOrientation orientationTracker = new DeviceOrientation(750L);
    private TextView autoRotateButton, gpsButton, hudButton;
    private long fpsWindowStartNs;
    private int fpsWindowFrames;
    private float measuredFps;
    private long lastHudBatteryMs;
    private int hudBatteryPct = -1;
    private float hudBatteryTempC = Float.NaN;
    private ScheduledFuture<?> sampling;
    private volatile boolean active;
    private volatile int frameEpoch;
    private File frameFile, ringFile, socketFile;
    private final FrameRing ring = new FrameRing();
    private final AtomicBoolean deliveryPending = new AtomicBoolean();
    private int readerEpoch = -1;
    private long lastFallbackCheck;
    private ImageView image;
    private TextView status;
    private View quickControls;
    private boolean diagnostics;
    private long lastThreeFingerMs;
    private final Bitmap[] bitmaps = new Bitmap[3];
    private int bitmapSlot;
    private int frameWidth, frameHeight, pointer = -1, secondPointer = -1;
    private float touchX, touchY;
    private String edge = "none";
    private volatile String lastMessage = "";
    private volatile long lastModified = -1;
    private long lastBackPressMs;
    private SensorManager sensors;
    private Sensor accelerometer;
    private long lastShakeMs;
    private final SensorEventListener shakeListener = new SensorEventListener() {
        @Override public void onSensorChanged(SensorEvent event) {
            if (!active || input == null || event.values.length < 3) return;
            long now = System.currentTimeMillis();
            if (autoRotateEnabled) {
                String orientCmd = orientationTracker.update(event.values[0], event.values[1], event.values[2], now);
                if (orientCmd != null) input.sendAction(orientCmd);
            }
            float gx = event.values[0] / SensorManager.GRAVITY_EARTH;
            float gy = event.values[1] / SensorManager.GRAVITY_EARTH;
            float gz = event.values[2] / SensorManager.GRAVITY_EARTH;
            if (gx * gx + gy * gy + gz * gz > 2.7f * 2.7f) {
                if (now - lastShakeMs > 1500L) {
                    lastShakeMs = now;
                    input.sendAction("shake");
                }
            }
        }
        @Override public void onAccuracyChanged(Sensor sensor, int accuracy) {}
    };
    private final LocationListener gpsListener = new LocationListener() {
        @Override public void onLocationChanged(Location location) {
            if (!active || !gpsEnabled || guestLocation == null || location == null) return;
            double lat = location.getLatitude(), lon = location.getLongitude();
            long now = System.currentTimeMillis();
            bridgeIo.execute(() -> {
                try { guestLocation.publish(lat, lon, now); }
                catch (IOException ignored) { }
            });
        }
        @Override public void onProviderEnabled(String provider) {}
        @Override public void onProviderDisabled(String provider) {}
    };

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        if (!BuildConfig.DEBUG) { finish(); return; }
        String device = FrameDevice.choose(getFilesDir(), getIntent().getStringExtra("device"));
        if (device == null) { finish(); return; }
        diagnostics = getIntent().getBooleanExtra("diagnostics", false);
        getWindow().setDecorFitsSystemWindows(false);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams wlp = getWindow().getAttributes();
        wlp.preferredRefreshRate = 120f;
        getWindow().setAttributes(wlp);
        File data = new File(new File(getFilesDir(), device), "data");
        String audioSocket = getIntent().getStringExtra("audioSocket");
        if (audioSocket != null && audioSocket.matches("audio-[0-9a-f]{8}\\.sock")) {
            audio = new GuestAudio(data, audioSocket);
        }
        frameFile = new File(data, "framebuffer.bgra");
        ringFile = new File(data, "framebuffer.ring");
        socketFile = new File(data, "simhid.sock");
        guestLocation = new GuestLocation(data, 2000L, 5.0);
        locationManager = getSystemService(LocationManager.class);
        sensors = getSystemService(SensorManager.class);
        if (sensors != null) accelerometer = sensors.getDefaultSensor(Sensor.TYPE_ACCELEROMETER);
        input = new TouchStream(() -> new TouchStream.Connection() {
            private final LocalSocket socket = new LocalSocket(LocalSocket.SOCKET_STREAM);
            @Override public void connect() throws IOException {
                socket.connect(new LocalSocketAddress(socketFile.getAbsolutePath(), LocalSocketAddress.Namespace.FILESYSTEM));
            }
            @Override public void send(String command) throws IOException {
                socket.getOutputStream().write(command.getBytes(StandardCharsets.US_ASCII));
            }
            @Override public void close() throws IOException { socket.close(); }
        }, this::message);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        image = new ImageView(this);
        image.setScaleType(ImageView.ScaleType.FIT_CENTER);
        root.addView(image, new FrameLayout.LayoutParams(-1, -1));
        if (getIntent().getBooleanExtra("textInput", false)) {
            // The IME would otherwise pan the window to keep the proxy editor
            // below the camera cutout, clipping the bottom of the guest frame.
            getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING);
            keyboard = new GuestKeyboard(this, data);
            root.addView(keyboard, new FrameLayout.LayoutParams(1, 1, Gravity.CENTER));
            root.setOnApplyWindowInsetsListener((view, insets) -> {
                int bottom = insets.getInsets(WindowInsets.Type.ime()).bottom;
                int top = bottom > 0 ? insets.getInsets(WindowInsets.Type.displayCutout()).top : 0;
                view.setPadding(0, top, 0, bottom);
                return insets;
            });
        }
        status = new TextView(this);
        status.setTextColor(Color.WHITE);
        status.setBackgroundColor(0xb0000000);
        status.setTextSize(13);
        int pad = Math.round(10 * getResources().getDisplayMetrics().density);
        status.setPadding(pad, pad, pad, pad);
        status.setText("Waiting for a native simulator frame…");
        root.addView(status, new FrameLayout.LayoutParams(-1, -2, Gravity.TOP));
        quickControls = buildQuickControls();
        FrameLayout.LayoutParams barLp = new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        barLp.bottomMargin = Math.round(28 * getResources().getDisplayMetrics().density);
        root.addView(quickControls, barLp);
        if (Build.VERSION.SDK_INT >= 29) {
            // Exclude a 40dp strip along the lower-mid left/right edges from Android's
            // system back gesture so iOS swipe-back gestures reach the guest cleanly.
            root.addOnLayoutChangeListener((v, left, top, right, bottom, ol, ot, or_, ob) -> {
                int w = right - left, h = bottom - top;
                if (w <= 0 || h <= 0) return;
                float density = getResources().getDisplayMetrics().density;
                int edgeW = Math.round(40 * density);
                int maxH = Math.min(h / 2, Math.round(200 * density));
                int topY = Math.max(0, h - maxH - Math.round(48 * density));
                v.setSystemGestureExclusionRects(Arrays.asList(
                        new Rect(0, topY, edgeW, topY + maxH),
                        new Rect(Math.max(0, w - edgeW), topY, w, topY + maxH)));
            });
        }
        setContentView(root);
        image.setOnTouchListener((view, event) -> touch(event));
    }

    @Override public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN) {
            boolean up = keyCode == KeyEvent.KEYCODE_VOLUME_UP;
            if (input != null && event.getRepeatCount() == 0) {
                input.sendButton(up ? "volup" : "voldown", true);
            }
            AudioManager am = getSystemService(AudioManager.class);
            if (am != null) {
                am.adjustStreamVolume(AudioManager.STREAM_MUSIC,
                        up ? AudioManager.ADJUST_RAISE : AudioManager.ADJUST_LOWER, 0);
            }
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_MENU && event.getRepeatCount() == 0) {
            toggleQuickControls();
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_BACK && event.getRepeatCount() == 0) {
            long now = System.currentTimeMillis();
            if (now - lastBackPressMs > 2000L) {
                lastBackPressMs = now;
                message("Press Back again to leave iOS 27 preview");
                return true;
            }
            finish();
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    @Override public boolean onKeyUp(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN) {
            if (input != null) {
                input.sendButton(keyCode == KeyEvent.KEYCODE_VOLUME_UP ? "volup" : "voldown", false);
            }
            return true;
        }
        return super.onKeyUp(keyCode, event);
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused || image == null) return;
        if (keyboard != null) keyboard.show();
        WindowInsetsController bars = image.getWindowInsetsController();
        if (bars != null) {
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            bars.hide(WindowInsets.Type.systemBars());
        }
    }

    @Override protected void onStart() {
        super.onStart();
        if (frameFile == null) return;
        ++frameEpoch;
        active = true;
        input.start();
        if (keyboard != null) keyboard.start();
        if (audio != null) audio.start();
        if (sensors != null && accelerometer != null) {
            sensors.registerListener(shakeListener, accelerometer, SensorManager.SENSOR_DELAY_UI);
        }
        if (gpsEnabled) startGpsUpdates();
        lastModified = -1;
        sampling = reader.scheduleWithFixedDelay(this::loadFrame, 0, 8, TimeUnit.MILLISECONDS);
    }

    private void message(String value) {
        if (value.equals(lastMessage)) return;
        lastMessage = value;
        int epoch = frameEpoch;
        runOnUiThread(() -> {
            if (active && epoch == frameEpoch && !isDestroyed()) {
                status.setText(value);
                status.setVisibility(View.VISIBLE);
            }
        });
    }

    private void loadFrame() {
        if (!active || !deliveryPending.compareAndSet(false, true)) return;
        boolean queued = false;
        int epoch = frameEpoch;
        try {
            if (readerEpoch != epoch) {
                readerEpoch = epoch; ring.reset(); lastFallbackCheck = 0;
            }
            boolean live = ringFile.isFile();
            FrameFile.Frame frame;
            if (live) {
                frame = ring.read(ringFile);
                if (frame == null) return;
            } else {
                long now = System.nanoTime();
                if (now - lastFallbackCheck < TimeUnit.MILLISECONDS.toNanos(250)) return;
                lastFallbackCheck = now;
                long modified = frameFile.lastModified();
                if (modified == 0 || modified == lastModified) return;
                try (BufferedInputStream stream = new BufferedInputStream(new FileInputStream(frameFile))) {
                    frame = FrameFile.read(stream);
                }
                lastModified = modified;
            }
            int slot = bitmapSlot;
            bitmapSlot = (bitmapSlot + 1) % bitmaps.length;
            Bitmap target = bitmaps[slot];
            if (target == null || target.getWidth() != frame.width || target.getHeight() != frame.height) {
                target = Bitmap.createBitmap(frame.width, frame.height, Bitmap.Config.ARGB_8888);
                bitmaps[slot] = target;
            }
            target.setPixels(frame.argb, 0, frame.width, 0, 0, frame.width, frame.height);
            final Bitmap ready = target;
            runOnUiThread(() -> {
                try {
                    if (!active || epoch != frameEpoch || isDestroyed()) return;
                    image.setImageBitmap(ready);
                    frameWidth = frame.width; frameHeight = frame.height;
                    long nowNs = System.nanoTime();
                    if (fpsWindowStartNs == 0L) fpsWindowStartNs = nowNs;
                    ++fpsWindowFrames;
                    long elapsedNs = nowNs - fpsWindowStartNs;
                    if (elapsedNs >= TimeUnit.SECONDS.toNanos(1)) {
                        measuredFps = (fpsWindowFrames * 1_000_000_000f) / elapsedNs;
                        fpsWindowStartNs = nowNs;
                        fpsWindowFrames = 0;
                    }
                    if (diagnostics) {
                        refreshHudBattery();
                        String batt = hudBatteryPct >= 0
                                ? String.format(Locale.ROOT, " · %d%% %.1f°C", hudBatteryPct, hudBatteryTempC) : "";
                        lastMessage = String.format(Locale.ROOT, "iOS 27 · %.0f fps · #%s · %d×%d%s",
                                measuredFps, Long.toUnsignedString(frame.sequence), frame.width, frame.height, batt);
                        status.setText(lastMessage);
                        status.setVisibility(View.VISIBLE);
                    } else {
                        lastMessage = "";
                        status.setVisibility(View.GONE);
                    }
                } finally {
                    deliveryPending.set(false);
                }
            });
            queued = true;
        } catch (IOException | RuntimeException error) {
            message("Frame preview: " + error.getMessage());
        } finally {
            if (!queued) deliveryPending.set(false);
        }
    }

    private void tapGuestButton(String name) {
        if (input == null) return;
        input.sendButton(name, true);
        image.postDelayed(() -> { if (input != null) input.sendButton(name, false); }, 80L);
    }

    private View buildQuickControls() {
        float d = getResources().getDisplayMetrics().density;
        HorizontalScrollView scroll = new HorizontalScrollView(this);
        scroll.setHorizontalScrollBarEnabled(false);
        scroll.setVisibility(View.GONE);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        int pad = Math.round(8 * d);
        row.setPadding(pad, pad, pad, pad);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xd818181b);
        bg.setCornerRadius(24 * d);
        bg.setStroke(Math.max(1, Math.round(d)), 0x44ffffff);
        row.setBackground(bg);
        addQuickButton(row, "Home", () -> tapGuestButton("home"));
        addQuickButton(row, "Apps", () -> { if (input != null) input.sendAction("appswitcher"); });
        addQuickButton(row, "Lock", () -> tapGuestButton("side"));
        addQuickButton(row, "Siri", () -> tapGuestButton("siri"));
        addQuickButton(row, "Paste", this::pasteAndroidClipboard);
        addQuickButton(row, "Rotate", () -> { if (input != null) input.sendAction("rotate right"); });
        autoRotateButton = addQuickButton(row, "AutoRot", this::toggleAutoRotate);
        gpsButton = addQuickButton(row, "GPS", this::toggleLiveGps);
        addQuickButton(row, "Face ID", () -> { if (input != null) input.sendAction("biometric match"); });
        addQuickButton(row, "Shake", () -> { if (input != null) input.sendAction("shake"); });
        hudButton = addQuickButton(row, "HUD", this::toggleHud);
        addQuickButton(row, "Hide", this::toggleQuickControls);
        updateToggleStyles();
        scroll.addView(row);
        return scroll;
    }

    private TextView addQuickButton(LinearLayout row, String label, Runnable action) {
        float d = getResources().getDisplayMetrics().density;
        TextView btn = new TextView(this);
        btn.setText(label);
        btn.setTextColor(Color.WHITE);
        btn.setTextSize(12);
        btn.setGravity(Gravity.CENTER);
        int hPad = Math.round(11 * d), vPad = Math.round(7 * d);
        btn.setPadding(hPad, vPad, hPad, vPad);
        GradientDrawable pill = new GradientDrawable();
        pill.setColor(0x33ffffff);
        pill.setCornerRadius(16 * d);
        btn.setBackground(pill);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-2, -2);
        lp.setMargins(Math.round(3 * d), 0, Math.round(3 * d), 0);
        btn.setOnClickListener(v -> {
            v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
            action.run();
        });
        row.addView(btn, lp);
        return btn;
    }

    private void updateToggleStyles() {
        setPillActive(autoRotateButton, autoRotateEnabled);
        setPillActive(gpsButton, gpsEnabled);
        setPillActive(hudButton, diagnostics);
    }

    private void setPillActive(TextView btn, boolean on) {
        if (btn == null || !(btn.getBackground() instanceof GradientDrawable)) return;
        ((GradientDrawable) btn.getBackground()).setColor(on ? 0xcc0a84ff : 0x33ffffff);
    }

    private void toggleAutoRotate() {
        autoRotateEnabled = !autoRotateEnabled;
        if (autoRotateEnabled) orientationTracker.reset(DeviceOrientation.PORTRAIT);
        updateToggleStyles();
        message(autoRotateEnabled ? "Auto-rotate ON" : "Auto-rotate OFF");
    }

    private void toggleHud() {
        diagnostics = !diagnostics;
        updateToggleStyles();
        if (!diagnostics) {
            lastMessage = "";
            status.setVisibility(View.GONE);
        }
    }

    private void refreshHudBattery() {
        long now = System.currentTimeMillis();
        if (now - lastHudBatteryMs < 5000L) return;
        lastHudBatteryMs = now;
        Intent batt = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        if (batt == null) return;
        int level = batt.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
        int scale = batt.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
        int temp = batt.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE);
        if (level >= 0 && scale > 0) hudBatteryPct = (level * 100) / scale;
        if (temp != Integer.MIN_VALUE) hudBatteryTempC = temp / 10f;
    }

    private void pasteAndroidClipboard() {
        ClipboardManager cm = getSystemService(ClipboardManager.class);
        if (cm == null || !cm.hasPrimaryClip()) {
            message("Android clipboard is empty");
            return;
        }
        ClipData clip = cm.getPrimaryClip();
        CharSequence text = (clip != null && clip.getItemCount() > 0) ? clip.getItemAt(0).coerceToText(this) : null;
        if (text == null || text.length() == 0) {
            message("Android clipboard has no text");
            return;
        }
        if (keyboard != null && keyboard.pasteText(text)) {
            message("Pasted " + text.length() + " char(s) to iOS 27");
        } else {
            message("Focus an iOS text field before pasting");
        }
    }

    private boolean hasLocationPermission() {
        return checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED
                || checkSelfPermission(Manifest.permission.ACCESS_COARSE_LOCATION) == PackageManager.PERMISSION_GRANTED;
    }

    private void toggleLiveGps() {
        if (gpsEnabled) {
            gpsEnabled = false;
            stopGpsUpdates();
            updateToggleStyles();
            bridgeIo.execute(() -> {
                try { if (guestLocation != null) guestLocation.clear(); } catch (IOException ignored) { }
            });
            message("Live GPS bridge OFF");
            return;
        }
        if (!hasLocationPermission()) {
            requestPermissions(new String[]{
                    Manifest.permission.ACCESS_FINE_LOCATION,
                    Manifest.permission.ACCESS_COARSE_LOCATION,
            }, REQ_LOCATION_PERMISSION);
            return;
        }
        gpsEnabled = true;
        startGpsUpdates();
        updateToggleStyles();
        message("Live GPS bridge ON -> iOS locationd");
    }

    private void startGpsUpdates() {
        if (locationManager == null || !hasLocationPermission()) return;
        try {
            for (String provider : new String[]{LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER}) {
                if (!locationManager.isProviderEnabled(provider)) continue;
                Location last = locationManager.getLastKnownLocation(provider);
                if (last != null) gpsListener.onLocationChanged(last);
                locationManager.requestLocationUpdates(provider, 3000L, 5f, gpsListener, Looper.getMainLooper());
            }
        } catch (SecurityException | IllegalArgumentException ignored) {
        }
    }

    private void stopGpsUpdates() {
        if (locationManager != null) {
            try { locationManager.removeUpdates(gpsListener); } catch (SecurityException ignored) { }
        }
    }

    @Override public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_LOCATION_PERMISSION) {
            if (hasLocationPermission()) {
                gpsEnabled = true;
                startGpsUpdates();
                updateToggleStyles();
                message("Live GPS bridge ON -> iOS locationd");
            } else {
                message("Location permission denied");
            }
        }
    }

    private void toggleQuickControls() {
        if (quickControls == null) return;
        boolean show = quickControls.getVisibility() != View.VISIBLE;
        quickControls.setVisibility(show ? View.VISIBLE : View.GONE);
    }

    private boolean touch(MotionEvent event) {
        if (!active || frameWidth == 0 || image.getWidth() == 0 || image.getHeight() == 0) return false;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_POINTER_DOWN && event.getPointerCount() >= 3) {
            long now = System.currentTimeMillis();
            if (now - lastThreeFingerMs > 600L) {
                lastThreeFingerMs = now;
                if (secondPointer != -1) {
                    input.sendPair(TouchStream.Phase.UP, touchX, touchY, touchX, touchY);
                } else if (pointer != -1) {
                    input.send(TouchStream.Phase.UP, touchX, touchY, edge);
                }
                pointer = secondPointer = -1;
                toggleQuickControls();
            }
            return true;
        }
        if (action == MotionEvent.ACTION_DOWN) {
            pointer = event.getPointerId(0);
            secondPointer = -1;
        }
        int index = event.findPointerIndex(pointer);
        if (pointer == -1 || index < 0) return false;
        float scale = Math.min((float) image.getWidth() / frameWidth, (float) image.getHeight() / frameHeight);
        float x = (event.getX(index) - (image.getWidth() - frameWidth * scale) / 2) / (frameWidth * scale);
        float y = (event.getY(index) - (image.getHeight() - frameHeight * scale) / 2) / (frameHeight * scale);
        if (action == MotionEvent.ACTION_DOWN && (x < 0 || x > 1 || y < 0 || y > 1)) {
            pointer = -1; return false;
        }
        touchX = Math.max(0, Math.min(1, x)); touchY = Math.max(0, Math.min(1, y));
        boolean addSecond = action == MotionEvent.ACTION_POINTER_DOWN && secondPointer == -1;
        if (addSecond) secondPointer = event.getPointerId(event.getActionIndex());
        if (secondPointer != -1) {
            int other = event.findPointerIndex(secondPointer);
            if (other < 0) return true;
            float x2 = (event.getX(other) - (image.getWidth() - frameWidth * scale) / 2) / (frameWidth * scale);
            float y2 = (event.getY(other) - (image.getHeight() - frameHeight * scale) / 2) / (frameHeight * scale);
            if (addSecond && (x2 < 0 || x2 > 1 || y2 < 0 || y2 > 1)) {
                secondPointer = -1;
                return true;
            }
            // SimulatorHID releases both contacts together. Do not synthesize a
            // new tap from the remaining finger when a pinch ends.
            TouchStream.Phase phase;
            if (addSecond) phase = TouchStream.Phase.DOWN;
            else if (action == MotionEvent.ACTION_MOVE) phase = TouchStream.Phase.MOVE;
            else if (action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_UP ||
                    (action == MotionEvent.ACTION_POINTER_UP &&
                     (event.getActionIndex() == index || event.getActionIndex() == other))) {
                phase = TouchStream.Phase.UP;
                pointer = secondPointer = -1;
            } else return true;
            input.sendPair(phase, touchX, touchY, Math.max(0, Math.min(1, x2)), Math.max(0, Math.min(1, y2)));
        } else if (action == MotionEvent.ACTION_DOWN) {
            edge = touchY > .955f ? "bottom" : touchY < .045f ? "top" :
                    touchX < .035f ? "left" : touchX > .965f ? "right" : "none";
            input.send(TouchStream.Phase.DOWN, touchX, touchY, edge);
        } else if (action == MotionEvent.ACTION_MOVE) {
            input.send(TouchStream.Phase.MOVE, touchX, touchY, edge);
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL ||
                (action == MotionEvent.ACTION_POINTER_UP && event.getPointerId(event.getActionIndex()) == pointer)) {
            input.send(TouchStream.Phase.UP, touchX, touchY, edge); pointer = -1;
        }
        return true;
    }

    @Override protected void onStop() {
        active = false; pointer = secondPointer = -1;
        ++frameEpoch;
        if (sampling != null) sampling.cancel(false);
        if (input != null) input.stop();
        if (keyboard != null) keyboard.stop();
        if (audio != null) audio.stop();
        if (sensors != null) sensors.unregisterListener(shakeListener);
        stopGpsUpdates();
        super.onStop();
    }

    @Override public void onDestroy() {
        active = false;
        reader.shutdownNow();
        bridgeIo.shutdownNow();
        if (input != null) input.close();
        if (keyboard != null) keyboard.close();
        if (audio != null) audio.close();
        super.onDestroy();
    }
}
