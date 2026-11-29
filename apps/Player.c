// Player: the music player for Bevel OS. Plays WAV and MP3 files and audio CDs (through the OS's
// USB CD driver), from a playlist, with a spectrum analyser, in a skin of its own drawn in true colour.
//
// Two threads. This one, the window's, draws and takes input. The worker (thread_start) opens the
// track, decodes it and feeds the OS's music stream, which holds about 3 s, so a CD drive spinning up,
// a slow USB stick or an open file dialog does not interrupt the sound. They talk through a small
// command queue (window -> worker) and a few counters the worker publishes.
//
// Gapless: the worker says when a track has been decoded to the end, while its last 3 s are still
// queued, and the window hands it the next track straight away. Each track's first frame number in the
// stream is recorded (a "segment"), so the window shows the track that is being heard, not the one
// being decoded.
//
// Keys: Z previous, X play, C pause, V stop, B next, Space pause, Left/Right seek 5 s, +/- volume,
// Up/Down/Enter/Delete in the playlist, L add a file, S shuffle, R repeat.
#include "bevel.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_STATIC_SCRATCH
#include "minimp3.h"
#include "app_font.h"

static const bevel_api_t *os;

#define SETTINGS_FILE "/disk/System/Player.ini"
#define PLAYLIST_FILE "/disk/System/Player.m3u"
#define MUSIC_DIR     "/disk/Music"

// ================================================================ small helpers

static void scpy(char *d, const char *s, int n)
{
    if (n <= 0) return;
    int i = 0;
    for (; s && s[i] && i < n - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static int has_ext(const char *p, const char *ext)
{
    const char *d = strrchr(p, '.');
    return d && !strcasecmp(d + 1, ext);
}

static int playable(const char *p) { return has_ext(p, "wav") || has_ext(p, "mp3"); }

static void fmt_time(char *b, int n, int secs)
{
    if (secs < 0) { scpy(b, "", n); return; }
    if (secs >= 3600) snprintf(b, n, "%d:%02d:%02d", secs / 3600, secs / 60 % 60, secs % 60);
    else snprintf(b, n, "%d:%02d", secs / 60, secs % 60);
}

static uint32_t rd32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// Append one code point to UTF-8 text (the font has Latin-1; the rest shows as '?')
static int put_utf8(char *d, int at, int n, unsigned cp)
{
    if (cp < 0x80) { if (at + 1 < n) d[at++] = (char)cp; }
    else if (cp < 0x800) { if (at + 2 < n) { d[at++] = (char)(0xC0 | cp >> 6); d[at++] = (char)(0x80 | (cp & 0x3F)); } }
    else if (at + 1 < n) d[at++] = '?';
    d[at] = 0;
    return at;
}

static void trim(char *s)
{
    int n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == '\t')) s[--n] = 0;
}

// ================================================================ file formats (both threads)

typedef struct {
    int kind;                   // F_*
    int rate, channels, kbps;
    int secs;                   // -1: not known
    char title[100];            // "Artist - Title" from the tags, or ""
    // WAV
    long data_off;
    uint32_t data_len;
    int bits, fmt, block;
    // MP3
    long first_frame, end;
    int spf;                    // samples per frame
    uint32_t vbr_frames, vbr_bytes;
    uint8_t toc[100];
    int has_toc;
} finfo_t;
enum { F_NONE = 0, F_WAV, F_MP3 };

static const char *wav_probe(FILE *f, finfo_t *fi)
{
    uint8_t h[12];
    fseek(f, 0, SEEK_SET);
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return "not a WAV file";
    int have_fmt = 0;
    for (;;) {
        uint8_t c[8];
        if (fread(c, 1, 8, f) != 8) return "the WAV file has no sound in it";
        uint32_t len = rd32le(c + 4);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t fm[40] = {0};
            if (len < 16 || fread(fm, 1, len < 40 ? len : 40, f) != (len < 40 ? len : 40)) return "the WAV file is damaged";
            if (len > 40) fseek(f, (long)(len - 40), SEEK_CUR);
            if (len & 1) fseek(f, 1, SEEK_CUR);
            fi->fmt = fm[0] | fm[1] << 8;
            fi->channels = fm[2] | fm[3] << 8;
            fi->rate = rd32le(fm + 4);
            fi->block = fm[12] | fm[13] << 8;
            fi->bits = fm[14] | fm[15] << 8;
            if (fi->fmt == 0xFFFE && len >= 26) fi->fmt = fm[24] | fm[25] << 8;   // WAVE_FORMAT_EXTENSIBLE: the sub-format
            if (fi->fmt != 1 && fi->fmt != 3) return "only uncompressed WAV files can be played";
            if (fi->fmt == 1 && fi->bits != 8 && fi->bits != 16 && fi->bits != 24 && fi->bits != 32) return "unsupported WAV sample size";
            if (fi->fmt == 3 && fi->bits != 32) return "unsupported WAV sample format";
            if (fi->channels < 1 || fi->channels > 8 || fi->rate < 4000 || fi->rate > 96000) return "unsupported WAV format";
            if (fi->block < fi->channels * fi->bits / 8) fi->block = fi->channels * fi->bits / 8;
            have_fmt = 1;
        } else if (!memcmp(c, "data", 4)) {
            if (!have_fmt) return "the WAV file is damaged";
            fi->data_off = ftell(f);
            fi->data_len = len;
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            if (size > fi->data_off && (uint32_t)(size - fi->data_off) < fi->data_len) fi->data_len = size - fi->data_off;
            fi->kind = F_WAV;
            fi->secs = fi->data_len / fi->block / fi->rate;
            fi->kbps = fi->rate * fi->channels * fi->bits / 1000;
            return NULL;
        } else {
            fseek(f, (long)(len + (len & 1)), SEEK_CUR);
        }
    }
}

// --- MP3: the frame header, read here so that probing never touches the decoder (one per program)

static const uint16_t br_v1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
static const uint16_t br_v2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
static const uint16_t sr_v1[4] = {44100, 48000, 32000, 0};

typedef struct { int v1, rate, kbps, bytes, spf, mono, side; } mhdr_t;

static int mp3_hdr(const uint8_t *b, mhdr_t *h)
{
    if (b[0] != 0xFF || (b[1] & 0xE0) != 0xE0) return 0;
    int ver = (b[1] >> 3) & 3, layer = (b[1] >> 1) & 3, bri = b[2] >> 4, sri = (b[2] >> 2) & 3;
    if (ver == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) return 0;   // Layer III, no free format
    h->v1 = ver == 3;
    h->rate = sr_v1[sri] >> (ver == 3 ? 0 : ver == 2 ? 1 : 2);
    h->kbps = h->v1 ? br_v1[bri] : br_v2[bri];
    h->spf = h->v1 ? 1152 : 576;
    h->bytes = (h->v1 ? 144000 : 72000) * h->kbps / h->rate + ((b[2] >> 1) & 1);
    h->mono = (b[3] >> 6) == 3;
    h->side = h->v1 ? (h->mono ? 17 : 32) : (h->mono ? 9 : 17);
    return 1;
}

// ID3 text frame content to UTF-8
static void id3_text(const uint8_t *p, int len, char *out, int n)
{
    out[0] = 0;
    if (len < 1) return;
    int enc = p[0], at = 0;
    p++; len--;
    if (enc == 1 || enc == 2) {                 // UTF-16 with a byte order mark, or big endian
        int be = enc == 2;
        if (len >= 2 && ((p[0] == 0xFE && p[1] == 0xFF) || (p[0] == 0xFF && p[1] == 0xFE))) { be = p[0] == 0xFE; p += 2; len -= 2; }
        for (int i = 0; i + 1 < len; i += 2) {
            unsigned c = be ? (p[i] << 8 | p[i + 1]) : (p[i] | p[i + 1] << 8);
            if (!c) break;
            at = put_utf8(out, at, n, c >= 0xD800 && c < 0xE000 ? '?' : c);
        }
    } else {
        for (int i = 0; i < len && p[i]; i++) {
            if (enc == 3) { if (at + 1 < n) { out[at++] = p[i]; out[at] = 0; } }  // UTF-8 already
            else at = put_utf8(out, at, n, p[i]);                                 // Latin-1
        }
    }
    trim(out);
}

static void join_title(char *out, int n, const char *artist, const char *title)
{
    if (title[0] && artist[0]) snprintf(out, n, "%s - %s", artist, title);
    else scpy(out, title, n);
}

// Skips an ID3v2 tag and reads its title and artist. Returns where the audio starts.
static long id3v2(FILE *f, finfo_t *fi)
{
    uint8_t h[10];
    fseek(f, 0, SEEK_SET);
    if (fread(h, 1, 10, f) != 10 || memcmp(h, "ID3", 3)) return 0;
    int ver = h[3];
    long size = (long)(h[6] & 0x7F) << 21 | (h[7] & 0x7F) << 14 | (h[8] & 0x7F) << 7 | (h[9] & 0x7F);
    long start = 10 + size + ((h[5] & 0x10) ? 10 : 0);
    long pos = 10, end = 10 + size;
    if ((h[5] & 0x40) && ver >= 3) {            // an extended header to step over
        uint8_t e[4];
        if (fread(e, 1, 4, f) != 4) return start;
        pos += ver == 4 ? ((e[0] & 0x7F) << 21 | (e[1] & 0x7F) << 14 | (e[2] & 0x7F) << 7 | (e[3] & 0x7F)) : 4 + (long)rd32be(e);
    }
    char title[96] = "", artist[96] = "";
    int hl = ver == 2 ? 6 : 10;
    while (pos + hl < end && (!title[0] || !artist[0])) {
        uint8_t fh[10];
        fseek(f, pos, SEEK_SET);
        if (fread(fh, 1, hl, f) != (size_t)hl || !fh[0]) break;
        long fl = ver == 2 ? (fh[3] << 16 | fh[4] << 8 | fh[5])
                : ver == 4 ? ((fh[4] & 0x7F) << 21 | (fh[5] & 0x7F) << 14 | (fh[6] & 0x7F) << 7 | (fh[7] & 0x7F))
                : (long)rd32be(fh + 4);
        if (fl <= 0 || pos + hl + fl > end) break;
        int is_t = ver == 2 ? !memcmp(fh, "TT2", 3) : !memcmp(fh, "TIT2", 4);
        int is_a = ver == 2 ? !memcmp(fh, "TP1", 3) : !memcmp(fh, "TPE1", 4);
        if (is_t || is_a) {
            uint8_t buf[200];
            int n = fl < (long)sizeof(buf) ? (int)fl : (int)sizeof(buf);
            if (fread(buf, 1, n, f) == (size_t)n) id3_text(buf, n, is_t ? title : artist, 96);
        }
        pos += hl + fl;
    }
    join_title(fi->title, sizeof(fi->title), artist, title);
    return start;
}

static void id3v1(FILE *f, finfo_t *fi)
{
    uint8_t t[128];
    if (fi->end < 128) return;
    fseek(f, fi->end - 128, SEEK_SET);
    if (fread(t, 1, 128, f) != 128 || memcmp(t, "TAG", 3)) return;
    fi->end -= 128;
    if (fi->title[0]) return;
    char title[64] = "", artist[64] = "";
    int a = 0, b = 0;
    for (int i = 0; i < 30 && t[3 + i]; i++) a = put_utf8(title, a, sizeof(title), t[3 + i]);
    for (int i = 0; i < 30 && t[33 + i]; i++) b = put_utf8(artist, b, sizeof(artist), t[33 + i]);
    trim(title); trim(artist);
    join_title(fi->title, sizeof(fi->title), artist, title);
}

