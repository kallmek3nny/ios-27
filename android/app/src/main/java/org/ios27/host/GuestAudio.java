package org.ios27.host;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Receive simulator HAL output in the foreground preview. Android mixes the tracks. */
final class GuestAudio implements AutoCloseable {
    private static final String TAG = "ios27-audio";
    private static final int MAX_STREAMS = 8;
    private final File path;
    private final ExecutorService listener = Executors.newSingleThreadExecutor();
    private final ExecutorService playback = Executors.newFixedThreadPool(MAX_STREAMS);
    private final Set<LocalSocket> streams = new HashSet<>();
    private LocalSocket endpoint;
    private int generation;

    GuestAudio(File data, String name) {
        if (!name.matches("audio-[0-9a-f]{8}\\.sock")) throw new IllegalArgumentException("Invalid audio endpoint");
        path = new File(data, name);
    }

    synchronized void start() {
        int epoch = ++generation;
        listener.execute(() -> listen(epoch));
    }

    private void listen(int epoch) {
        boolean bound = false;
        try (LocalSocket socket = new LocalSocket(LocalSocket.SOCKET_STREAM)) {
            socket.bind(new LocalSocketAddress(path.getAbsolutePath(), LocalSocketAddress.Namespace.FILESYSTEM));
            bound = true;
            Os.chmod(path.getAbsolutePath(), 0600);
            try (LocalServerSocket server = new LocalServerSocket(socket.getFileDescriptor())) {
                synchronized (this) {
                    if (epoch != generation) return;
                    endpoint = socket;
                }
                for (;;) {
                    LocalSocket client = server.accept();
                    boolean accepted = false;
                    try {
                        if (client.getPeerCredentials().getUid() != Process.myUid()) continue;
                        synchronized (this) {
                            if (epoch != generation) return;
                            if (streams.size() >= MAX_STREAMS) continue;
                            streams.add(client);
                            playback.execute(() -> play(client));
                            accepted = true;
                        }
                    } finally {
                        if (!accepted) client.close();
                    }
                }
            }
        } catch (IOException | ErrnoException e) {
            synchronized (this) {
                if (generation == epoch) Log.w(TAG, "Cannot listen for guest audio", e);
            }
        } finally {
            synchronized (this) { endpoint = null; }
            if (bound && !path.delete() && path.exists()) Log.w(TAG, "Could not remove audio socket");
        }
    }

    private void play(LocalSocket client) {
        AudioTrack track = null;
        try (LocalSocket socket = client) {
            socket.setSoTimeout(5000);
            AudioStream stream = new AudioStream(socket.getInputStream());
            int mask = stream.channels == 1 ? AudioFormat.CHANNEL_OUT_MONO : AudioFormat.CHANNEL_OUT_STEREO;
            int min = AudioTrack.getMinBufferSize(stream.sampleRate, mask, AudioFormat.ENCODING_PCM_FLOAT);
            if (min <= 0) throw new IOException("Unsupported output configuration");
            track = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build())
                    .setAudioFormat(new AudioFormat.Builder().setChannelMask(mask).setSampleRate(stream.sampleRate)
                            .setEncoding(AudioFormat.ENCODING_PCM_FLOAT).build())
                    .setBufferSizeInBytes(Math.max(min, stream.sampleRate / 20 * stream.channels * Float.BYTES))
                    .setTransferMode(AudioTrack.MODE_STREAM).build();
            track.play();
            float[] samples = new float[2048];
            long written = 0;
            for (int count; (count = stream.read(samples)) >= 0;) {
                for (int i = 0; i < count;) {
                    int n = track.write(samples, i, count - i, AudioTrack.WRITE_BLOCKING);
                    if (n <= 0) throw new IOException("AudioTrack write failed " + n);
                    i += n;
                    written += n;
                }
            }
            track.stop();
            Log.i(TAG, "Guest playback frames=" + written / stream.channels + " rate=" + stream.sampleRate);
        } catch (IOException | IllegalStateException | IllegalArgumentException | UnsupportedOperationException e) {
            Log.w(TAG, "Guest audio stream ended", e);
        } finally {
            if (track != null) track.release();
            synchronized (this) { streams.remove(client); }
        }
    }

    synchronized void stop() {
        ++generation;
        if (endpoint != null) {
            try { Os.shutdown(endpoint.getFileDescriptor(), OsConstants.SHUT_RDWR); }
            catch (ErrnoException ignored) { /* Already closed. */ }
        }
        for (LocalSocket socket : streams) {
            try { socket.shutdownInput(); } catch (IOException ignored) { }
        }
    }

    @Override public void close() {
        stop();
        listener.shutdown();
        playback.shutdown();
    }
}
