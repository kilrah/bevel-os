// Sound: a small software mixer feeding one I2S output (44.1 kHz, 16 bit, stereo).
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum { AUDIO_U8_MONO = 0, AUDIO_S16_MONO = 1, AUDIO_S16_STEREO = 2 };
enum { CHIME_STARTUP = 0, CHIME_INFO, CHIME_ERROR, CHIME_SHUTTER, CHIME_COUNT };

void audio_start(void);
bool audio_ok(void);

// Master volume, 0..100 (saved with the settings), and whether the OS makes its own sounds.
extern int audio_volume;
extern int audio_system_sounds;

// Where the sound goes. The change happens in the mixer task, between two blocks of sound; if the
// speaker cannot be started, audio_output() goes back to the external DAC.
enum { AUDIO_OUT_EXTERNAL = 0, AUDIO_OUT_SPEAKER, AUDIO_OUT_COUNT };
int  audio_output(void);
// false if refused: the external DAC cannot be chosen while a program holds GPIO1-4
bool audio_set_output(int output);
bool audio_uses_external_pins(void);                    // GPIO1-4 are the sound output's (app_periph.c)
bool audio_external_blocked_by(char *who, int size);    // a program holds GPIO1-4: its name
const char *audio_output_name(int output);

// Play a block of samples once. The samples must stay valid until the voice ends or is stopped
// (audio_stop_owner() is called for a loaded app when it ends). vol 0..255, pan 0 (left)..255 (right).
// Returns a voice handle (> 0), or 0 if all voices are busy.
int  audio_play(const void *pcm, int frames, int rate, int fmt, int vol, int pan, void *owner);
void audio_voice_set(int voice, int vol, int pan);
bool audio_playing(int voice);
void audio_stop(int voice);
void audio_stop_owner(void *owner);

// Streams for long material (music players): up to four, one per owner (a loaded program), all mixed
// together. 16-bit samples, written in pieces. Each holds about 3 s at 44.1 kHz (a 512 KB ring in PSRAM
// while it is open), so a CD drive spinning up or a slow USB stick does not interrupt the sound; what is
// queued is played at the stream's own level, so a volume change is heard at once and not 3 s later.
// Every call after open names the owner, whose stream it acts on; with no stream it does nothing.
bool audio_stream_open(int rate, int channels, void *owner);               // false: none free, no memory, no sound
int  audio_stream_write(void *owner, const int16_t *pcm, int frames, int timeout_ms);  // frames accepted
int  audio_stream_pending_ms(void *owner);                                 // not yet played
int  audio_stream_pending_frames(void *owner);                             // the same, in the stream's frames
void audio_stream_pause(void *owner, bool on);
void audio_stream_flush(void *owner);                                      // drop what is queued (a seek)
void audio_stream_level(void *owner, int vol, int pan);                    // 0..255, pan 0 (left)..255 (right)
bool audio_stream_owned_by(void *owner);
void audio_stream_close(void *owner);

void audio_chime(int which);    // system sounds; silent when they are switched off