static const char *mp3_probe(FILE *f, finfo_t *fi)
{
    fseek(f, 0, SEEK_END);
    fi->end = ftell(f);
    long start = id3v2(f, fi);
    id3v1(f, fi);
    // the first frame: a valid header followed by another one, so a stray 0xFF in junk is not taken for one
    enum { LOOK = 8192 };
    uint8_t *b = malloc(LOOK);
    if (!b) return "out of memory";
    fseek(f, start, SEEK_SET);
    int n = fread(b, 1, LOOK, f);
    mhdr_t h, h2;
    int at = -1;
    for (int i = 0; i + 4 <= n; i++) {
        if (!mp3_hdr(b + i, &h)) continue;
        if (i + h.bytes + 4 <= n && !mp3_hdr(b + i + h.bytes, &h2)) continue;
        at = i;
        break;
    }
    if (at < 0) { free(b); return "not an MP3 file"; }
    fi->kind = F_MP3;
    fi->first_frame = start + at;
    fi->rate = h.rate;
    fi->channels = h.mono ? 1 : 2;
    fi->kbps = h.kbps;
    fi->spf = h.spf;
    // a Xing/Info or VBRI header in the first frame gives a VBR file's length (and a seek table)
    const uint8_t *x = b + at + 4 + h.side;
    const uint8_t *v = b + at + 4 + 32;
    if (at + 4 + h.side + 120 <= n && (!memcmp(x, "Xing", 4) || !memcmp(x, "Info", 4))) {
        uint32_t flags = rd32be(x + 4);
        const uint8_t *p = x + 8;
        if (flags & 1) { fi->vbr_frames = rd32be(p); p += 4; }
        if (flags & 2) { fi->vbr_bytes = rd32be(p); p += 4; }
        if (flags & 4) { memcpy(fi->toc, p, 100); fi->has_toc = 1; }
        fi->first_frame += h.bytes;                 // that frame holds no sound
    } else if (at + 36 + 18 <= n && !memcmp(v, "VBRI", 4)) {
        fi->vbr_bytes = rd32be(v + 10);
        fi->vbr_frames = rd32be(v + 14);
        fi->first_frame += h.bytes;
    }
    free(b);
    long audio = fi->end - fi->first_frame;
    if (fi->vbr_frames) {
        uint64_t samples = (uint64_t)fi->vbr_frames * fi->spf;
        fi->secs = (int)(samples / fi->rate);
        if (fi->secs > 0) fi->kbps = (int)((fi->vbr_bytes ? fi->vbr_bytes : (uint32_t)audio) * 8ULL / 1000 / (samples / fi->rate ? samples / fi->rate : 1));
    } else {
        fi->secs = fi->kbps ? (int)((uint64_t)audio * 8 / 1000 / fi->kbps) : -1;
    }
    if (!fi->vbr_bytes) fi->vbr_bytes = audio;
    return NULL;
}

static const char *probe(const char *path, finfo_t *fi)
{
    memset(fi, 0, sizeof(*fi));
    fi->secs = -1;
    FILE *f = fopen(path, "rb");
    if (!f) return "the file could not be opened";
    const char *err = wav_probe(f, fi);
    if (err && !has_ext(path, "wav")) err = mp3_probe(f, fi);
    fclose(f);
    return err;
}

// ================================================================ playlist

typedef struct {
    char *path;                 // NULL: a track of the CD
    uint32_t uid;               // stays the same while items around it come and go
    uint8_t cd, scanned, bad;
    int secs;                   // -1: not known yet
    char title[100];
} item_t;

#define MAX_ITEMS 999
static item_t *items;
static int n_items, sel, top_row;
static uint32_t next_uid = 1;

static bv_cd_disc_t disc;      // the CD the CD items belong to (disc.id = 0: none)

static int find_uid(uint32_t uid)
{
    for (int i = 0; i < n_items; i++) if (items[i].uid == uid) return i;
    return -1;
}

static void default_title(item_t *it)
{
    scpy(it->title, base_name(it->path), sizeof(it->title));
    char *d = strrchr(it->title, '.');
    if (d) *d = 0;
}

static int add_file(const char *path)
{
    if (n_items >= MAX_ITEMS) return -1;
    char *p = malloc(strlen(path) + 1);
    if (!p) return -1;
    strcpy(p, path);
    item_t *it = &items[n_items];
    memset(it, 0, sizeof(*it));
    it->path = p;
    it->uid = next_uid++;
    it->secs = -1;
    default_title(it);
    return n_items++;
}

static void remove_at(int i)
{
    if (i < 0 || i >= n_items) return;
    free(items[i].path);
    memmove(&items[i], &items[i + 1], (n_items - i - 1) * sizeof(item_t));
    n_items--;
    if (sel >= n_items) sel = n_items - 1;
    if (sel < 0) sel = 0;
}

// One item a tick: its length and tags, read while nothing else is going on.
static int scan_one(void)
{
    for (int i = 0; i < n_items; i++) {
        item_t *it = &items[i];
        if (it->scanned || !it->path) continue;
        it->scanned = 1;
        finfo_t fi;
        if (probe(it->path, &fi)) { it->bad = 1; return 1; }
        it->secs = fi.secs;
        if (fi.title[0]) scpy(it->title, fi.title, sizeof(it->title));
        return 1;
    }
    return 0;
}

static int total_secs(int *unknown)
{
    int t = 0;
    *unknown = 0;
    for (int i = 0; i < n_items; i++) { if (items[i].secs >= 0) t += items[i].secs; else (*unknown)++; }
    return t;
}

// ================================================================ worker

enum { OP_PLAY = 1, OP_STOP, OP_QUIT };
typedef struct {
    int op, flush;
    uint32_t seq, uid, start_ms;
    char path[300];             // "" for a CD track
    uint32_t disc, lba, sectors;
    int preemph;
} cmd_t;

#define NCMD 8
static cmd_t cmdq[NCMD];
static volatile uint32_t cmd_wr, cmd_rd;

// published by the worker
typedef struct { uint32_t start, uid, offset_ms; int rate, channels, kbps, secs; } seg_t;
#define NSEG 16
static seg_t segs[NSEG];
static volatile uint32_t seg_n;             // segments pushed so far
static volatile uint32_t w_written;         // frames given to the stream so far
static volatile uint32_t w_done_seq, w_done_uid, w_done_n;   // a track decoded to its end
static volatile uint32_t w_err_seq, w_err_uid, w_err_n;      // a track that failed
static char w_err[96];
static volatile int w_kbps;                 // the bit rate of the last MP3 frame decoded

#define VIS_RING 262144                     // mono copy of what went into the stream (> 3 s queued + an FFT)
static int16_t *vis_ring;

static void send_cmd(const cmd_t *c)
{
    while (cmd_wr - cmd_rd >= NCMD) os->sleep_ms(5);
    cmdq[cmd_wr % NCMD] = *c;
    __sync_synchronize();
    cmd_wr++;
}

static int get_cmd(cmd_t *c)
{
    if (cmd_rd == cmd_wr) return 0;
    *c = cmdq[cmd_rd % NCMD];
    __sync_synchronize();
    cmd_rd++;
    return 1;
}

// --- what the worker plays from

#define PCM_FRAMES 9408                     // 16 CD sectors: one READ CD command
#define CD_CHUNK 16
#define MP3_BUF 16384

typedef struct {
    int kind;                   // F_WAV, F_MP3, or S_CD
    FILE *f;
    finfo_t fi;
    int rate, channels;
    // WAV
    uint32_t data_pos;
    uint8_t *raw;
    // MP3
    uint8_t *buf;
    int buf_len, buf_pos, eof;
    long file_pos;
    int16_t mpcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int mpcm_n, mpcm_pos, mch;
    // CD
    uint32_t disc, lba, sectors, sec_pos;
    int preemph, errors;
    float dx[2], dy[2];
    const char *err;
} src_t;
enum { S_CD = 10 };

static mp3dec_t mp3d;
static src_t src;

static void src_close(src_t *s)
{
    if (s->f) fclose(s->f);
    free(s->raw);
    free(s->buf);
    memset(s, 0, sizeof(*s));
}

static void mp3_seek_ms(src_t *s, uint32_t ms)
{
    finfo_t *fi = &s->fi;
    long off = 0;
    if (ms && fi->secs > 0) {
        uint32_t total = fi->secs * 1000;
        if (ms >= total) ms = total - 1;
        if (fi->has_toc) {
            // the Xing table: 100 points, each a 1/256 fraction of the file
            uint32_t pct10 = (uint32_t)((uint64_t)ms * 1000 / total);      // 0..999
            int i = pct10 / 10;
            int a = fi->toc[i], b = i < 99 ? fi->toc[i + 1] : 256;
            uint32_t x256 = a * 10 + (b - a) * (pct10 % 10);                // in 1/2560ths
            off = (long)((uint64_t)x256 * fi->vbr_bytes / 2560);
        } else {
            off = (long)((uint64_t)fi->vbr_bytes * ms / total);
        }
    }
    s->file_pos = fi->first_frame + off;
    s->buf_len = s->buf_pos = 0;
    s->eof = 0;
    s->mpcm_n = s->mpcm_pos = 0;
    mp3dec_init(&mp3d);
}

static const char *src_open(src_t *s, const cmd_t *c)
{
    memset(s, 0, sizeof(*s));
    if (!c->path[0]) {
        s->kind = S_CD;
        s->disc = c->disc; s->lba = c->lba; s->sectors = c->sectors; s->preemph = c->preemph;
        s->sec_pos = (uint32_t)((uint64_t)c->start_ms * 75 / 1000);
        s->rate = 44100; s->channels = 2;
        s->fi.secs = c->sectors / 75;
        s->fi.kbps = 1411;
        return NULL;
    }
    const char *err = probe(c->path, &s->fi);
    if (err) return err;
    s->f = fopen(c->path, "rb");
    if (!s->f) return "the file could not be opened";
    s->kind = s->fi.kind;
    s->rate = s->fi.rate;
    s->channels = s->fi.channels;
    if (s->kind == F_WAV) {
        if (!(s->raw = malloc(2048 * s->fi.block))) { src_close(s); return "out of memory"; }
        uint64_t frame = (uint64_t)c->start_ms * s->rate / 1000;
        s->data_pos = (uint32_t)(frame * s->fi.block);
        if (s->data_pos > s->fi.data_len) s->data_pos = s->fi.data_len;
        fseek(s->f, s->fi.data_off + s->data_pos, SEEK_SET);
    } else {
        if (!(s->buf = malloc(MP3_BUF))) { src_close(s); return "out of memory"; }
        mp3_seek_ms(s, c->start_ms);
    }
    return NULL;
}

// De-emphasis for CDs mastered with pre-emphasis (50/15 us): a first-order filter fitted to the analog
// curve, the one the esp32_usb_cd_player project uses (within 0.07 dB from 20 Hz to 20 kHz).
static void deemphasis(src_t *s, int16_t *p, int frames)
{
    const float b0 = 0.460405558f, b1 = -0.089248819f, a1 = -0.628843262f;
    for (int i = 0; i < frames; i++)
        for (int ch = 0; ch < 2; ch++) {
            float x = p[i * 2 + ch];
            float y = b0 * x + b1 * s->dx[ch] - a1 * s->dy[ch];
            s->dx[ch] = x; s->dy[ch] = y;
            p[i * 2 + ch] = (int16_t)(y > 32767.f ? 32767 : y < -32768.f ? -32768 : (int)y);
        }
}

