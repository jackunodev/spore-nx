// Sound on Windows: waveOut on the default device. Link with -lwinmm.
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include "sound.h"
#include <stdlib.h>

enum { FRAMES = 1024, COUNT = 3 };                  // 64 ms in flight
static int16_t samples[COUNT][2 * FRAMES];
static WAVEHDR headers[COUNT];
static HWAVEOUT out;
static HANDLE thread, wake;
static void (*source)(int16_t *, int);
static volatile LONG stop;

static int open_device(void)
{
    WAVEFORMATEX f = {.wFormatTag = WAVE_FORMAT_PCM, .nChannels = 2, .nSamplesPerSec = SOUND_RATE, .nAvgBytesPerSec = 4 * SOUND_RATE, .nBlockAlign = 4, .wBitsPerSample = 16};
    if (waveOutOpen(&out, WAVE_MAPPER, &f, (DWORD_PTR)wake, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) { out = NULL; return 0; }
    for (int k = 0; k < COUNT; k++) {
        headers[k] = (WAVEHDR){.lpData = (char *)samples[k], .dwBufferLength = sizeof samples[k]};
        if (waveOutPrepareHeader(out, &headers[k], sizeof headers[k]) != MMSYSERR_NOERROR) { waveOutClose(out); out = NULL; return 0; }
        headers[k].dwFlags |= WHDR_DONE;            // free to fill
    }
    return 1;
}
static void close_device(void)
{
    waveOutReset(out);
    for (int k = 0; k < COUNT; k++) waveOutUnprepareHeader(out, &headers[k], sizeof headers[k]);
    waveOutClose(out);
    out = NULL;
}
static DWORD WINAPI run(void *unused)
{
    (void)unused;
    int k = 0, idle = 0;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (!stop) {
        if (!out) {                                 // device gone: keep the cursors moving, look for another one every two seconds
            source(samples[0], FRAMES);
            Sleep(FRAMES * 1000 / SOUND_RATE);
            if (++idle % 100 == 0 && open_device()) k = 0;
            continue;
        }
        if (!(headers[k].dwFlags & WHDR_DONE)) { WaitForSingleObject(wake, 100); continue; }
        source(samples[k], FRAMES);
        headers[k].dwFlags &= ~WHDR_DONE;
        if (waveOutWrite(out, &headers[k], sizeof headers[k]) != MMSYSERR_NOERROR) close_device();
        else k = (k + 1) % COUNT;
    }
    if (out) close_device();
    return 0;
}
int host_audio_start(int rate, int channels, void (*fill)(int16_t *, int))
{
    if (rate != SOUND_RATE || channels != 2) return 0;
    if (getenv("MUTE") || (!getenv("SHOW") && !getenv("SOUND"))) return 0;      // hidden test runs are silent; the mixer then follows the clock
    if (!wake) wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!open_device()) return 0;
    source = fill;
    stop = 0;
    thread = CreateThread(NULL, 0, run, NULL, 0, NULL);
    if (!thread) { close_device(); return 0; }
    return COUNT * FRAMES;
}
void host_audio_stop(void)
{
    if (!thread) return;
    stop = 1;
    SetEvent(wake);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    thread = NULL;
}
#endif
