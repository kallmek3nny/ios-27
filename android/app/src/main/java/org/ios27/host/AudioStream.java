package org.ios27.host;

import java.io.DataInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** Output frames from the pinned simaudio HAL. The stream may split any sample across reads. */
final class AudioStream {
    final int sampleRate, channels;
    private final InputStream input;
    private final ByteBuffer pending = ByteBuffer.allocate(8192).order(ByteOrder.LITTLE_ENDIAN);

    AudioStream(InputStream input) throws IOException {
        this.input = input;
        DataInputStream header = new DataInputStream(input);
        if (header.readInt() != 0x78383641 || header.readInt() != 0) { // "x86A", output
            throw new IOException("Expected simulator playback stream");
        }
        sampleRate = Integer.reverseBytes(header.readInt());
        channels = Integer.reverseBytes(header.readInt());
        if ((sampleRate != 44100 && sampleRate != 48000) || (channels != 1 && channels != 2)) {
            throw new IOException("Unsupported simulator audio format");
        }
    }

    /** Return an integral number of interleaved frames, measured in samples. */
    int read(float[] output) throws IOException {
        int frameBytes = channels * Float.BYTES;
        if (output.length < channels) throw new IllegalArgumentException("Need at least one audio frame");
        while (pending.position() < frameBytes) {
            int n = input.read(pending.array(), pending.position(), pending.remaining());
            if (n < 0 && pending.position() == 0) return -1;
            if (n <= 0) throw new EOFException("Incomplete simulator audio frame");
            pending.position(pending.position() + n);
        }
        pending.flip();
        int samples = Math.min(output.length / channels, pending.remaining() / frameBytes) * channels;
        for (int i = 0; i < samples; ++i) {
            float sample = pending.getFloat();
            output[i] = Float.isFinite(sample) ? Math.max(-1f, Math.min(1f, sample)) : 0f;
        }
        pending.compact();
        return samples;
    }
}