// Up to max stereo frames into out. > 0 frames, 0 at the end, < 0 an error (s->err says which).
static int src_read(src_t *s, int16_t *out, int max)
{
    if (s->kind == S_CD) {
        int n = s->sectors - s->sec_pos;
        if (n <= 0) return 0;
        if (n > CD_CHUNK) n = CD_CHUNK;
        if (max < n * 588) n = max / 588;
        int r = os->cd_read(s->disc, s->lba + s->sec_pos, n, out);
        if (r == BV_CD_CHANGED) { s->err = "the disc was taken out"; return -1; }
        if (r) {
            if (++s->errors > 25) { s->err = "the disc cannot be read here"; return -1; }
            memset(out, 0, n * BV_CD_SECTOR);          // a scratch: a moment of silence, and on
        } else {
            s->errors = 0;
        }
        s->sec_pos += n;
        if (s->preemph) deemphasis(s, out, n * 588);
        return n * 588;
    }
    if (s->kind == F_WAV) {
        uint32_t left = (s->fi.data_len - s->data_pos) / s->fi.block;
        int n = left < 2048 ? (int)left : 2048;
        if (n > max) n = max;
        if (n <= 0) return 0;
        n = fread(s->raw, s->fi.block, n, s->f);
        if (n <= 0) return 0;
        s->data_pos += n * s->fi.block;
        int ch = s->fi.channels, bytes = s->fi.bits / 8;
        for (int i = 0; i < n; i++) {
            const uint8_t *fr = s->raw + i * s->fi.block;
            for (int c = 0; c < 2; c++) {
                const uint8_t *p = fr + (c < ch ? c : 0) * bytes;
                int v;
                if (s->fi.fmt == 3) {
                    union { uint32_t u; float f; } u = {rd32le(p)};
                    float x = u.f * 32768.f;
                    v = x > 32767.f ? 32767 : x < -32768.f ? -32768 : (int)x;
                } else if (bytes == 1) v = (p[0] - 128) << 8;
                else v = (int16_t)(p[bytes - 2] | p[bytes - 1] << 8);   // the top 16 bits of 16, 24 or 32
                out[i * 2 + c] = (int16_t)v;
            }
        }
        return n;
    }
    // MP3: frames from the decoder, the file read in big pieces
    int done = 0;
    while (done < max) {
        if (s->mpcm_pos < s->mpcm_n) {
            int k = s->mpcm_n - s->mpcm_pos;
            if (k > max - done) k = max - done;
            for (int i = 0; i < k; i++) {
                int j = s->mpcm_pos + i;
                out[(done + i) * 2] = s->mpcm[j * s->mch];
                out[(done + i) * 2 + 1] = s->mpcm[j * s->mch + (s->mch > 1)];
            }
            s->mpcm_pos += k;
            done += k;
            continue;
        }
        if (done >= 1152) break;                    // enough for this call
        if (s->buf_len - s->buf_pos < 4096 && !s->eof) {
            memmove(s->buf, s->buf + s->buf_pos, s->buf_len - s->buf_pos);
            s->buf_len -= s->buf_pos;
            s->buf_pos = 0;
            long want = MP3_BUF - s->buf_len;
            if (s->file_pos + want > s->fi.end) want = s->fi.end - s->file_pos;
            int got = 0;
            if (want > 0) { fseek(s->f, s->file_pos, SEEK_SET); got = fread(s->buf + s->buf_len, 1, want, s->f); }
            if (got <= 0) s->eof = 1;
            else { s->buf_len += got; s->file_pos += got; }
        }
        int avail = s->buf_len - s->buf_pos;
        if (avail <= 0) break;
        mp3dec_frame_info_t info;
        int n = mp3dec_decode_frame(&mp3d, s->buf + s->buf_pos, avail, s->mpcm, &info);
        if (!info.frame_bytes) {                    // nothing more to find in what is there
            if (s->eof) { s->buf_pos = s->buf_len; break; }
            s->buf_pos = s->buf_len;                // junk: read on
            continue;
        }
        s->buf_pos += info.frame_bytes;
        if (n > 0) {
            s->mpcm_n = n; s->mpcm_pos = 0; s->mch = info.channels;
            w_kbps = info.bitrate_kbps;
        }
    }
    return done;
}

static int stream_rate = 44100;

static int out_write(const int16_t *pcm, int n)
{
    int k = os->stream_write(pcm, n, 25);
    uint32_t w = w_written;
    for (int i = 0; i < k; i++) vis_ring[(w + i) & (VIS_RING - 1)] = (int16_t)((pcm[i * 2] + pcm[i * 2 + 1]) >> 1);
    __sync_synchronize();
    w_written = w + k;
    return k;
}

static void push_seg(uint32_t uid, uint32_t offset_ms)
{
    seg_t *g = &segs[seg_n % NSEG];
    *g = (seg_t){w_written, uid, offset_ms, src.rate, src.channels, src.fi.kbps, src.fi.secs};
    __sync_synchronize();
    seg_n++;
}

static volatile int worker_quit;

static void worker(void *arg)
{
    int16_t *pcm = malloc(PCM_FRAMES * 4);
    int pcm_n = 0, pcm_off = 0;
    uint32_t seq = 0, uid = 0, start_ms = 0;
    int wait_drain = 0;         // a track at another sample rate waits for the last one to be heard
    if (!pcm) return;
    for (;;) {
        cmd_t c;
        while (get_cmd(&c)) {
            if (c.op == OP_QUIT) { src_close(&src); free(pcm); return; }
            if (c.op == OP_STOP || (c.op == OP_PLAY && c.flush)) {
                src_close(&src);
                os->stream_flush();
                pcm_n = pcm_off = 0;
                wait_drain = 0;
            }
            if (c.op != OP_PLAY) continue;
            if (src.kind) { src_close(&src); pcm_n = pcm_off = 0; }   // not expected: an append while still decoding
            const char *err = src_open(&src, &c);
            seq = c.seq; uid = c.uid; start_ms = c.start_ms;
            if (err) {
                scpy(w_err, err, sizeof(w_err));
                w_err_seq = seq; w_err_uid = uid; __sync_synchronize(); w_err_n++;
                continue;
            }
            if (src.rate != stream_rate) wait_drain = 1;
            else push_seg(uid, start_ms);
        }
        if (wait_drain) {
            if (os->stream_queued() > 0) { os->sleep_ms(10); continue; }
            os->stream_close();
            if (os->stream_open(src.rate, 2)) {
                os->stream_open(stream_rate, 2);
                scpy(w_err, "this sample rate cannot be played", sizeof(w_err));
                src_close(&src);
                w_err_seq = seq; w_err_uid = uid; __sync_synchronize(); w_err_n++;
                wait_drain = 0;
                continue;
            }
            stream_rate = src.rate;
            wait_drain = 0;
            push_seg(uid, start_ms);
        }
        if (pcm_off < pcm_n) { pcm_off += out_write(pcm + pcm_off * 2, pcm_n - pcm_off); continue; }
        if (!src.kind) { os->sleep_ms(15); continue; }
        int n = src_read(&src, pcm, PCM_FRAMES);
        if (n > 0) { pcm_n = n; pcm_off = 0; continue; }
        if (n < 0) {
            scpy(w_err, src.err ? src.err : "the track cannot be played", sizeof(w_err));
            w_err_seq = seq; w_err_uid = uid; __sync_synchronize(); w_err_n++;
        } else {
            w_done_seq = seq; w_done_uid = uid; __sync_synchronize(); w_done_n++;
        }
        src_close(&src);
    }
}

// ================================================================ drawing (into the true-colour layer)

#define W 440
#define H 422

static uint16_t *fb;

#define C(r, g, b) BV_RGB565(r, g, b)
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static uint16_t mix(uint16_t a, uint16_t b, int t)  // t 0..256: a -> b
{
    int ar = a >> 11, ag = (a >> 5) & 63, ab = a & 31, br = b >> 11, bg = (b >> 5) & 63, bb = b & 31;
    return (uint16_t)((ar + ((br - ar) * t >> 8)) << 11 | (ag + ((bg - ag) * t >> 8)) << 5 | (ab + ((bb - ab) * t >> 8)));
}

static void fill(int x, int y, int w, int h, uint16_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++) {
        uint16_t *p = fb + (y + j) * W + x;
        for (int i = 0; i < w; i++) p[i] = c;
    }
}

static void vgrad(int x, int y, int w, int h, uint16_t top, uint16_t bot)
{
    for (int j = 0; j < h; j++) fill(x, y + j, w, 1, mix(top, bot, h > 1 ? j * 256 / (h - 1) : 0));
}

static void edge(int x, int y, int w, int h, uint16_t light, uint16_t dark)
{
    fill(x, y, w, 1, light);
    fill(x, y, 1, h, light);
    fill(x, y + h - 1, w, 1, dark);
    fill(x + w - 1, y, 1, h, dark);
}

static void pixel(int x, int y, uint16_t c) { if (x >= 0 && y >= 0 && x < W && y < H) fb[y * W + x] = c; }

// text in the UI font, clipped to [cx0, cx1). Returns the advance.
static int glyph_at(const char *s, int i, int *bytes)
{
    unsigned char c = (unsigned char)s[i];
    unsigned cp = c;
    *bytes = 1;
    if (c >= 0x80) {
        if ((c & 0xE0) == 0xC0 && s[i + 1]) { cp = (c & 0x1F) << 6 | ((unsigned char)s[i + 1] & 0x3F); *bytes = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = 256; *bytes = s[i + 1] && s[i + 2] ? 3 : 1; }
        else if ((c & 0xF8) == 0xF0) { cp = 256; *bytes = s[i + 1] && s[i + 2] && s[i + 3] ? 4 : 1; }
        else cp = 256;
    }
    int g = cp < 256 ? app_font_index[cp] : 255;
    return g == 255 ? app_font_index['?'] : g;
}

static int text_w(const char *s)
{
    int w = 0;
    for (int i = 0; s[i];) { int b; w += app_font_adv[glyph_at(s, i, &b)]; i += b; }
    return w;
}

static int text_clip(int x, int y, const char *s, uint16_t c, int cx0, int cx1)
{
    int x0 = x;
    if (cx0 < 0) cx0 = 0;
    if (cx1 > W) cx1 = W;
    for (int i = 0; s[i];) {
        int b, g = glyph_at(s, i, &b);
        int adv = app_font_adv[g];
        if (x >= cx1) break;
        if (x + adv > cx0) {
            for (int r = 0; r < APP_FONT_H; r++) {
                uint16_t bits = app_font_rows[g][r];
                if (!bits || y + r < 0 || y + r >= H) continue;
                for (int k = 0; k < 16 && bits; k++, bits <<= 1)
                    if ((bits & 0x8000) && x + k >= cx0 && x + k < cx1) fb[(y + r) * W + x + k] = c;
            }
        }
        x += adv;
        i += b;
    }
    return x - x0;
}

static int text(int x, int y, const char *s, uint16_t c) { return text_clip(x, y, s, c, 0, W); }

static int text_bold(int x, int y, const char *s, uint16_t c)
{
    text(x + 1, y, s, c);
    return text(x, y, s, c) + 1;
}

// letter-spaced capitals for the strips
static void text_spaced(int x, int y, const char *s, uint16_t c, int gap)
{
    char one[2] = {0, 0};
    for (; *s; s++) { one[0] = *s; x += text_bold(x, y, one, c) + gap; }
}

static int text_spaced_w(const char *s, int gap)
{
    int w = 0;
    char one[2] = {0, 0};
    for (; *s; s++) { one[0] = *s; w += text_w(one) + 1 + gap; }
    return w;
}

// a filled triangle: apex at (ax, ay), base from (bx0, by0) to (bx1, by1); drawn by scanlines
static void tri_right(int x, int y, int w, int h, uint16_t c)   // pointing right, box x,y,w,h
{
    for (int j = 0; j < h; j++) {
        int d = j < h / 2 ? j : h - 1 - j;
        fill(x, y + j, (d * 2 + 1) * w / h + 1, 1, c);
    }
}

static void tri_left(int x, int y, int w, int h, uint16_t c)
{
    for (int j = 0; j < h; j++) {
        int d = j < h / 2 ? j : h - 1 - j;
        int len = (d * 2 + 1) * w / h + 1;
        fill(x + w - len, y + j, len, 1, c);
    }
}

static void tri_up(int x, int y, int w, int h, uint16_t c)
{
    for (int j = 0; j < h; j++) {
        int len = (j * 2 + 1) * w / (h * 2);
        fill(x + w / 2 - len, y + j, len * 2 + (w & 1), 1, c);
    }
}

