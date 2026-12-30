// Sound on the Switch: audout, which takes 48 kHz 16-bit stereo in page-aligned blocks. Needs -D__SWITCH__ and libnx.
#ifdef __SWITCH__
#include <string.h>
#include <switch.h>
#include "sound.h"

enum { FRAMES = 1024, COUNT = 3 };                  // 64 ms in flight
static int16_t samples[COUNT][2 * FRAMES] __attribute__((aligned(0x1000)));     // native memory: guest memory must not go to a system service
static AudioOutBuffer buffers[COUNT];
static void (*source)(int16_t *, int);
static Thread thread;
static volatile int stop;

static int send(int k)
{
    source(samples[k], FRAMES);
    armDCacheFlush(samples[k], sizeof samples[k]);
    buffers[k] = (AudioOutBuffer){.buffer = samples[k], .buffer_size = sizeof samples[k], .data_size = sizeof samples[k]};
    return R_SUCCEEDED(audoutAppendAudioOutBuffer(&buffers[k]));
}
static void run(void *unused)
{
    (void)unused;
    int ok = 1;
    for (int k = 0; k < COUNT; k++) ok &= send(k);
    while (!stop) {
        if (!ok) {                                  // no output any more: keep the game's cursors moving
            source(samples[0], FRAMES);
            svcSleepThread(FRAMES * 1000000000ll / SOUND_RATE);
            continue;
        }
        AudioOutBuffer *done = NULL;
        u32 n = 0;
        // one buffer comes back per call; several may have finished before the event was seen
        Result r = audoutWaitPlayFinish(&done, &n, 200000000);
        while (ok && !stop && R_SUCCEEDED(r) && n && done) {
            ok = send(done - buffers);
            done = NULL;
            n = 0;
            r = audoutGetReleasedAudioOutBuffer(&done, &n);
        }
    }
}
int host_audio_start(int rate, int channels, void (*fill)(int16_t *, int))
{
    if (rate != SOUND_RATE || channels != 2 || R_FAILED(audoutInitialize())) return 0;
    if (audoutGetSampleRate() != SOUND_RATE || audoutGetChannelCount() != 2 || audoutGetPcmFormat() != PcmFormat_Int16 || R_FAILED(audoutStartAudioOut())) { audoutExit(); return 0; }
    source = fill;
    stop = 0;
    // above the game's threads (0x3b), which take turns and would make it crackle
    if (R_FAILED(threadCreate(&thread, run, NULL, NULL, 0x10000, 0x2b, 2))) { audoutStopAudioOut(); audoutExit(); return 0; }
    if (R_FAILED(threadStart(&thread))) { threadClose(&thread); audoutStopAudioOut(); audoutExit(); return 0; }
    return COUNT * FRAMES;
}
void host_audio_stop(void)
{
    if (!source) return;
    stop = 1;
    threadWaitForExit(&thread);
    threadClose(&thread);
    audoutStopAudioOut();
    audoutExit();
    source = NULL;
}
#endif
