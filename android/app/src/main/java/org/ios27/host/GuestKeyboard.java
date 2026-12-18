package org.ios27.host;

import android.content.Context;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.View;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;

/** An editor for the debug frame view. Each UIKit focus owns a separate stream. */
final class GuestKeyboard extends View implements AutoCloseable {
    private final File endpoint;
    private final InputMethodManager ime;
    private final ScheduledExecutorService reader = Executors.newSingleThreadScheduledExecutor();
    private final ThreadPoolExecutor writer = new ThreadPoolExecutor(1, 1, 0, TimeUnit.MILLISECONDS,
            new ArrayBlockingQueue<>(64));
    private volatile LocalSocket current;
    private volatile boolean running;
    private LocalSocket focused;
    private TextEdits edits;

    @android.annotation.SuppressLint("ViewConstructor") // Requires the selected simulator device directory.
    GuestKeyboard(Context context, File data) {
        super(context);
        endpoint = new File(data, "textinput.sock");
        ime = context.getSystemService(InputMethodManager.class);
        setFocusableInTouchMode(true);
        setImportantForAutofill(IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS);
        reader.scheduleWithFixedDelay(this::connect, 0, 400, TimeUnit.MILLISECONDS);
    }

    void start() { running = true; }

    private void connect() {
        if (!running || !endpoint.exists()) return;
        LocalSocket socket = new LocalSocket(LocalSocket.SOCKET_STREAM);
        current = socket;
        try {
            if (!running) return;
            socket.connect(new LocalSocketAddress(endpoint.getAbsolutePath(), LocalSocketAddress.Namespace.FILESYSTEM));
            if (socket.getInputStream().read() != 'R') return;
            post(() -> {
                if (!running || current != socket) return;
                focused = socket;
                edits = new TextEdits(commands -> send(socket, commands));
                requestFocus();
                show();
            });
            // A focus change closes the guest end even when no frames are changing.
            socket.getInputStream().read();
        } catch (IOException ignored) {
            // The app may have resigned focus or left a stale socket at exit.
        } finally {
            current = null;
            disconnect(socket);
            post(() -> { if (focused == socket) hide(); });
        }
    }

    private boolean send(LocalSocket socket, String commands) {
        if (!running || current != socket || focused != socket) return false;
        try {
            writer.execute(() -> {
                if (!running || current != socket) return;
                try { socket.getOutputStream().write(commands.getBytes(StandardCharsets.US_ASCII)); }
                catch (IOException ignored) { disconnect(socket); }
            });
            return true;
        } catch (RejectedExecutionException full) {
            disconnect(socket);
            return false;
        }
    }

    private static void disconnect(LocalSocket socket) {
        if (socket == null) return;
        try { socket.shutdownInput(); } catch (IOException ignored) { }
        try { socket.shutdownOutput(); } catch (IOException ignored) { }
        try { socket.close(); } catch (IOException ignored) { }
    }

    void show() {
        if (focused == null || !running || !hasWindowFocus()) return;
        ime.restartInput(this);
        ime.showSoftInput(this, InputMethodManager.SHOW_IMPLICIT);
    }

    /** Pastes text from the Android clipboard into the currently focused iOS text field. */
    boolean pasteText(CharSequence value) {
        TextEdits target = edits;
        if (target == null || value == null || value.length() == 0) return false;
        return target.replace(value, false);
    }

    private void hide() {
        if (focused == null) return;
        focused = null;
        edits = null;
        ime.hideSoftInputFromWindow(getWindowToken(), 0);
        clearFocus();
    }

    @Override public boolean onCheckIsTextEditor() { return focused != null; }

    @Override public InputConnection onCreateInputConnection(EditorInfo info) {
        TextEdits target = edits;
        if (target == null) return null;
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
        info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING |
                EditorInfo.IME_ACTION_DONE;
        info.initialSelStart = info.initialSelEnd = 0;
        return new BaseInputConnection(this, true) {
            @Override public boolean commitText(CharSequence value, int position) {
                return edits == target && target.replace(value, false);
            }
            @Override public boolean setComposingText(CharSequence value, int position) {
                return edits == target && target.replace(value, true);
            }
            @Override public boolean finishComposingText() { target.finish(); return true; }
            @Override public boolean deleteSurroundingText(int before, int after) {
                return edits == target && after == 0 && target.delete(before);
            }
            @Override public boolean deleteSurroundingTextInCodePoints(int before, int after) {
                return deleteSurroundingText(before, after);
            }
            @Override public boolean performEditorAction(int action) {
                if (edits != target) return false;
                target.submit();
                ime.hideSoftInputFromWindow(getWindowToken(), 0);
                return true;
            }
        };
    }

    @Override public boolean onKeyDown(int key, KeyEvent event) {
        if (edits != null && !event.isCtrlPressed() && !event.isAltPressed() && !event.isMetaPressed()) {
            if (key == KeyEvent.KEYCODE_DEL) return edits.delete(1);
            if (key == KeyEvent.KEYCODE_ENTER || key == KeyEvent.KEYCODE_NUMPAD_ENTER) return edits.submit();
            int unicode = event.getUnicodeChar();
            if (unicode > 0 && Character.isValidCodePoint(unicode))
                return edits.replace(new String(Character.toChars(unicode)), false);
        }
        return super.onKeyDown(key, event);
    }

    void stop() {
        running = false;
        LocalSocket socket = current;
        current = null;
        writer.getQueue().clear();
        hide();
        disconnect(socket);
    }

    @Override public void close() {
        stop();
        reader.shutdownNow();
        writer.shutdownNow();
    }
}