// --- palette of the skin
#define K_FACE_T   C(62, 62, 86)
#define K_FACE_B   C(34, 34, 48)
#define K_LIGHT    C(110, 110, 140)
#define K_DARK     C(12, 12, 20)
#define K_LCD      C(0, 0, 0)
#define K_LCD_GRID C(8, 18, 8)
#define K_GREEN    C(0, 232, 0)
#define K_GREEN_D  C(0, 70, 0)
#define K_GREEN_M  C(0, 150, 0)
#define K_GOLD     C(222, 202, 128)
#define K_GOLD_D   C(150, 120, 52)
#define K_BTN_T    C(214, 214, 226)
#define K_BTN_B    C(132, 132, 154)
#define K_BTN_PT   C(108, 108, 128)
#define K_BTN_PB   C(170, 170, 190)
#define K_INK      C(26, 26, 40)
#define K_SEL      C(0, 0, 176)
#define K_WHITE    C(255, 255, 255)
#define K_LABEL    C(190, 190, 214)
#define K_RED      C(200, 60, 50)

// --- layout
#define STRIP_H 14
#define LCD_X 10
#define LCD_Y 20
#define LCD_W 150
#define LCD_H 68
#define VIS_X (LCD_X + 5)
#define VIS_Y (LCD_Y + 38)
#define VIS_W 140
#define VIS_H 26
#define TTL_X 168
#define TTL_Y 20
#define TTL_W 262
#define TTL_H 20
#define INFO_Y 46
#define SLD_Y 72
#define VOL_X 168
#define VOL_W 120
#define BAL_X 296
#define BAL_W 64
#define SEEK_X 10
#define SEEK_Y 96
#define SEEK_W 420
#define SEEK_H 12
#define BTN_Y 114
#define BTN_H 26
#define MAIN_H 148
#define PLS_Y MAIN_H
#define LIST_X 8
#define LIST_Y (PLS_Y + STRIP_H + 4)
#define LIST_W 406
#define SB_X (LIST_X + LIST_W + 2)
#define SB_W 16
#define ROW_H 17
#define ROWS 13
#define LIST_H (ROWS * ROW_H)
#define BOT_Y (LIST_Y + LIST_H + 6)
#define BOT_H 22

enum { B_PREV, B_PLAY, B_PAUSE, B_STOP, B_NEXT, B_EJECT, B_SHUF, B_REP, B_VIS, B_ADD, B_DIR, B_REM, B_CLR, B_CD, B_COUNT };
typedef struct { int x, y, w, h; const char *label; } btn_t;
static const btn_t btns[B_COUNT] = {
    [B_PREV]  = {10, BTN_Y, 34, BTN_H, NULL},
    [B_PLAY]  = {46, BTN_Y, 34, BTN_H, NULL},
    [B_PAUSE] = {82, BTN_Y, 34, BTN_H, NULL},
    [B_STOP]  = {118, BTN_Y, 34, BTN_H, NULL},
    [B_NEXT]  = {154, BTN_Y, 34, BTN_H, NULL},
    [B_EJECT] = {196, BTN_Y, 32, BTN_H, NULL},
    [B_SHUF]  = {240, BTN_Y + 4, 74, 18, "SHUFFLE"},
    [B_REP]   = {318, BTN_Y + 4, 62, 18, "REPEAT"},
    [B_VIS]   = {368, SLD_Y - 3, 62, 18, NULL},
    [B_ADD]   = {8, BOT_Y, 38, BOT_H, "ADD"},
    [B_DIR]   = {48, BOT_Y, 38, BOT_H, "DIR"},
    [B_REM]   = {88, BOT_Y, 38, BOT_H, "REM"},
    [B_CLR]   = {128, BOT_Y, 38, BOT_H, "CLR"},
    [B_CD]    = {168, BOT_Y, 38, BOT_H, "CD"},
};

// --- state the drawing shows
enum { ST_STOP, ST_PLAY, ST_PAUSE };
static int state, volume = 80, balance = 0, shuffle, repeat_on = 1, vis_mode, show_remaining;
static int pressed = -1;
static uint32_t cur_uid;            // the item being heard (or the one play starts with)
static int cur_ms, cur_secs, cur_kbps, cur_rate, cur_channels;
static char message[100];
static uint32_t message_until;
static int seek_drag = -1;          // ms the seek bar is being dragged to, or -1
static int scroll_px;
static char last_dir[300] = MUSIC_DIR;

static void panel(int x, int y, int w, int h)
{
    vgrad(x, y, w, h, K_FACE_T, K_FACE_B);
    edge(x, y, w, h, K_LIGHT, K_DARK);
}

static void sunken(int x, int y, int w, int h, uint16_t bg)
{
    fill(x, y, w, h, bg);
    edge(x - 1, y - 1, w + 2, h + 2, K_DARK, K_LIGHT);
}

// the ridged title strip, text in the middle
static void strip(int y, const char *title)
{
    vgrad(0, y, W, STRIP_H, C(48, 48, 68), C(28, 28, 40));
    int tw = text_spaced_w(title, 2), tx = (W - tw) / 2;
    for (int k = 0; k < 3; k++) {
        int ry = y + 3 + k * 3;
        fill(6, ry, tx - 14, 1, C(130, 130, 160));
        fill(6, ry + 1, tx - 14, 1, C(16, 16, 24));
        fill(tx + tw + 8, ry, W - tx - tw - 14, 1, C(130, 130, 160));
        fill(tx + tw + 8, ry + 1, W - tx - tw - 14, 1, C(16, 16, 24));
    }
    text_spaced(tx, y + 1, title, K_GOLD, 2);
}

static void draw_icon(int id, int cx, int cy, uint16_t c)
{
    switch (id) {
    case B_PLAY: tri_right(cx - 4, cy - 5, 9, 11, c); break;
    case B_PAUSE: fill(cx - 5, cy - 5, 3, 11, c); fill(cx + 2, cy - 5, 3, 11, c); break;
    case B_STOP: fill(cx - 5, cy - 5, 10, 10, c); break;
    case B_PREV: fill(cx - 6, cy - 5, 2, 11, c); tri_left(cx - 4, cy - 5, 9, 11, c); break;
    case B_NEXT: tri_right(cx - 4, cy - 5, 9, 11, c); fill(cx + 5, cy - 5, 2, 11, c); break;
    case B_EJECT: tri_up(cx - 6, cy - 6, 12, 7, c); fill(cx - 6, cy + 3, 12, 2, c); break;
    }
}

static int toggled(int id)
{
    return id == B_SHUF ? shuffle : id == B_REP ? repeat_on : id == B_VIS ? vis_mode != 2 : 0;
}

static void draw_button(int id)
{
    const btn_t *b = &btns[id];
    int down = pressed == id;
    fill(b->x - 1, b->y - 1, b->w + 2, b->h + 2, C(8, 8, 12));
    vgrad(b->x, b->y, b->w, b->h, down ? K_BTN_PT : K_BTN_T, down ? K_BTN_PB : K_BTN_B);
    edge(b->x, b->y, b->w, b->h, down ? C(80, 80, 96) : C(244, 244, 252), down ? C(200, 200, 214) : C(70, 70, 90));
    int o = down ? 1 : 0;
    if (id <= B_EJECT) { draw_icon(id, b->x + b->w / 2 + o, b->y + b->h / 2 + o, K_INK); return; }
    const char *label = b->label;
    if (id == B_VIS) label = "VIS";
    int lx = b->x + o, ly = b->y + (b->h - APP_FONT_H) / 2 + o;
    if (id == B_SHUF || id == B_REP || id == B_VIS) {
        // an indicator lamp, as on a hi-fi
        int on = toggled(id);
        fill(lx + 5, b->y + b->h / 2 - 2 + o, 6, 4, on ? C(60, 255, 60) : C(30, 60, 30));
        edge(lx + 4, b->y + b->h / 2 - 3 + o, 8, 6, C(40, 40, 50), C(220, 220, 230));
        lx += 14;
        text(lx + (b->w - 14 - text_w(label)) / 2, ly, label, K_INK);
    } else {
        text_bold(lx + (b->w - text_w(label)) / 2, ly, label, K_INK);
    }
}

// --- the LCD: state, time, analyser

static const uint8_t seg7[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};   // gfedcba

static void digit(int x, int y, int d, int lit)
{
    enum { DW = 13, DH = 24, T = 3 };
    int bits = d < 0 ? 0 : d > 9 ? 0x40 : seg7[d];      // d > 9: a minus sign
    uint16_t on = K_GREEN, off = C(0, 34, 0);
    if (!lit) on = off;
    int m = DH / 2;
    fill(x + 2, y, DW - 4, T, bits & 0x01 ? on : off);                  // a
    fill(x + DW - T, y + 2, T, m - 3, bits & 0x02 ? on : off);           // b
    fill(x + DW - T, y + m + 1, T, m - 3, bits & 0x04 ? on : off);       // c
    fill(x + 2, y + DH - T, DW - 4, T, bits & 0x08 ? on : off);          // d
    fill(x, y + m + 1, T, m - 3, bits & 0x10 ? on : off);                // e
    fill(x, y + 2, T, m - 3, bits & 0x20 ? on : off);                    // f
    fill(x + 2, y + m - 1, DW - 4, T, bits & 0x40 ? on : off);           // g
}

#define NBARS 20
static float bar_h[NBARS], peak_h[NBARS];
static int peak_hold[NBARS];
static int16_t scope[VIS_W];

static void draw_lcd(void)
{
    sunken(LCD_X, LCD_Y, LCD_W, LCD_H, K_LCD);
    for (int y = LCD_Y + 1; y < LCD_Y + LCD_H; y += 2)
        for (int x = LCD_X + 1; x < LCD_X + LCD_W; x += 2) fb[y * W + x] = K_LCD_GRID;
    // state
    int sx = LCD_X + 7, sy = LCD_Y + 9;
    if (state == ST_PLAY) tri_right(sx, sy, 7, 9, K_GREEN);
    else if (state == ST_PAUSE) { fill(sx, sy, 2, 9, K_GREEN); fill(sx + 4, sy, 2, 9, K_GREEN); }
    else fill(sx, sy + 1, 7, 7, K_GREEN);
    // time: mm:ss, or -mm:ss to go
    int ms = seek_drag >= 0 ? seek_drag : cur_ms;
    int secs = ms / 1000, lit = state != ST_STOP || seek_drag >= 0;
    if (show_remaining && cur_secs > 0) secs = cur_secs - secs < 0 ? 0 : cur_secs - secs;
    if (secs > 99 * 60 + 59) secs = 99 * 60 + 59;
    int x = LCD_X + 54, y = LCD_Y + 7;
    if (show_remaining) digit(x - 18, y, 10, lit);
    digit(x, y, secs / 600, lit);
    digit(x + 16, y, secs / 60 % 10, lit);
    uint16_t col = lit ? K_GREEN : C(0, 34, 0);
    fill(x + 33, y + 6, 3, 3, col);
    fill(x + 33, y + 15, 3, 3, col);
    digit(x + 40, y, secs % 60 / 10, lit);
    digit(x + 56, y, secs % 10, lit);
    // analyser
    if (vis_mode == 0) {
        for (int b = 0; b < NBARS; b++) {
            int bx = VIS_X + b * 7, h = (int)bar_h[b];
            for (int j = 0; j < h; j++) {
                int t = j * 256 / VIS_H;                                   // green, through yellow, to red
                uint16_t c = t < 128 ? mix(C(0, 200, 0), C(230, 220, 0), t * 2) : mix(C(230, 220, 0), C(240, 40, 0), (t - 128) * 2);
                fill(bx, VIS_Y + VIS_H - 1 - j, 6, 1, c);
            }
            int p = (int)peak_h[b];
            if (p > 0) fill(bx, VIS_Y + VIS_H - 1 - p, 6, 1, C(170, 170, 190));
        }
    } else if (vis_mode == 1) {
        // scaled to its own peak (up to 32 times), so a quiet passage still shows a wave
        int peak = 1024, py = 0;
        for (int i = 0; i < VIS_W; i++) if (abs(scope[i]) > peak) peak = abs(scope[i]);
        for (int i = 0; i < VIS_W; i++) {
            int yv = VIS_Y + VIS_H / 2 - scope[i] * (VIS_H / 2 - 1) / peak;
            if (i) { int a = py < yv ? py : yv, b = py < yv ? yv : py; fill(VIS_X + i, a, 1, b - a + 1, mix(K_GREEN, C(240, 240, 0), clampi(abs(yv - VIS_Y - VIS_H / 2) * 512 / VIS_H, 0, 256))); }
            py = yv;
        }
    }
}

