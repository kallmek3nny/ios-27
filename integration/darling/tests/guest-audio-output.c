/* Exercise the simulator's default output through CoreAudio's IOProc API.
 * A short, quiet tone with ramps, followed by silence to flush the stream. */
#include <CoreAudio/AudioHardware.h>
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static atomic_uint rendered;
static double rate;

static OSStatus render(AudioObjectID device, const AudioTimeStamp *now,
                       const AudioBufferList *input, const AudioTimeStamp *input_time,
                       AudioBufferList *output, const AudioTimeStamp *output_time, void *context)
{
    (void)device; (void)now; (void)input; (void)input_time; (void)output_time; (void)context;
    if (!output || output->mNumberBuffers != 1) return -1;
    AudioBuffer *buffer = &output->mBuffers[0];
    if (!buffer->mData || buffer->mNumberChannels != 2 || buffer->mDataByteSize % 8) return -1;
    float *samples = buffer->mData;
    unsigned start = atomic_load(&rendered), count = buffer->mDataByteSize / 8;
    for (unsigned i = 0; i < count; ++i) {
        double t = (start + i) / rate;
        double envelope = t < 0.01 ? 100 * t : t < 0.23 ? 1 : t < 0.24 ? (0.24 - t) * 100 : 0;
        float value = (float)(0.035 * envelope * sin(6.283185307179586 * 440.0 * t));
        samples[2*i] = samples[2*i + 1] = value;
    }
    atomic_fetch_add(&rendered, count);
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!getenv("X86SIM_AUDIO_SOCKET")) return 2;
    AudioDeviceID device = 0;
    AudioObjectPropertyAddress property = { kAudioHardwarePropertyDefaultOutputDevice,
                                           kAudioObjectPropertyScopeGlobal, 0 };
    UInt32 size = sizeof(device);
    OSStatus rc = AudioObjectGetPropertyData(kAudioObjectSystemObject, &property, 0, NULL, &size, &device);
    printf("CoreAudio output=%u status=%d\n", (unsigned)device, (int)rc);
    if (rc || !device || size != sizeof(device)) return 3;
    property.mSelector = kAudioDevicePropertyNominalSampleRate;
    size = sizeof(rate);
    if (AudioObjectGetPropertyData(device, &property, 0, NULL, &size, &rate) ||
            size != sizeof(rate) || (rate != 48000 && rate != 44100)) return 4;
    AudioDeviceIOProcID proc = NULL;
    if (AudioDeviceCreateIOProcID(device, render, NULL, &proc)) return 5;
    if (AudioDeviceStart(device, proc)) return 6;
    for (int i = 0; i < 150 && atomic_load(&rendered) < rate * 0.5; ++i) usleep(20000);
    if (AudioDeviceStop(device, proc) || AudioDeviceDestroyIOProcID(device, proc)) return 7;
    unsigned frames = atomic_load(&rendered);
    if (frames < rate * 0.5) return 8;
    printf("DARWIN_AUDIO_OUTPUT_OK frames=%u rate=%.0f\n", frames, rate);
    return 0;
}
