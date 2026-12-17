package org.ios27.host;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;

public final class AudioStreamTest {
    private static byte[] encode(int direction, int rate, int channels, float... samples) {
        ByteBuffer data = ByteBuffer.allocate(16 + samples.length * 4).order(ByteOrder.LITTLE_ENDIAN);
        data.put(new byte[]{'x', '8', '6', 'A'}).putInt(direction).putInt(rate).putInt(channels);
        for (float value : samples) data.putFloat(value);
        return data.array();
    }

    private static void reject(byte[] data) {
        try {
            AudioStream stream = new AudioStream(new ByteArrayInputStream(data));
            while (stream.read(new float[16]) != -1) { /* consume complete frames */ }
            throw new AssertionError("accepted invalid stream");
        } catch (IOException expected) { }
    }

    public static void main(String[] args) throws IOException {
        byte[] data = encode(0, 48000, 2, .125f, -.25f, 1.4f, -1.2f, Float.NaN, Float.POSITIVE_INFINITY);
        for (int split = 1; split <= data.length; ++split) {
            int limit = split;
            AudioStream stream = new AudioStream(new ByteArrayInputStream(data) {
                @Override public int read(byte[] b, int off, int len) {
                    return super.read(b, off, Math.min(limit, len));
                }
            });
            float[] frame = new float[3];
            for (float[] expected : new float[][]{{.125f, -.25f}, {1, -1}, {0, 0}}) {
                if (stream.read(frame) != 2 || frame[0] != expected[0] || frame[1] != expected[1])
                    throw new AssertionError("lost stereo alignment at split " + split);
            }
            if (stream.read(frame) != -1) throw new AssertionError("missing EOF");
        }
        AudioStream mono = new AudioStream(new ByteArrayInputStream(encode(0, 44100, 1, .75f)));
        if (mono.channels != 1 || mono.sampleRate != 44100 || mono.read(new float[1]) != 1)
            throw new AssertionError("mono frame");
        reject(encode(1, 48000, 1));
        reject(encode(0, 48000, 4));
        reject(encode(0, 0, 1));
        reject(Arrays.copyOf(data, 14));
        reject(Arrays.copyOf(data, data.length - 1));
        data[0] = 'X';
        reject(data);
        System.out.println("Audio passed mono, stereo, fragmented samples, clipping and invalid stream checks");
    }
}