// --- the title scroller and the format row

static void current_title(char *out, int n)
{
    int i = find_uid(cur_uid);
    if (i < 0) { scpy(out, n_items ? "" : "Bevel Player: drop in some music (ADD, DIR or CD)", n); return; }
    char t[16];
    fmt_time(t, sizeof(t), items[i].secs >= 0 ? items[i].secs : cur_secs);
    snprintf(out, n, "%d. %s%s%s%s", i + 1, items[i].title, t[0] ? " (" : "", t, t[0] ? ")" : "");
}

static void draw_title(void)
{
    sunken(TTL_X, TTL_Y, TTL_W, TTL_H, K_LCD);
    char s[200];
    int ty = TTL_Y + (TTL_H - APP_FONT_H) / 2;
    if (message[0] && os->ticks_ms() < message_until) {
        text_clip(TTL_X + 4, ty, message, K_GREEN, TTL_X + 1, TTL_X + TTL_W - 1);
        return;
    }
    current_title(s, sizeof(s));
    int w = text_w(s);
    if (w <= TTL_W - 8) { text_clip(TTL_X + 4, ty, s, K_GREEN, TTL_X + 1, TTL_X + TTL_W - 1); scroll_px = 0; return; }
    // too long: it runs round, with a gap
    int gap = text_w("  ***  ");
    int span = w + gap, x = TTL_X + 4 - scroll_px % span;
    text_clip(x, ty, s, K_GREEN, TTL_X + 1, TTL_X + TTL_W - 1);
    text_clip(x + w, ty, "  ***  ", K_GREEN, TTL_X + 1, TTL_X + TTL_W - 1);
    text_clip(x + span, ty, s, K_GREEN, TTL_X + 1, TTL_X + TTL_W - 1);
}

static void small_lcd(int x, int y, int w, const char *s, int right)
{
    sunken(x, y, w, 16, K_LCD);
    text_clip(right ? x + w - 3 - text_w(s) : x + 3, y + 2, s, K_GREEN, x, x + w);
}

static int info_kbps(void)
{
    int ci = find_uid(cur_uid);
    int vbr = ci >= 0 && items[ci].path && has_ext(items[ci].path, "mp3") && w_kbps;   // an MP3's rate as it plays
    return vbr ? w_kbps : cur_kbps;
}

static void draw_info(void)
{
    vgrad(TTL_X - 1, INFO_Y - 2, W - TTL_X - 6, 20, mix(K_FACE_T, K_FACE_B, 60), mix(K_FACE_T, K_FACE_B, 100));
    char b[16];
    int on = state != ST_STOP, kbps = info_kbps();
    snprintf(b, sizeof(b), "%d", kbps);
    small_lcd(TTL_X, INFO_Y, 38, on ? b : "", 1);
    text(TTL_X + 42, INFO_Y + 2, "kbps", K_LABEL);
    snprintf(b, sizeof(b), "%d", (cur_rate + 500) / 1000);
    small_lcd(TTL_X + 76, INFO_Y, 26, on ? b : "", 1);
    text(TTL_X + 106, INFO_Y + 2, "kHz", K_LABEL);
    text_bold(TTL_X + 150, INFO_Y + 2, "mono", on && cur_channels == 1 ? K_GREEN : K_GREEN_D);
    text_bold(TTL_X + 190, INFO_Y + 2, "stereo", on && cur_channels == 2 ? K_GREEN : K_GREEN_D);
}

// --- sliders and the position bar

static void slider_track(int x, int w, uint16_t fill_col, int fill_to)
{
    sunken(x, SLD_Y + 3, w, 6, C(16, 16, 22));
    if (fill_to > 0) vgrad(x, SLD_Y + 3, fill_to, 6, mix(fill_col, K_WHITE, 70), fill_col);
}

static void thumb(int x, int y, int w, int h, uint16_t top, uint16_t bot)
{
    fill(x - 1, y - 1, w + 2, h + 2, C(8, 8, 12));
    vgrad(x, y, w, h, top, bot);
    edge(x, y, w, h, mix(top, K_WHITE, 140), mix(bot, C(0, 0, 0), 120));
    fill(x + w / 2 - 3, y + h / 2 - 1, 7, 1, mix(bot, C(0, 0, 0), 90));
    fill(x + w / 2 - 3, y + h / 2 + 1, 7, 1, mix(top, K_WHITE, 90));
}

static void draw_sliders(void)
{
    vgrad(VOL_X - 2, SLD_Y - 3, btns[B_VIS].x - VOL_X, 18, mix(K_FACE_T, K_FACE_B, 110), mix(K_FACE_T, K_FACE_B, 150));
    // volume: the track turns from green to red as it goes up
    int vx = VOL_X + volume * (VOL_W - 14) / 100;
    uint16_t vc = volume < 50 ? mix(C(0, 190, 0), C(220, 210, 0), volume * 512 / 100) : mix(C(220, 210, 0), C(220, 40, 0), (volume - 50) * 512 / 100);
    slider_track(VOL_X, VOL_W, vc, vx - VOL_X + 7);
    thumb(vx, SLD_Y, 14, 12, C(220, 220, 232), C(130, 130, 150));
    // balance: centred
    int bx = BAL_X + (balance + 100) * (BAL_W - 14) / 200;
    slider_track(BAL_X, BAL_W, C(0, 160, 0), 0);
    fill(BAL_X + BAL_W / 2, SLD_Y + 3, 1, 6, C(80, 80, 100));
    thumb(bx, SLD_Y, 14, 12, C(220, 220, 232), C(130, 130, 150));
    draw_button(B_VIS);
}

#define SEEK_TW 30
static int seek_thumb_x(void)       // -1: no thumb
{
    if (state == ST_STOP || cur_secs <= 0) return -1;
    int ms = seek_drag >= 0 ? seek_drag : cur_ms;
    int x = SEEK_X + (int)((int64_t)ms * (SEEK_W - SEEK_TW) / (cur_secs * 1000LL));
    return clampi(x, SEEK_X, SEEK_X + SEEK_W - SEEK_TW);
}

static void draw_seek(void)
{
    vgrad(SEEK_X - 2, SEEK_Y - 3, SEEK_W + 4, SEEK_H + 6, mix(K_FACE_T, K_FACE_B, 150), mix(K_FACE_T, K_FACE_B, 180));
    sunken(SEEK_X, SEEK_Y + 2, SEEK_W, SEEK_H - 4, C(14, 14, 20));
    int x = seek_thumb_x();
    if (x < 0) return;
    if (x > SEEK_X + 1) fill(SEEK_X + 1, SEEK_Y + 4, x - SEEK_X - 1, SEEK_H - 8, C(60, 60, 110));
    thumb(x, SEEK_Y, SEEK_TW, SEEK_H, K_GOLD, K_GOLD_D);
}

static void draw_logo(void)
{
    // a cut stone: a bevelled diamond in gold
    int cx = 408, cy = BTN_Y + BTN_H / 2, r = 11;
    for (int j = -r; j <= r; j++) {
        int half = r - abs(j);
        for (int i = -half; i <= half; i++) {
            int t = clampi(128 + (i - j) * 9, 0, 256);
            uint16_t c = abs(i) + abs(j) >= r - 1 ? K_GOLD_D : mix(C(255, 236, 160), C(150, 110, 40), t);
            if (abs(i) + abs(j) < r - 4 && abs(i) + abs(j) >= r - 5) c = mix(c, K_WHITE, 60);
            pixel(cx + i, cy + j, c);
        }
    }
}

static void draw_main(void)
{
    panel(0, 0, W, MAIN_H);
    strip(0, "BEVEL PLAYER");
    draw_lcd();
    draw_title();
    draw_info();
    draw_sliders();
    draw_seek();
    for (int i = B_PREV; i <= B_REP; i++) draw_button(i);
    draw_logo();
}

// --- the playlist

static void draw_list(void)
{
    fill(LIST_X - 1, LIST_Y - 1, LIST_W + SB_W + 4, LIST_H + 2, K_DARK);
    fill(LIST_X, LIST_Y, LIST_W, LIST_H, K_LCD);
    int playing = find_uid(cur_uid);
    for (int r = 0; r < ROWS; r++) {
        int i = top_row + r;
        if (i >= n_items) break;
        int y = LIST_Y + r * ROW_H;
        item_t *it = &items[i];
        if (i == sel) fill(LIST_X, y, LIST_W, ROW_H, K_SEL);
        uint16_t c = it->bad ? K_RED : i == playing && state != ST_STOP ? K_WHITE : K_GREEN;
        char t[16], num[8];
        fmt_time(t, sizeof(t), it->secs);
        int tw = text_w(t);
        snprintf(num, sizeof(num), "%d.", i + 1);
        int ty = y + (ROW_H - APP_FONT_H) / 2 + 1;
        int nx = LIST_X + 4;
        nx += text(nx, ty, num, c) + 4;
        text_clip(nx, ty, it->title, c, LIST_X, LIST_X + LIST_W - tw - 10);
        text(LIST_X + LIST_W - tw - 4, ty, t, c);
    }
    // scroll bar
    fill(SB_X, LIST_Y, SB_W, LIST_H, C(22, 22, 32));
    edge(SB_X, LIST_Y, SB_W, LIST_H, K_DARK, C(70, 70, 90));
    if (n_items > ROWS) {
        int th = clampi(LIST_H * ROWS / n_items, 18, LIST_H);
        int ty = LIST_Y + (LIST_H - th) * top_row / (n_items - ROWS);
        thumb(SB_X + 2, ty + 1, SB_W - 4, th - 2, C(200, 200, 214), C(120, 120, 140));
    }
}

static void draw_bottom(void)
{
    vgrad(0, BOT_Y - 3, W, H - BOT_Y + 3, K_FACE_T, K_FACE_B);
    for (int i = B_ADD; i <= B_CD; i++) draw_button(i);
    int unknown, total = total_secs(&unknown);
    int i = find_uid(cur_uid);
    char a[16], b[16], s[48];
    fmt_time(a, sizeof(a), i >= 0 ? items[i].secs : -1);
    fmt_time(b, sizeof(b), total);
    snprintf(s, sizeof(s), "%s/%s%s", a[0] ? a : "-:--", b, unknown ? "+" : "");
    small_lcd(216, BOT_Y + 3, 120, s, 0);
    snprintf(s, sizeof(s), "%d track%s", n_items, n_items == 1 ? "" : "s");
    small_lcd(342, BOT_Y + 3, 88, s, 1);
}

static void draw_playlist(void)
{
    panel(0, PLS_Y, W, H - PLS_Y);
    strip(PLS_Y, "PLAYLIST");
    draw_list();
    draw_bottom();
}

// --- redrawing only what changed
//
// The whole window is drawn once, at the start. After that each part that can change has a key: a
// hash of everything its picture depends on. Every frame the keys are worked out again, and only the
// parts whose key moved are drawn and shown (flush16_rect), so a stopped player with nothing going on
// draws nothing at all. The system shows the layer again by itself when the window moves or comes
// back from under another one. Each draw_* function paints its own background, so a part can be
// drawn alone and still look as it does in the full picture; the parts do not overlap.

enum { R_LCD, R_TITLE, R_INFO, R_SLIDERS, R_SEEK, R_BUTTONS, R_LIST, R_BOTTOM, R_COUNT };
static uint32_t region_key[R_COUNT];

static uint32_t hadd(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }     // FNV-1a, a word at a time
static uint32_t hstr(uint32_t h, const char *s) { while (s && *s) h = hadd(h, (uint8_t)*s++); return h; }

