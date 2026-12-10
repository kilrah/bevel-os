# minimp3 (CC0)

MPEG-1/2 audio decoder (Layers I, II and III) by lieff: https://github.com/lieff/minimp3. `minimp3.h` and
`LICENSE` are the copy in the esp32_usb_cd_player project (upstream commit
48e3a085f0e1a99446b34614e1e7f17f09dc2e82, with a documentation comment and an `ist_pos` clear added there).
Public domain (CC0 1.0, see [LICENSE](LICENSE)).

One change here: with `MINIMP3_STATIC_SCRATCH` defined, `mp3dec_decode_frame()` keeps its ~17 KB scratch area
in a static variable instead of on the caller's stack, because a loaded program's threads have small stacks in
internal RAM. That makes the decoder single-threaded, which the music player (`apps/Player.c`) is.
