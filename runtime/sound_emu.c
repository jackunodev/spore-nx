// Sound in the PC emulator: none, but the mix can be recorded.
#ifdef EMU
#include "runtime.h"
#include "sound.h"

int host_audio_start(int rate, int channels, void (*fill)(int16_t *, int)) { (void)rate; (void)channels; (void)fill; return 0; }
void host_audio_stop(void) {}

static int file = -2;                               // -2: not looked yet, -1: not recording
static uint32_t frames;
int emu_audio_recording(void)
{
    HostStat st;
    if (file == -2) file = host_stat("user/sound.wav", &st) ? -1 : host_open("user/sound.wav", HF_WRITE | HF_CREATE | HF_TRUNC);
    return file >= 0;
}
void emu_audio_write(const int16_t *out, int n)
{
    host_pwrite(file, out, 4 * n, 44 + 4ull * frames);
    frames += n;
    uint32_t h[11] = {0x46464952, 36 + 4 * frames, 0x45564157, 0x20746d66, 16, 2 << 16 | 1, SOUND_RATE, 4 * SOUND_RATE, 16 << 16 | 4, 0x61746164, 4 * frames};
    host_pwrite(file, h, 44, 0);                    // the header stays right even if the run is cut off
}
#endif