static uint32_t key_lcd(void)
{
    int ms = seek_drag >= 0 ? seek_drag : cur_ms;
    uint32_t h = hadd(hadd(2166136261u, state), ms / 1000);
    h = hadd(hadd(hadd(h, show_remaining), cur_secs), seek_drag >= 0);
    h = hadd(h, vis_mode);
    if (vis_mode == 0) for (int b = 0; b < NBARS; b++) h = hadd(hadd(h, (int)bar_h[b]), (int)peak_h[b]);
    else if (vis_mode == 1) for (int i = 0; i < VIS_W; i++) h = hadd(h, (uint16_t)scope[i]);
    return h;
}

static uint32_t key_title(void)
{
    if (message[0] && os->ticks_ms() < message_until) return hstr(1, message);
    char s[200];
    current_title(s, sizeof(s));
    uint32_t h = hstr(2, s);
    if (text_w(s) > TTL_W - 8) h = hadd(h, scroll_px % (text_w(s) + text_w("  ***  ")));   // running round
    return h;
}

static uint32_t key_list(void)
{
    uint32_t h = hadd(hadd(hadd(3, top_row), sel), n_items);
    h = hadd(hadd(h, find_uid(cur_uid)), state != ST_STOP);
    for (int r = 0; r < ROWS && top_row + r < n_items; r++) {
        const item_t *it = &items[top_row + r];
        h = hadd(hadd(hstr(h, it->title), it->secs), it->bad);
    }
    return h;
}

static uint32_t key_bottom(void)
{
    int unknown, total = total_secs(&unknown);
    int i = find_uid(cur_uid);
    uint32_t h = hadd(hadd(hadd(4, total), unknown), n_items);
    h = hadd(h, i >= 0 ? items[i].secs : -2);
    return hadd(h, pressed >= B_ADD ? pressed : -1);
}

// check_lists: the playlist may have changed (an event, a scan, a CD); the bottom row's total walks
// the whole list, so it is only worked out then.
static void keys_now(uint32_t *k, int check_lists)
{
    k[R_LCD] = key_lcd();
    k[R_TITLE] = key_title();
    k[R_INFO] = hadd(hadd(hadd(hadd(5, state != ST_STOP), info_kbps()), cur_rate), cur_channels);
    k[R_SLIDERS] = hadd(hadd(hadd(hadd(6, volume), balance), vis_mode), pressed == B_VIS);
    k[R_SEEK] = hadd(7, seek_thumb_x());
    k[R_BUTTONS] = hadd(hadd(hadd(8, pressed <= B_REP ? pressed : -1), shuffle), repeat_on);
    k[R_LIST] = key_list();
    k[R_BOTTOM] = check_lists ? key_bottom() : region_key[R_BOTTOM];
}

static void refresh(int check_lists)
{
    uint32_t k[R_COUNT];
    keys_now(k, check_lists);
    for (int r = 0; r < R_COUNT; r++) {
        if (k[r] == region_key[r]) continue;
        region_key[r] = k[r];
        switch (r) {
        case R_LCD: draw_lcd(); os->flush16_rect(LCD_X - 1, LCD_Y - 1, LCD_W + 2, LCD_H + 2); break;
        case R_TITLE: draw_title(); os->flush16_rect(TTL_X - 1, TTL_Y - 1, TTL_W + 2, TTL_H + 2); break;
        case R_INFO: draw_info(); os->flush16_rect(TTL_X - 1, INFO_Y - 2, W - TTL_X - 6, 20); break;
        case R_SLIDERS: {
            draw_sliders();
            int x0 = VOL_X - 2, x1 = btns[B_VIS].x + btns[B_VIS].w + 1;
            os->flush16_rect(x0, SLD_Y - 4, x1 - x0, 20);
            break;
        }
        case R_SEEK: draw_seek(); os->flush16_rect(SEEK_X - 2, SEEK_Y - 3, SEEK_W + 4, SEEK_H + 6); break;
        case R_BUTTONS: {
            for (int i = B_PREV; i <= B_REP; i++) draw_button(i);
            int x0 = btns[B_PREV].x - 1, x1 = btns[B_REP].x + btns[B_REP].w + 1;
            os->flush16_rect(x0, BTN_Y - 1, x1 - x0, BTN_H + 2);
            break;
        }
        case R_LIST: draw_list(); os->flush16_rect(LIST_X - 1, LIST_Y - 1, LIST_W + SB_W + 4, LIST_H + 2); break;
        case R_BOTTOM: draw_bottom(); os->flush16_rect(0, BOT_Y - 3, W, H - BOT_Y + 3); break;
        }
    }
}

// The whole window, and the keys it was drawn with.
static void draw_all(void)
{
    draw_main();
    draw_playlist();
    os->flush16();
    keys_now(region_key, 1);
}

// ================================================================ analyser

#define FFT_N 512
static float fre[FFT_N], fim[FFT_N], twc[FFT_N / 2], tws[FFT_N / 2], hann[FFT_N];
static uint16_t bitrev[FFT_N];
static uint16_t band_lo[NBARS + 1];

static void fft_init(void)
{
    // cos and sin of 2 pi k / N by rotation, so no maths library is needed
    float c = 0.99992470183914f, s = 0.01227153828572f, cr = 1, ci = 0;
    for (int k = 0; k < FFT_N / 2; k++) {
        twc[k] = cr; tws[k] = ci;
        float nr = cr * c - ci * s, ni = cr * s + ci * c;
        cr = nr; ci = ni;
    }
    for (int n = 0; n < FFT_N; n++) hann[n] = 0.5f - 0.5f * (n < FFT_N / 2 ? twc[n] : -twc[n - FFT_N / 2]);
    for (int i = 0; i < FFT_N; i++) {
        int r = 0;
        for (int b = 0; b < 9; b++) if (i & (1 << b)) r |= 1 << (8 - b);
        bitrev[i] = r;
    }
    // bands spaced evenly in pitch, from about 80 Hz up
    float e = 1.0f;
    for (int b = 0; b <= NBARS; b++) {
        int v = (int)e;
        band_lo[b] = b && v <= band_lo[b - 1] ? band_lo[b - 1] + 1 : v;
        e *= 1.3192f;                                       // 255 ^ (1/20)
    }
    band_lo[NBARS] = FFT_N / 2;
}

static void fft(void)
{
    for (int i = 0; i < FFT_N; i++) {
        int j = bitrev[i];
        if (j > i) { float t = fre[i]; fre[i] = fre[j]; fre[j] = t; t = fim[i]; fim[i] = fim[j]; fim[j] = t; }
    }
    for (int len = 2; len <= FFT_N; len <<= 1) {
        int half = len / 2, step = FFT_N / len;
        for (int i = 0; i < FFT_N; i += len)
            for (int k = 0; k < half; k++) {
                float wr = twc[k * step], wi = -tws[k * step];
                int a = i + k, b = a + half;
                float tr = fre[b] * wr - fim[b] * wi, ti = fre[b] * wi + fim[b] * wr;
                fre[b] = fre[a] - tr; fim[b] = fim[a] - ti;
                fre[a] += tr; fim[a] += ti;
            }
    }
}

static float flog2(float x)
{
    union { float f; uint32_t i; } u = {x};
    float e = (float)((int)((u.i >> 23) & 255) - 128);
    u.i = (u.i & 0x007FFFFF) | 0x3F800000;
    return e + (-0.34484843f * u.f + 2.02466578f) * u.f - 0.67487759f;
}

// heard: the stream frame being heard now
static void analyse(uint32_t heard, int live)
{
    if (live) {
        for (int n = 0; n < FFT_N; n++) {
            float v = vis_ring[(heard - FFT_N + n) & (VIS_RING - 1)] * (1.0f / 32768.f);
            fre[n] = v * hann[n];
            fim[n] = 0;
        }
        for (int i = 0; i < VIS_W; i++) scope[i] = vis_ring[(heard - VIS_W * 2 + i * 2) & (VIS_RING - 1)];
        fft();
    } else {
        memset(scope, 0, sizeof(scope));
    }
    for (int b = 0; b < NBARS; b++) {
        float h = 0;
        if (live) {
            float p = 0;
            for (int k = band_lo[b]; k < band_lo[b + 1]; k++) {
                float q = fre[k] * fre[k] + fim[k] * fim[k];
                if (q > p) p = q;
            }
            float db = 3.0103f * flog2(p / 16384.f + 1e-10f) + b * 0.6f;   // 0 dB: a full-scale sine
            h = (db + 64.f) * VIS_H / 60.f;
            if (h < 0) h = 0;
            if (h > VIS_H - 1) h = VIS_H - 1;
        }
        if (h >= bar_h[b]) bar_h[b] = h;
        else bar_h[b] = bar_h[b] - 1.6f > h ? bar_h[b] - 1.6f : h;
        if (bar_h[b] >= peak_h[b]) { peak_h[b] = bar_h[b]; peak_hold[b] = 18; }
        else if (peak_hold[b] > 0) peak_hold[b]--;
        else if (peak_h[b] > 0) peak_h[b] -= 0.6f;
    }
}

// ================================================================ playing

static uint32_t play_seq;           // the last PLAY sent
static uint32_t seen_done, seen_err;
static int ending;                  // the last track was decoded: stop when it has been heard
static int fails;                   // tracks that failed in a row (to stop going round a list of bad files)
static uint32_t last_seg;
static uint32_t seg_min;            // segments before this one were flushed: only newer ones count

static void say(const char *m)
{
    scpy(message, m, sizeof(message));
    message_until = os->ticks_ms() + 2500;
}

static int send_play(int i, uint32_t ms, int flush)
{
    if (i < 0 || i >= n_items) return 0;
    item_t *it = &items[i];
    cmd_t c = {.op = OP_PLAY, .flush = flush, .seq = ++play_seq, .uid = it->uid, .start_ms = ms};
    if (it->path) scpy(c.path, it->path, sizeof(c.path));
    else {
        const bv_cd_track_t *t = &disc.track[it->cd];
        c.disc = disc.id; c.lba = t->lba; c.sectors = t->sectors; c.preemph = t->preemphasis;
    }
    send_cmd(&c);
    ending = 0;
    return 1;
}

static void play_at(int i, uint32_t ms)
{
    uint32_t floor = seg_n + 1;         // read before the worker can push the new one
    if (!send_play(i, ms, 1)) return;
    seg_min = floor;
    cur_uid = items[i].uid;
    cur_ms = ms;
    state = ST_PLAY;
    os->stream_pause(0);
}

static void stop(void)
{
    seg_min = seg_n + 1;
    cmd_t c = {.op = OP_STOP};
    send_cmd(&c);
    state = ST_STOP;
    ending = 0;
    os->stream_pause(0);
    cur_ms = 0;
}

static int pick_next(int from, int dir)
{
    if (!n_items) return -1;
    if (shuffle && n_items > 1) {
        int r;
        do r = os->random() % n_items; while (r == from);
        return r;
    }
    int i = from + dir;
    if (i >= n_items) return repeat_on ? 0 : -1;
    if (i < 0) return repeat_on ? n_items - 1 : 0;
    return i;
}

static void next_track(int dir)
{
    int i = find_uid(cur_uid);
    if (i < 0) i = sel - (dir > 0 ? 1 : 0);
    int n = pick_next(i, dir);
    if (n < 0) return;
    if (state == ST_STOP) { cur_uid = items[n].uid; sel = n; return; }
    play_at(n, 0);
}

static void prev_track(void)
{
    if (state != ST_STOP && cur_ms > 3000) { play_at(find_uid(cur_uid), 0); return; }   // back to the start first
    next_track(-1);
}

static void do_play(void)
{
    if (state == ST_PAUSE) { state = ST_PLAY; os->stream_pause(0); return; }
    int i = state == ST_STOP && sel >= 0 && sel < n_items ? sel : find_uid(cur_uid);
    if (i < 0) i = sel;
    fails = 0;
    play_at(i, 0);
}

static void do_pause(void)
{
    if (state == ST_PLAY) { state = ST_PAUSE; os->stream_pause(1); }
    else if (state == ST_PAUSE) { state = ST_PLAY; os->stream_pause(0); }
}

static void set_level(void) { os->stream_level(volume * 255 / 100, (balance + 100) * 255 / 200); }

