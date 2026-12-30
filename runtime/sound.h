// Sound output of the machine we run on (sound_nx.c, sound_pc.c, sound_emu.c). The mixer above it is dsound.c.
#pragma once
#include <stdint.h>

enum { SOUND_RATE = 48000 };
// Opens the default output for 16-bit stereo and calls fill from a thread of its own whenever a block is needed. Returns the
// number of frames between a call of fill and the moment its first sample is heard, or 0 when there is no device. Once started,
// fill keeps being called at the right pace even if the device disappears.
int host_audio_start(int rate, int channels, void (*fill)(int16_t *out, int frames));
void host_audio_stop(void);                     // call before the program ends; fill is not called any more afterwards

#ifdef EMU
// The emulator has no device. While recording, the mixer hands its output here instead; it goes to user/sound.wav.
// Recording is on when that file exists at the start.
int emu_audio_recording(void);
void emu_audio_write(const int16_t *out, int frames);
#endif
