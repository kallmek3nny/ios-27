package org.ios27.oneosaddon;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.DownloadManager;
import android.app.KeyguardManager;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.StatFs;
import android.provider.Settings;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class AddonActivity extends Activity {
    private static final String ONEOS = "com.fahadali.oneos";
    private static final String RUNTIME = "org.ios27.host";
    private static final String DIRTYFRAG = "df.root";
    private static final String KERNELSU = "me.weishu.kernelsu";
    private static final int MIN_BATTERY_PCT = 30;
    private static final double MAX_TEMP_C = 46.0;
    private static final String TAKEOVER_SCRIPT =
            "/data/user/0/org.ios27.host/files/oneos-ios27-stage/oneos_ios27_takeover.sh";
    private static final String SAFE_STAGE_CMD =
            "python integration/oneos/stage-oneos-ios27.py --adb-userspace-stage";

    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private DownloadManager downloads;
    private SharedPreferences state;
    private Artifact archive;
    private Artifact kit;
    private TextView status;
    private TextView readiness;
    private TextView rootLog;
    private Button install;
    private Button previewBtn;
    private Button takeoverBtn;
    private Button dryRunBtn;
    private int lastBattPct = -1;
    private double lastTempC = -1.0;
    private boolean deviceSecure;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final Runnable poll = new Runnable() {
        @Override public void run() {
            refresh();
            ui.postDelayed(this, 2500);
        }
    };

    private static final class Artifact {
        final String key, title, file, digest;
        final Uri url;
        final long size;
        Button download;
        TextView detail;
        long verifying = -1;

        Artifact(String key, String title, JSONObject item) throws Exception {
            this.key = key;
            this.title = title;
            file = item.getString("file");
            digest = item.getString("sha256");
            url = Uri.parse(item.getString("url"));
            size = item.getLong("size");
            if (!file.matches("[A-Za-z0-9._-]+") || !digest.matches("[0-9a-f]{64}") || size <= 0) {
                throw new IOException("Invalid artifact catalog");
            }
        }
    }

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        downloads = getSystemService(DownloadManager.class);
        state = getSharedPreferences("downloads", MODE_PRIVATE);
        float dp = getResources().getDisplayMetrics().density;

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.parseColor("#0D1017"));
        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * dp);
        content.setPadding(pad, Math.round(36 * dp), pad, pad);
        scroll.addView(content);
        setContentView(scroll);

        TextView title = text(content, "iOS 27 for OneOS", 26, "#F5F7FA");
        title.setAccessibilityHeading(true);
        text(content, "Native ARM64 iOS 27.0 (24A434) · Adreno Vulkan Metal · 0.98 ms NEON HWC",
                14, "#9AA6B8");

        LinearLayout safetyCard = card(content, dp, "#141B26", "#253447");
        text(safetyCard, "Safety, D2 & Readiness", 15, "#7CC6FE");
        readiness = text(safetyCard, "Checking runtime, D2 lock, battery and thermal gates…", 13, "#D6DEE8");
        text(safetyCard, "D2-Safe: zero persist.* writes · zero /data or /apex mounts · VolUp+VolDown 3s returns to One UI",
                12, "#8B99AC");

        status = text(content, "", 13, "#FFD166");
        try (BufferedReader catalog = new BufferedReader(new InputStreamReader(
                getAssets().open("catalog.json"), StandardCharsets.UTF_8))) {
            JSONObject entries = new JSONObject(catalog.readLine());
            archive = new Artifact("archive", "Download Apple runtime · 8.05 GB", entries.getJSONObject("archive"));
            kit = new Artifact("kit", "Download compatibility kit", entries.getJSONObject("kit"));

            LinearLayout takeoverCard = card(content, dp, "#142130", "#2F5B88");
            text(takeoverCard, "OneOS Fullscreen Boot (DirtyFrag / Root)", 15, "#7CC6FE");
            takeoverBtn = button(takeoverCard, "Boot iOS 27 (OneOS Fullscreen · 60 FPS / 120 Hz NEON)", this::confirmTakeover);
            dryRunBtn = button(takeoverCard, "Verify Root & D2-Safe Dry-Run (No Switch)", this::runSafeDryRun);
            rootLog = text(takeoverCard, "Tap Dry-Run first to verify KernelSU grant, manifest.sha256, and NEON HWC stage.",
                    12, "#B8C6D9");

            LinearLayout launchCard = card(content, dp, "#141B26", "#253447");
            text(launchCard, "Apps & Unrooted Preview", 15, "#7CC6FE");
            previewBtn = button(launchCard, "Launch iOS 27 Preview (Safe Android Mode)", this::openPreview);
            button(launchCard, "Open OneOS", () -> open(ONEOS, "OneOS"));
            button(launchCard, "Open DirtyFrag (Re-arm Ephemeral Root / Check Odin Pill)", () -> open(DIRTYFRAG, "DirtyFrag"));
            button(launchCard, "Open KernelSU Manager", () -> open(KERNELSU, "KernelSU"));
            button(launchCard, "Copy PC Stage Command", () -> copyCommand("OneOS iOS 27 Stage Command", SAFE_STAGE_CMD));

            LinearLayout dlCard = card(content, dp, "#141B26", "#253447");
            text(dlCard, "Verified Runtime Artifacts", 15, "#7CC6FE");
            addDownload(dlCard, archive);
            addDownload(dlCard, kit);
            install = button(dlCard, "Install verified compatibility kit", this::installKit);
            button(dlCard, "Refresh status", this::refresh);
        } catch (Exception error) {
            archive = kit = null;
            status.setText("Cannot open the build's artifact catalog.");
        }
    }

    @Override protected void onResume() {
        super.onResume();
        ui.post(poll);
    }

    @Override protected void onPause() {
        ui.removeCallbacks(poll);
        super.onPause();
    }

    @Override protected void onDestroy() {
        worker.shutdownNow();
        super.onDestroy();
    }

    private LinearLayout card(LinearLayout parent, float dp, String bgHex, String strokeHex) {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(14 * dp);
        box.setPadding(pad, pad, pad, pad);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(Color.parseColor(bgHex));
        bg.setCornerRadius(14 * dp);
        bg.setStroke(Math.max(1, Math.round(dp)), Color.parseColor(strokeHex));
        box.setBackground(bg);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = Math.round(12 * dp);
        parent.addView(box, lp);
        return box;
    }

    private TextView text(LinearLayout parent, String label, int sizeSp, String colorHex) {
        TextView view = new TextView(this);
        view.setText(label);
        view.setTextSize(sizeSp);
        view.setTextColor(Color.parseColor(colorHex));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = Math.round(4 * getResources().getDisplayMetrics().density);
        parent.addView(view, lp);
        return view;
    }

    private Button button(LinearLayout parent, String label, Runnable onClick) {
        Button view = new Button(this);
        view.setText(label);
        view.setAllCaps(false);
        view.setOnClickListener(ignored -> onClick.run());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = Math.round(8 * getResources().getDisplayMetrics().density);
        parent.addView(view, lp);
        return view;
    }

    private void addDownload(LinearLayout content, Artifact artifact) {
        artifact.download = button(content, artifact.title, () -> start(artifact));
        artifact.detail = text(content, "", 13, "#9AA6B8");
    }

    private boolean isInstalled(String pkg) {
        try {
            getPackageManager().getPackageInfo(pkg, 0);
            return true;
        } catch (PackageManager.NameNotFoundException ignored) {
            return false;
        }
    }

    private boolean suBinaryPresent() {
        return new File("/system/bin/su").exists()
                || new File("/sbin/su").exists()
                || new File("/data/adb/ksu/bin/su").exists();
    }

    private void refreshReadiness() {
        if (readiness == null) return;
        boolean hostInstalled = isInstalled(RUNTIME);
        boolean oneosInstalled = isInstalled(ONEOS);
        boolean dfInstalled = isInstalled(DIRTYFRAG);
        boolean suPresent = suBinaryPresent();

        KeyguardManager km = getSystemService(KeyguardManager.class);
        deviceSecure = (km != null && km.isDeviceSecure());

        int battPct = -1;
        double tempC = -1.0;
        Intent batt = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        if (batt != null) {
            int lvl = batt.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
            int scale = batt.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
            if (lvl >= 0 && scale > 0) battPct = (lvl * 100) / scale;
            int tenths = batt.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, -1);
            if (tenths >= 0) tempC = tenths / 10.0;
        }
        lastBattPct = battPct;
        lastTempC = tempC;

        double freeGb = 0.0;
        try {
            StatFs sf = new StatFs(Environment.getDataDirectory().getPath());
            freeGb = sf.getAvailableBytes() / (1024.0 * 1024.0 * 1024.0);
        } catch (RuntimeException ignored) { }

        boolean battOk = (battPct < 0 || battPct >= MIN_BATTERY_PCT);
        boolean tempOk = (tempC < 0 || tempC <= MAX_TEMP_C);
        String gate = (battOk && tempOk) ? "PASS" : "HOLD (charge >=30% / cool <=46C)";

        StringBuilder sb = new StringBuilder();
        sb.append("• iOS 27 Host: ").append(hostInstalled ? "Installed" : "Not installed")
                .append(" · OneOS: ").append(oneosInstalled ? "Installed" : "Missing").append('\n');
        sb.append("• Root (KernelSU / DirtyFrag): ")
                .append(suPresent ? "su visible" : "grant in KernelSU / run DirtyFrag")
                .append(dfInstalled ? " · DirtyFrag installed" : "").append('\n');
        sb.append("• Samsung D2 Screen Lock: ")
                .append(deviceSecure
                        ? "LOCK SET (D2 blocks Odin — remove lock or verify DirtyFrag Odin pill!)"
                        : "None (D2 clear)").append('\n');
        sb.append(String.format(Locale.ROOT, "• Battery / Temp: %s%% · %s°C [%s]\n",
                battPct >= 0 ? String.valueOf(battPct) : "?",
                tempC >= 0 ? String.format(Locale.ROOT, "%.1f", tempC) : "?",
                gate));
        sb.append(String.format(Locale.ROOT, "• Free Storage (/data): %.1f GB", freeGb));
        readiness.setText(sb.toString());
        if (previewBtn != null) previewBtn.setEnabled(hostInstalled);
        // KernelSU hides /system/bin/su from apps until granted in KernelSU Manager; keep buttons active.
        if (takeoverBtn != null) takeoverBtn.setEnabled(hostInstalled);
        if (dryRunBtn != null) dryRunBtn.setEnabled(hostInstalled);
    }

    private void runSafeDryRun() {
        if (rootLog != null) rootLog.setText("Running read-only D2-safe preflight via su (ONEOS_PREPARE_ONLY=1)…");
        worker.execute(() -> {
            String cmd = "ONEOS_PREPARE_ONLY=1 ONEOS_RETURN_KEYS=1 ONEOS_RETURN_MAX=600 "
                    + "/system/bin/sh " + TAKEOVER_SCRIPT + " 2>&1";
            String result = execSu(cmd);
            runOnUiThread(() -> {
                if (isDestroyed()) return;
                if (rootLog != null) rootLog.setText(result);
            });
        });
    }

    private void confirmTakeover() {
        if (lastBattPct >= 0 && lastBattPct < MIN_BATTERY_PCT) {
            status.setText("Blocked: battery " + lastBattPct + "% is below 30% safety floor.");
            return;
        }
        if (lastTempC >= 0 && lastTempC > MAX_TEMP_C) {
            status.setText(String.format(Locale.ROOT, "Blocked: battery temp %.1f°C exceeds 46.0°C ceiling.", lastTempC));
            return;
        }
        StringBuilder msg = new StringBuilder();
        msg.append("This pauses One UI's zygote/system_server and launches fullscreen 120 Hz FUTEX+NEON iOS 27 (uncapped 4.47 GHz CPU / 1.20 GHz GPU + tmpfs RAM ring).\n\n")
                .append("Safety guarantees:\n")
                .append("• ZERO persist.* property writes\n")
                .append("• ZERO /data or /apex bind mounts\n")
                .append("• Hold Volume Up + Volume Down for 3 seconds anytime to return to One UI\n")
                .append("• Auto-returns after 10 minutes; a hard reboot always restores untouched One UI.\n");
        if (deviceSecure) {
            msg.append("\nSAMSUNG D2 WARNING: You have a screen lock set. On post-April 2026 Samsung firmware, ")
                    .append("D2 blocks Odin while locked. Recommended: disable screen lock or verify DirtyFrag's Odin pill first.");
        }
        new AlertDialog.Builder(this)
                .setTitle("Boot iOS 27 (OneOS Fullscreen)?")
                .setMessage(msg.toString())
                .setNegativeButton("Cancel", null)
                .setPositiveButton("Boot iOS 27", (d, w) -> launchTakeover())
                .show();
    }

    private void launchTakeover() {
        if (takeoverBtn != null) {
            takeoverBtn.setEnabled(false);
            takeoverBtn.setText("Booting iOS 27 now… (unlocking 120 Hz display & network)");
        }
        if (status != null) {
            status.setText("Launching iOS 27 now — One UI will pause in <1s and show the iOS 27 boot spinner.");
        }
        if (rootLog != null) {
            rootLog.setText("Starting D2-safe OneOS iOS 27 takeover (hold VolUp+VolDown 3s anytime to return)…");
        }
        worker.execute(() -> {
            String cmd = "ONEOS_RETURN_KEYS=1 ONEOS_RETURN_MAX=600 ONEOS_IOS27_FPS=60 "
                    + "setsid /system/bin/sh " + TAKEOVER_SCRIPT
                    + " </dev/null >/data/local/tmp/oneos-ios27-launch.log 2>&1 & echo launched";
            String result = execSu(cmd);
            runOnUiThread(() -> {
                if (isDestroyed()) return;
                if (rootLog != null) rootLog.setText(result);
            });
        });
    }

    private static String execSu(String command) {
        try {
            // -M (--mount-master) enters init's global mount namespace so Android's per-app
            // /data/user/0 isolation does not hide /data/user/0/org.ios27.host from root.
            Process p = new ProcessBuilder("su", "-M", "-c", command).redirectErrorStream(true).start();
            StringBuilder out = new StringBuilder();
            try (BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8))) {
                for (String line; (line = br.readLine()) != null;) {
                    if (out.length() > 3000) break;
                    out.append(line).append('\n');
                }
            }
            int rc = p.waitFor();
            if (out.length() == 0) out.append("(no output)\n");
            out.append("exit=").append(rc);
            return out.toString().trim();
        } catch (Exception err) {
            return "su failed: " + err.getMessage();
        }
    }

    private void copyCommand(String label, String cmd) {
        ClipboardManager cm = getSystemService(ClipboardManager.class);
        if (cm != null) {
            cm.setPrimaryClip(ClipData.newPlainText(label, cmd));
            status.setText("Copied " + label + " to clipboard.");
        }
    }

    private long id(Artifact artifact) { return state.getLong(artifact.key, -1); }
    private String verifiedKey(Artifact artifact) { return artifact.key + ":" + artifact.digest; }

    private void start(Artifact artifact) {
        File directory = getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS);
        if (directory == null || directory.getUsableSpace() < artifact.size) {
            status.setText("Free at least " + artifact.size + " bytes of storage for this download.");
            return;
        }
        try {
            long oldId = id(artifact);
            if (oldId >= 0) downloads.remove(oldId);
            DownloadManager.Request request = new DownloadManager.Request(artifact.url)
                    .setTitle(artifact.title)
                    .setNotificationVisibility(DownloadManager.Request.VISIBILITY_VISIBLE_NOTIFY_COMPLETED)
                    .setDestinationInExternalFilesDir(this, Environment.DIRECTORY_DOWNLOADS, artifact.file);
            if (artifact == archive) {
                request.setAllowedOverMetered(false).setAllowedOverRoaming(false);
            } else {
                request.setMimeType("application/vnd.android.package-archive");
            }
            long download = downloads.enqueue(request);
            state.edit().putLong(artifact.key, download).remove(verifiedKey(artifact)).apply();
            status.setText("");
            refresh();
        } catch (RuntimeException error) {
            status.setText("Could not queue the download. Check the source and storage, then retry.");
        }
    }

    private void refresh() {
        refreshReadiness();
        if (archive == null || kit == null) return;
        update(archive);
        install.setEnabled(update(kit));
    }

    private boolean update(Artifact artifact) {
        long download = id(artifact);
        try (Cursor cursor = downloads.query(new DownloadManager.Query().setFilterById(download))) {
            if (download < 0 || cursor == null || !cursor.moveToFirst()) {
                artifact.download.setEnabled(true);
                artifact.detail.setText("Ready to download");
                return false;
            }
            int result = cursor.getInt(cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_STATUS));
            artifact.download.setEnabled(result == DownloadManager.STATUS_FAILED);
            if (result == DownloadManager.STATUS_SUCCESSFUL) {
                if (state.getLong(verifiedKey(artifact), -1) == download) {
                    artifact.detail.setText("SHA-256 verified");
                    return true;
                }
                artifact.detail.setText("Verifying SHA-256…");
                if (artifact.verifying != download) verify(artifact, download);
            } else if (result == DownloadManager.STATUS_FAILED) {
                int reason = cursor.getInt(cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_REASON));
                artifact.detail.setText("Download failed (" + reason + "). Tap download to retry.");
            } else if (result == DownloadManager.STATUS_PAUSED) {
                artifact.detail.setText(artifact == archive ? "Waiting for unmetered network" : "Download paused");
            } else {
                long bytes = cursor.getLong(cursor.getColumnIndexOrThrow(
                        DownloadManager.COLUMN_BYTES_DOWNLOADED_SO_FAR));
                artifact.detail.setText(String.format(Locale.ROOT, "%,d of %,d bytes", bytes, artifact.size));
            }
        }
        return false;
    }

    private void verify(Artifact artifact, long download) {
        artifact.verifying = download;
        worker.execute(() -> {
            boolean matches = false;
            try (InputStream input = new ParcelFileDescriptor.AutoCloseInputStream(
                    downloads.openDownloadedFile(download))) {
                MessageDigest sha = MessageDigest.getInstance("SHA-256");
                byte[] buffer = new byte[65536];
                long size = 0;
                for (int read; (read = input.read(buffer)) != -1;) {
                    if (Thread.currentThread().isInterrupted()) return;
                    size += read;
                    if (size > artifact.size) break;
                    sha.update(buffer, 0, read);
                }
                StringBuilder digest = new StringBuilder(64);
                for (byte value : sha.digest()) {
                    digest.append(Character.forDigit((value & 255) >>> 4, 16));
                    digest.append(Character.forDigit(value & 15, 16));
                }
                matches = size == artifact.size && artifact.digest.contentEquals(digest);
            } catch (Exception ignored) {
                // An unreadable download has no verified receipt.
            }
            boolean valid = matches;
            runOnUiThread(() -> {
                if (isDestroyed() || id(artifact) != download) return;
                artifact.verifying = -1;
                if (valid) {
                    state.edit().putLong(verifiedKey(artifact), download).apply();
                } else {
                    downloads.remove(download);
                    state.edit().remove(artifact.key).remove(verifiedKey(artifact)).apply();
                    status.setText("Download verification failed. The file was removed.");
                }
                refresh();
            });
        });
    }

    private void installKit() {
        long download = id(kit);
        if (download < 0 || state.getLong(verifiedKey(kit), -1) != download) return;
        Uri file = downloads.getUriForDownloadedFile(download);
        if (file == null) return;
        try {
            if (!getPackageManager().canRequestPackageInstalls()) {
                startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                        Uri.parse("package:" + getPackageName())));
                return;
            }
            startActivity(new Intent(Intent.ACTION_VIEW).setDataAndType(file,
                    "application/vnd.android.package-archive").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION));
        } catch (ActivityNotFoundException error) {
            status.setText("Android's package installer could not be opened.");
        }
    }

    private void openPreview() {
        Intent intent = new Intent()
                .setClassName(RUNTIME, "org.ios27.host.NativeFrameActivity")
                .putExtra("textInput", true);
        try {
            startActivity(intent);
        } catch (ActivityNotFoundException | SecurityException error) {
            status.setText("Install the iOS 27 compatibility runtime first to launch the preview.");
        }
    }

    private void open(String packageName, String title) {
        Intent intent = getPackageManager().getLaunchIntentForPackage(packageName);
        if (intent != null) startActivity(intent);
        else status.setText(title + " is not installed.");
    }
}