// What the worker did since the last look, and what is being heard.
static int track_playback(void)
{
    int changed = 0;
    if (w_done_n != seen_done) {
        seen_done = w_done_n;
        if (w_done_seq == play_seq && state != ST_STOP) {
            fails = 0;
            int i = find_uid(w_done_uid);
            int n = i < 0 ? -1 : pick_next(i, 1);       // (a track taken off the list ends the playing)
            if (n >= 0) send_play(n, 0, 0);             // straight on: no gap
            else ending = 1;
        }
    }
    if (w_err_n != seen_err) {
        seen_err = w_err_n;
        if (w_err_seq == play_seq && state != ST_STOP) {
            int i = find_uid(w_err_uid);
            char m[140];
            snprintf(m, sizeof(m), "%s: %s", i >= 0 ? items[i].title : "track", w_err);
            say(m);
            if (i >= 0) items[i].bad = 1;
            changed = 1;
            if (++fails >= n_items) { stop(); fails = 0; }
            else {
                int n = i < 0 ? -1 : pick_next(i, 1);
                if (n >= 0) send_play(n, 0, 0); else ending = 1;
            }
        }
    }
    if (state == ST_STOP) { analyse(0, 0); return changed; }
    // the segment being heard
    uint32_t written = w_written;
    int queued = os->stream_queued();
    uint32_t heard = written - (uint32_t)(queued > 0 ? queued : 0);
    uint32_t n = seg_n;
    for (uint32_t k = n; k >= seg_min && k > 0 && n - k < NSEG; k--) {
        const seg_t *g = &segs[(k - 1) % NSEG];
        if ((int32_t)(heard - g->start) < 0) continue;
        if (k != last_seg) { last_seg = k; changed = 1; }
        if (g->uid != cur_uid) { cur_uid = g->uid; changed = 1; }
        cur_ms = g->offset_ms + (int)((uint64_t)(heard - g->start) * 1000 / (g->rate ? g->rate : 44100));
        cur_secs = g->secs; cur_kbps = g->kbps; cur_rate = g->rate; cur_channels = g->channels;
        break;
    }
    if (ending && queued <= 0) { state = ST_STOP; ending = 0; cur_ms = 0; changed = 1; }
    analyse(heard, state == ST_PLAY);
    return changed;
}

// ================================================================ CDs

static bv_cd_disc_t probe_disc;
static uint32_t cd_poll_at;

static void drop_cd_items(void)
{
    int cur = find_uid(cur_uid);
    if (cur >= 0 && !items[cur].path && state != ST_STOP) stop();
    for (int i = n_items - 1; i >= 0; i--) if (!items[i].path) remove_at(i);
}

// Puts the disc's audio tracks in the playlist. Returns how many.
static int load_cd(int quiet)
{
    int st = os->cd_disc(&probe_disc);
    if (st == BV_CD_NO_DRIVE) { if (!quiet) say("No CD drive is connected."); return 0; }
    if (st != BV_CD_READY) { if (!quiet) say("There is no disc in the CD drive."); return 0; }
    drop_cd_items();
    disc = probe_disc;
    char album_artist[96], title[96], artist[96];
    os->cd_text(disc.id, 0, BV_CD_PERFORMER, album_artist, sizeof(album_artist));
    int added = 0;
    for (int k = 0; k < disc.tracks && n_items < MAX_ITEMS; k++) {
        const bv_cd_track_t *t = &disc.track[k];
        if (!t->audio) continue;
        item_t *it = &items[n_items++];
        memset(it, 0, sizeof(*it));
        it->uid = next_uid++;
        it->cd = k;
        it->scanned = 1;
        it->secs = t->sectors / 75;
        os->cd_text(disc.id, t->number, BV_CD_TITLE, title, sizeof(title));
        if (!os->cd_text(disc.id, t->number, BV_CD_PERFORMER, artist, sizeof(artist))) scpy(artist, album_artist, sizeof(artist));
        if (title[0]) join_title(it->title, sizeof(it->title), artist, title);
        else snprintf(it->title, sizeof(it->title), "Audio CD - Track %02d", t->number);
        added++;
    }
    if (!added && !quiet) say("This disc has no audio tracks.");
    return added;
}

// A disc going in or out is noticed here, every two seconds. disc.id is the disc the playlist's CD
// tracks are from (0: none); seen_disc the one in the drive.
static uint32_t seen_disc;

static int watch_cd(void)
{
    uint32_t now = os->ticks_ms();
    if ((int32_t)(now - cd_poll_at) < 0) return 0;
    cd_poll_at = now + 2000;
    int st = os->cd_disc(&probe_disc);
    uint32_t id = st == BV_CD_READY ? probe_disc.id : 0;
    if (id == seen_disc) return 0;
    seen_disc = id;
    if (disc.id && disc.id != id) { drop_cd_items(); disc.id = 0; }    // its tracks went with it
    int audio = 0;
    for (int k = 0; id && k < probe_disc.tracks; k++) audio += probe_disc.track[k].audio;
    if (audio && !n_items) { load_cd(1); sel = 0; cur_uid = n_items ? items[0].uid : 0; say("Audio CD: press play."); }
    else if (audio && disc.id != id) say("An audio CD is in: press CD to add it.");
    return 1;
}

// ================================================================ files

static void add_and_maybe_play(const char *path, int play)
{
    int i = add_file(path);
    if (i < 0) { say("The playlist is full."); return; }
    if (play) { sel = i; fails = 0; play_at(i, 0); }
}

static void remember_dir(const char *path)
{
    scpy(last_dir, path, sizeof(last_dir));
    char *s = strrchr(last_dir, '/');
    if (s && s > last_dir) *s = 0;
}

static void ask_add_file(void)
{
    char path[300];
    snprintf(path, sizeof(path), "%s/", last_dir);
    if (!os->file_dialog(0, "Add to playlist", path, sizeof(path))) return;
    remember_dir(path);
    if (!playable(path)) { say("Only WAV and MP3 files can be played."); return; }
    add_and_maybe_play(path, state == ST_STOP && !n_items);
}

// Every WAV and MP3 file in the folder of the file chosen.
static void ask_add_dir(void)
{
    char path[300];
    snprintf(path, sizeof(path), "%s/", last_dir);
    if (!os->file_dialog(0, "Add folder: choose any file in it", path, sizeof(path))) return;
    remember_dir(path);
    enum { LIST = 32768 };
    char *buf = malloc(LIST);
    if (!buf) return;
    int n = os->dir_list(last_dir, buf, LIST), added = 0, first = n_items;
    for (char *p = buf; n > 0 && *p;) {
        char *e = strchr(p, '\n');
        if (!e) break;
        *e = 0;
        if (e > p && e[-1] != '/' && playable(p)) {
            char full[300];
            snprintf(full, sizeof(full), "%s/%s", last_dir, p);
            if (add_file(full) >= 0) added++;
        }
        p = e + 1;
    }
    free(buf);
    char m[64];
    snprintf(m, sizeof(m), added ? "%d tracks added." : "No WAV or MP3 files in that folder.", added);
    say(m);
    if (added && state == ST_STOP && first == 0) { sel = 0; play_at(0, 0); }
}

// --- settings and the playlist, kept between runs

static void save_state(void)
{
    char s[256];
    int saved_sel = 0;                  // where the selection is among the items saved (CD tracks are not)
    for (int i = 0; i < sel && i < n_items; i++) saved_sel += items[i].path != NULL;
    int n = snprintf(s, sizeof(s), "volume=%d\nbalance=%d\nshuffle=%d\nrepeat=%d\nvis=%d\nremaining=%d\nselected=%d\nfolder=%s\n",
                     volume, balance, shuffle, repeat_on, vis_mode, show_remaining, saved_sel, last_dir);
    FILE *f = fopen(SETTINGS_FILE, "wb");
    if (f) { fwrite(s, 1, n, f); fclose(f); }
    f = fopen(PLAYLIST_FILE, "wb");
    if (f) {
        fwrite("#EXTM3U\n", 1, 8, f);
        for (int i = 0; i < n_items; i++) {
            if (!items[i].path) continue;           // a CD's tracks are not kept: the disc may not be there
            fwrite(items[i].path, 1, strlen(items[i].path), f);
            fwrite("\n", 1, 1, f);
        }
        fclose(f);
    }
}

static char *read_all(const char *path, int max)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *b = malloc(max + 1);
    int n = b ? (int)fread(b, 1, max, f) : 0;
    fclose(f);
    if (b) b[n] = 0;
    return b;
}

static void load_state(void)
{
    char *s = read_all(SETTINGS_FILE, 2048);
    int want_sel = 0;
    if (s) {
        for (char *p = s; *p;) {
            char *e = strchr(p, '\n');
            if (e) *e = 0;
            trim(p);
            char *eq = strchr(p, '=');
            if (eq) {
                *eq = 0;
                const char *v = eq + 1;
                if (!strcmp(p, "volume")) volume = clampi(atoi(v), 0, 100);
                else if (!strcmp(p, "balance")) balance = clampi(atoi(v), -100, 100);
                else if (!strcmp(p, "shuffle")) shuffle = atoi(v) != 0;
                else if (!strcmp(p, "repeat")) repeat_on = atoi(v) != 0;
                else if (!strcmp(p, "vis")) vis_mode = clampi(atoi(v), 0, 2);
                else if (!strcmp(p, "remaining")) show_remaining = atoi(v) != 0;
                else if (!strcmp(p, "selected")) want_sel = atoi(v);
                else if (!strcmp(p, "folder") && v[0] == '/') scpy(last_dir, v, sizeof(last_dir));
            }
            if (!e) break;
            p = e + 1;
        }
        free(s);
    }
    s = read_all(PLAYLIST_FILE, 256 * 1024);
    if (s) {
        for (char *p = s; *p;) {
            char *e = strchr(p, '\n');
            if (e) *e = 0;
            trim(p);
            if (p[0] == '/' && playable(p)) add_file(p);
            if (!e) break;
            p = e + 1;
        }
        free(s);
    }
    sel = clampi(want_sel, 0, n_items ? n_items - 1 : 0);
    if (n_items) cur_uid = items[sel].uid;
}

// ================================================================ input

enum { CAP_NONE, CAP_BTN, CAP_VOL, CAP_BAL, CAP_SEEK, CAP_LIST, CAP_SB };
static int cap, cap_btn, cap_y0, cap_top0, cap_dragged;

static int in(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && y >= ry && x < rx + rw && y < ry + rh; }

static void scroll_to(int t)
{
    top_row = clampi(t, 0, n_items > ROWS ? n_items - ROWS : 0);
}

static void keep_visible(int i)
{
    if (i < top_row) scroll_to(i);
    else if (i >= top_row + ROWS) scroll_to(i - ROWS + 1);
}

static void set_volume(int v)
{
    volume = clampi(v, 0, 100);
    set_level();
    char m[32];
    snprintf(m, sizeof(m), "Volume: %d%%", volume);
    say(m);
}

static void set_balance(int b)
{
    balance = clampi(b, -100, 100);
    if (abs(balance) < 8) balance = 0;          // it snaps to the middle
    set_level();
    char m[32];
    if (!balance) snprintf(m, sizeof(m), "Balance: centre");
    else snprintf(m, sizeof(m), "Balance: %d%% %s", abs(balance), balance < 0 ? "left" : "right");
    say(m);
}

static int seek_ms_at(int x)
{
    int span = SEEK_W - 30;
    return (int)((int64_t)clampi(x - SEEK_X - 15, 0, span) * cur_secs * 1000 / span);
}

static void seek_by(int delta_ms)
{
    if (state == ST_STOP || cur_secs <= 0) return;
    int ms = clampi(cur_ms + delta_ms, 0, cur_secs * 1000 - 500);
    int i = find_uid(cur_uid);
    if (i >= 0) { int was = state; play_at(i, ms); if (was == ST_PAUSE) { state = ST_PAUSE; os->stream_pause(1); } }
}

static void next_vis(void)
{
    vis_mode = (vis_mode + 1) % 3;
    say(vis_mode == 0 ? "Visualisation: spectrum" : vis_mode == 1 ? "Visualisation: oscilloscope" : "Visualisation: off");
}

static void button_action(int id)
{
    switch (id) {
    case B_PREV: prev_track(); break;
    case B_PLAY: do_play(); break;
    case B_PAUSE: do_pause(); break;
    case B_STOP: stop(); break;
    case B_NEXT: next_track(1); break;
    case B_EJECT: {
        int st = os->cd_disc(&probe_disc);
        if (st == BV_CD_NO_DRIVE) { ask_add_file(); break; }      // no drive: the button opens a file, as it used to
        int cur = find_uid(cur_uid);
        if (cur >= 0 && !items[cur].path && state != ST_STOP) stop();
        os->cd_eject();
        say("CD tray opened.");
        break;
    }
    case B_SHUF: shuffle = !shuffle; say(shuffle ? "Shuffle: on" : "Shuffle: off"); break;
    case B_REP: repeat_on = !repeat_on; say(repeat_on ? "Repeat: on" : "Repeat: off"); break;
    case B_VIS: next_vis(); break;
    case B_ADD: ask_add_file(); break;
    case B_DIR: ask_add_dir(); break;
    case B_REM: {
        if (!n_items) break;
        int cur = find_uid(cur_uid);
        if (sel == cur && state != ST_STOP) stop();
        remove_at(sel);
        scroll_to(top_row);
        break;
    }
    case B_CLR:
        stop();
        while (n_items) remove_at(n_items - 1);
        sel = top_row = 0;
        cur_uid = 0;
        break;
    case B_CD: {
        int first = n_items;
        int added = load_cd(0);
        if (added) {
            char m[48];
            snprintf(m, sizeof(m), "Audio CD: %d track%s.", added, added == 1 ? "" : "s");
            say(m);
            if (state == ST_STOP) { sel = first < n_items ? first : 0; keep_visible(sel); play_at(sel, 0); }
        }
        break;
    }
    }
}

static int button_at(int x, int y)
{
    for (int i = 0; i < B_COUNT; i++) if (in(x, y, btns[i].x, btns[i].y, btns[i].w, btns[i].h)) return i;
    return -1;
}

static void mouse_down(const bv_event_t *e)
{
    int x = e->x, y = e->y;
    cap_dragged = 0;
    int b = button_at(x, y);
    if (b >= 0) { cap = CAP_BTN; cap_btn = b; pressed = b; return; }
    if (in(x, y, VOL_X - 4, SLD_Y - 3, VOL_W + 8, 18)) { cap = CAP_VOL; set_volume((x - VOL_X - 7) * 100 / (VOL_W - 14)); return; }
    if (in(x, y, BAL_X - 4, SLD_Y - 3, BAL_W + 8, 18)) { cap = CAP_BAL; set_balance((x - BAL_X - 7) * 200 / (BAL_W - 14) - 100); return; }
    if (in(x, y, SEEK_X, SEEK_Y - 3, SEEK_W, SEEK_H + 6) && state != ST_STOP && cur_secs > 0) { cap = CAP_SEEK; seek_drag = seek_ms_at(x); return; }
    if (in(x, y, LCD_X, LCD_Y, LCD_W, VIS_Y - LCD_Y)) { show_remaining = !show_remaining; return; }
    if (in(x, y, VIS_X, VIS_Y, VIS_W, VIS_H)) { next_vis(); return; }
    if (in(x, y, SB_X, LIST_Y, SB_W, LIST_H) && n_items > ROWS) {
        int th = clampi(LIST_H * ROWS / n_items, 18, LIST_H);
        int ty = LIST_Y + (LIST_H - th) * top_row / (n_items - ROWS);
        if (y < ty) scroll_to(top_row - ROWS);
        else if (y >= ty + th) scroll_to(top_row + ROWS);
        else { cap = CAP_SB; cap_y0 = y; cap_top0 = top_row; }
        return;
    }
    if (in(x, y, LIST_X, LIST_Y, LIST_W, LIST_H)) {
        int r = top_row + (y - LIST_Y) / ROW_H;
        cap = CAP_LIST; cap_y0 = y; cap_top0 = top_row;
        if (r < n_items) {
            sel = r;
            if (e->repeat >= 2) { fails = 0; play_at(r, 0); }
        }
    }
}

static void mouse_move(const bv_event_t *e)
{
    int x = e->x, y = e->y;
    switch (cap) {
    case CAP_BTN: pressed = in(x, y, btns[cap_btn].x, btns[cap_btn].y, btns[cap_btn].w, btns[cap_btn].h) ? cap_btn : -1; break;
    case CAP_VOL: set_volume((x - VOL_X - 7) * 100 / (VOL_W - 14)); break;
    case CAP_BAL: set_balance((x - BAL_X - 7) * 200 / (BAL_W - 14) - 100); break;
    case CAP_SEEK: {
        seek_drag = seek_ms_at(x);
        char m[48], a[16], b[16];
        fmt_time(a, sizeof(a), seek_drag / 1000);
        fmt_time(b, sizeof(b), cur_secs);
        snprintf(m, sizeof(m), "Seek to: %s/%s", a, b);
        say(m);
        break;
    }
    case CAP_SB: {
        int th = clampi(LIST_H * ROWS / n_items, 18, LIST_H);
        if (LIST_H > th) scroll_to(cap_top0 + (y - cap_y0) * (n_items - ROWS) / (LIST_H - th));
        break;
    }
    case CAP_LIST:
        // a drag scrolls the list, the way a finger expects
        if (abs(y - cap_y0) > 6) cap_dragged = 1;
        if (cap_dragged) scroll_to(cap_top0 - (y - cap_y0) / ROW_H);
        break;
    }
}

static void mouse_up(const bv_event_t *e)
{
    if (cap == CAP_BTN) {
        int over = pressed == cap_btn;
        pressed = -1;
        if (over) button_action(cap_btn);
    } else if (cap == CAP_SEEK && seek_drag >= 0) {
        int ms = seek_drag;
        seek_drag = -1;
        message_until = 0;
        seek_by(ms - cur_ms);
    }
    cap = CAP_NONE;
}

static int key_down(const bv_event_t *e)
{
    switch (e->key) {
    case BV_K_Z: prev_track(); break;
    case BV_K_X: if (state == ST_PLAY) play_at(find_uid(cur_uid), 0); else do_play(); break;
    case BV_K_C: case BV_K_SPACE: if (state == ST_STOP) do_play(); else do_pause(); break;
    case BV_K_V: stop(); break;
    case BV_K_B: next_track(1); break;
    case BV_K_L: ask_add_file(); break;
    case BV_K_S: button_action(B_SHUF); break;
    case BV_K_R: button_action(B_REP); break;
    case BV_K_LEFT: seek_by(-5000); break;
    case BV_K_RIGHT: seek_by(5000); break;
    case BV_K_UP: if (sel > 0) sel--; keep_visible(sel); break;
    case BV_K_DOWN: if (sel < n_items - 1) sel++; keep_visible(sel); break;
    case BV_K_PGUP: sel = clampi(sel - ROWS, 0, n_items - 1); keep_visible(sel); break;
    case BV_K_PGDN: sel = clampi(sel + ROWS, 0, n_items - 1); keep_visible(sel); break;
    case BV_K_HOME: sel = 0; keep_visible(sel); break;
    case BV_K_END: sel = n_items ? n_items - 1 : 0; keep_visible(sel); break;
    case BV_K_ENTER: if (n_items) { fails = 0; play_at(sel, 0); } break;
    case BV_K_DELETE: button_action(B_REM); break;
    case BV_K_EQUAL: case BV_K_KP_PLUS: set_volume(volume + 5); break;
    case BV_K_MINUS: case BV_K_KP_MINUS: set_volume(volume - 5); break;
    default: return 0;
    }
    return 1;
}

// ================================================================ main

static void open_arg(const char *arg, int play)
{
    if (!arg || !arg[0] || has_ext(arg, "elf")) return;         // started from the menu: its own path
    if (!strcmp(arg, "cd:")) { int first = n_items; if (load_cd(0) && play) { sel = first; play_at(first, 0); } return; }
    if (!playable(arg)) { say("Only WAV and MP3 files can be played."); return; }
    remember_dir(arg);
    // a file already in the list is played from there rather than added twice
    for (int i = 0; i < n_items; i++)
        if (items[i].path && !strcmp(items[i].path, arg)) { sel = i; keep_visible(i); if (play) { fails = 0; play_at(i, 0); } return; }
    add_and_maybe_play(arg, play);
    keep_visible(sel);
}

static void set_window_title(void)
{
    static uint32_t shown = ~0u;
    static int shown_state = -1;
    if (shown == cur_uid && shown_state == (state != ST_STOP)) return;
    shown = cur_uid;
    shown_state = state != ST_STOP;
    int i = find_uid(cur_uid);
    char t[140];
    if (i >= 0 && state != ST_STOP) snprintf(t, sizeof(t), "%s - Player", items[i].title);
    else scpy(t, "Player", sizeof(t));
    os->win_title(t);
}

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->version < 4) { os->msgbox("Player", "This player needs a newer version of Bevel OS.", BV_MB_OK); return 0; }
    if (os->stream_open(44100, 2)) {
        os->msgbox("Player", "The sound output cannot be used: this computer has none, or four programs are playing already.", BV_MB_OK);
        return 0;
    }
    os->single_instance();
    items = calloc(MAX_ITEMS, sizeof(item_t));
    vis_ring = calloc(VIS_RING, sizeof(int16_t));
    if (!items || !vis_ring || os->win_open("Player", W, H)) { os->stream_close(); return 0; }
    int cw, ch;
    fb = os->canvas16(&cw, &ch);
    if (!fb || cw != W || ch != H) {
        os->msgbox("Player", "The player needs a true-colour screen.", BV_MB_OK);
        os->stream_close();
        return 0;
    }
    fft_init();
    load_state();
    set_level();
    cd_poll_at = os->ticks_ms() + 300;
    open_arg(arg, 1);
    keep_visible(sel);
    if (os->thread_start(worker, NULL, 12288)) {
        os->msgbox("Player", "The player could not start its sound thread.", BV_MB_OK);
        os->stream_close();
        return 0;
    }
    draw_all();

    uint32_t last_frame = 0, last_scroll = 0;
    for (;;) {
        bv_event_t e;
        int got = os->event(&e, 20), list_dirty = 0, all = 0;
        while (got) {
            if (e.type == BV_CLOSE) goto out;
            if (e.type == BV_MOUSE_DOWN && (e.button & 1)) mouse_down(&e);
            else if (e.type == BV_MOUSE_MOVE && cap) mouse_move(&e);
            else if (e.type == BV_MOUSE_UP) mouse_up(&e);
            else if (e.type == BV_KEY_DOWN) key_down(&e);
            else if (e.type == BV_WHEEL) {
                int steps = BV_WHEEL_STEPS(&e);
                if (in(e.x, e.y, LIST_X, LIST_Y, LIST_W + SB_W + 2, LIST_H)) scroll_to(top_row - steps * 3);
                else set_volume(volume + steps * 5);
            } else if (e.type == BV_OPEN) {
                char p[300];
                int first = 1;
                while (os->open_next(p, sizeof(p))) { open_arg(p, first); first = 0; }
            }
            all = 1;
            got = os->event(&e, 0);
        }
        if (track_playback()) all = 1;
        if (watch_cd()) list_dirty = 1;
        if (!all && scan_one()) list_dirty = 1;
        uint32_t now = os->ticks_ms();
        if (now - last_scroll >= 60) { scroll_px += 2; last_scroll = now; }
        // at most 30 times a second, or at once after input; only the parts that changed are drawn
        if (all || list_dirty || now - last_frame >= 33) {
            last_frame = now;
            refresh(all || list_dirty);
        }
        set_window_title();
    }
out:
    save_state();
    cmd_t q = {.op = OP_QUIT};
    send_cmd(&q);
    for (int i = 0; i < 300 && os->thread_running(); i++) os->sleep_ms(10);
    os->stream_close();
    return 0;
}
