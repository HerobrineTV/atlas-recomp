/* smo_uisound.c - PC port: the game's own menu sounds for the runtime's menus (the F1 menu, the key overview).
 *
 * The sounds are the game's, read at run time from the RomFS, never stored by this project:
 *   SoundData/SeData.bfsar          the sound archive: names -> sounds (wave sounds), their files and wave archives
 *   SoundData/SeResourceStd*.aras   SARCs with the groups (.bfgrp) that hold those files: the wave sound file (FWSD,
 *                                   which wave of which archive a sound plays) and the wave archive (FWAR of FWAVs)
 * A wave is DSP-ADPCM (or PCM16), decoded once into host samples. Played sounds are mixed into the game's own output in
 * nnaudio.c (uisnd_mix) before its volume is applied, so they follow the volume setting and are silent where the game is.
 * Any thread may play; the audio thread mixes. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "smo_uisound.h"

void fs_rom_file(const char *rel, char *out, size_t n);   /* nnfs.c: a RomFS file, the mods' version first */

static const char *const k_names[UISND_COUNT] = {"WsUiBaseSelect", "WsUiBaseDecide", "WsUiBaseBack", "WsUiMenuAppear", "WsUiBaseOn"};
static const char *const k_groups[] = {"SeResourceStd2nd.aras", "SeResourceStdSystem.aras", "SeResourceStd1st.aras"};

typedef struct { int16_t *pcm; int frames, rate; float gain; } Wave;   /* stereo */
static Wave g_wave[UISND_COUNT];
static struct { int which; double pos; } g_voice[6];
static int g_nvoice;
static SRWLOCK g_lock = SRWLOCK_INIT;
static volatile LONG g_state;                    /* 0 not tried, 1 loading, 2 ready, 3 not usable */

/* ---------------------------------------------------------------- reading */
typedef struct { const uint8_t *b; size_t n; } Buf;
static int in(Buf f, size_t o, size_t len) { return o <= f.n && len <= f.n - o; }
static uint16_t U16(Buf f, size_t o) { return in(f, o, 2) ? (uint16_t)(f.b[o] | f.b[o + 1] << 8) : 0; }
static uint32_t U32(Buf f, size_t o) { return in(f, o, 4) ? (uint32_t)(f.b[o] | f.b[o + 1] << 8 | f.b[o + 2] << 16 | (uint32_t)f.b[o + 3] << 24) : 0; }
static int32_t S32(Buf f, size_t o) { return (int32_t)U32(f, o); }
/* the block with this id of an NW4F-style file (FSAR, FGRP, FWSD, FWAR, FWAV): its start, or 0 */
static size_t block(Buf f, size_t at, uint16_t id) {
    if (!in(f, at, 0x14)) return 0;
    int n = U16(f, at + 0x10);
    for (int i = 0; i < n && i < 16; i++)
        if (U16(f, at + 0x14 + (size_t)i * 12) == id) return at + U32(f, at + 0x14 + (size_t)i * 12 + 4);
    return 0;
}
/* entry i of a reference table at t (count, then {u16 type, pad, s32 offset from t}) */
static size_t ref_at(Buf f, size_t t, uint32_t i) {
    if (i >= U32(f, t)) return 0;
    int32_t o = S32(f, t + 4 + (size_t)i * 8 + 4);
    return o < 0 ? 0 : t + (size_t)o;
}

typedef struct { HANDLE file, map; const uint8_t *view; size_t n; } Mapped;
static int map_file(const char *rel, Mapped *m) {
    char p[MAX_PATH], r[MAX_PATH];
    snprintf(r, sizeof r, "%s", rel);
    for (char *c = r; *c; c++) if (*c == '/') *c = '\\';
    fs_rom_file(r, p, sizeof p);
    memset(m, 0, sizeof *m);
    m->file = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (m->file == INVALID_HANDLE_VALUE) { m->file = NULL; return 0; }
    LARGE_INTEGER sz; GetFileSizeEx(m->file, &sz);
    m->map = CreateFileMappingA(m->file, NULL, PAGE_READONLY, 0, 0, NULL);
    m->view = m->map ? MapViewOfFile(m->map, FILE_MAP_READ, 0, 0, 0) : NULL;
    if (!m->view) { if (m->map) CloseHandle(m->map); CloseHandle(m->file); memset(m, 0, sizeof *m); return 0; }
    m->n = (size_t)sz.QuadPart;
    return 1;
}
static void unmap_file(Mapped *m) { if (m->view) UnmapViewOfFile(m->view); if (m->map) CloseHandle(m->map); if (m->file) CloseHandle(m->file); memset(m, 0, sizeof *m); }

/* a file of the sound archive, by its file id, in one of the groups (a raw SARC of .bfgrp files) */
static Mapped g_grp[3];
static Buf group_file(uint32_t fid, const char *magic) {
    Buf none = {0};
    for (int k = 0; k < 3; k++) {
        Buf s = {g_grp[k].view, g_grp[k].n};
        if (!s.b || !in(s, 0, 0x14) || memcmp(s.b, "SARC", 4) || U16(s, 6) != 0xfeff) continue;
        size_t sfat = U16(s, 4), data = U32(s, 0xc);
        int nodes = U16(s, sfat + 6);
        for (int i = 0; i < nodes; i++) {
            size_t e = sfat + 0xc + (size_t)i * 16, g = data + U32(s, e + 8), gend = data + U32(s, e + 12);
            if (!in(s, g, 0x20) || gend > s.n || memcmp(s.b + g, "FGRP", 4)) continue;
            Buf G = {s.b + g, gend - g};
            size_t info = block(G, 0, 0x7800), fileb = block(G, 0, 0x7801);
            if (!info || !fileb) continue;
            info += 8; fileb += 8;
            for (uint32_t j = 0, c = U32(G, info); j < c; j++) {
                size_t it = ref_at(G, info, j);
                if (!it || U32(G, it) != fid) continue;
                int32_t off = S32(G, it + 8); uint32_t size = U32(G, it + 12);
                if (off < 0 || !in(G, fileb + (size_t)off, size) || memcmp(G.b + fileb + off, magic, 4)) continue;
                Buf r = {G.b + fileb + off, size};
                return r;
            }
        }
    }
    return none;
}

/* ---------------------------------------------------------------- decoding */
static int decode_fwav(Buf v, Wave *w) {
    size_t info = block(v, 0, 0x7000), data = block(v, 0, 0x7001);
    if (!info || !data || memcmp(v.b, "FWAV", 4)) return 0;
    info += 8; data += 8;
    int enc = in(v, info, 1) ? v.b[info] : -1;
    uint32_t rate = U32(v, info + 4), n = U32(v, info + 12);
    size_t cht = info + 0x14;
    uint32_t nch = U32(v, cht);
    if (nch < 1 || nch > 2 || !n || n > 48000 * 10 || rate < 8000 || rate > 96000 || (enc != 1 && enc != 2)) return 0;
    w->pcm = calloc((size_t)n * 2, sizeof(int16_t));
    if (!w->pcm) return 0;
    for (uint32_t c = 0; c < nch; c++) {
        size_t ci = ref_at(v, cht, c);
        if (!ci) return 0;
        size_t smp = data + (size_t)S32(v, ci + 4);
        if (enc == 1) {
            if (!in(v, smp, (size_t)n * 2)) return 0;
            for (uint32_t i = 0; i < n; i++) w->pcm[i * 2 + c] = (int16_t)U16(v, smp + (size_t)i * 2);
        } else {
            size_t ad = ci + (size_t)S32(v, ci + 12);
            int16_t coef[16];
            for (int k = 0; k < 16; k++) coef[k] = (int16_t)U16(v, ad + (size_t)k * 2);
            if (!in(v, smp, ((size_t)n + 13) / 14 * 8)) return 0;
            int h1 = 0, h2 = 0;
            size_t p = smp;
            for (uint32_t i = 0; i < n;) {
                int ps = v.b[p++], sc = 1 << (ps & 15), ci2 = (ps >> 4) & 7, c1 = coef[ci2 * 2], c2 = coef[ci2 * 2 + 1];
                for (int k = 0; k < 14 && i < n; k++, i++) {
                    int nib = (k & 1) ? (v.b[p + k / 2] & 15) : (v.b[p + k / 2] >> 4);
                    if (nib >= 8) nib -= 16;
                    int s = (((nib * sc) << 11) + 1024 + c1 * h1 + c2 * h2) >> 11;
                    s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
                    w->pcm[i * 2 + c] = (int16_t)s;
                    h2 = h1; h1 = s;
                }
                p += 7;
            }
        }
    }
    if (nch == 1) for (uint32_t i = 0; i < n; i++) w->pcm[i * 2 + 1] = w->pcm[i * 2];
    w->frames = (int)n; w->rate = (int)rate;
    return 1;
}

static int load(void) {
    char p[MAX_PATH];
    fs_rom_file("SoundData\\SeData.bfsar", p, sizeof p);
    FILE *fp = fopen(p, "rb");
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END); long len = ftell(fp); fseek(fp, 0, SEEK_SET);
    uint8_t *raw = len > 0 && len < (64 << 20) ? malloc((size_t)len) : NULL;
    if (raw && fread(raw, 1, (size_t)len, fp) != (size_t)len) { free(raw); raw = NULL; }
    fclose(fp);
    if (!raw) return 0;
    Buf a = {raw, (size_t)len};
    size_t strg = block(a, 0, 0x2000), info = block(a, 0, 0x2001);
    if (memcmp(raw, "FSAR", 4) || !strg || !info) { free(raw); return 0; }
    strg += 8; info += 8;
    size_t st = strg + (size_t)S32(a, strg + 4), lk = strg + (size_t)S32(a, strg + 12);
    size_t sounds = 0, warcs = 0, files = 0;
    for (int i = 0; i < 8; i++) {
        uint16_t t = U16(a, info + (size_t)i * 8); size_t o = info + (size_t)S32(a, info + (size_t)i * 8 + 4);
        if (t == 0x2100) sounds = o; else if (t == 0x2103) warcs = o; else if (t == 0x2106) files = o;
    }
    for (int k = 0; k < 3; k++) { snprintf(p, sizeof p, "SoundData/%s", k_groups[k]); map_file(p, &g_grp[k]); }
    int got = 0;
    for (int w = 0; w < UISND_COUNT; w++) {
        /* the name's item id: the leaves of the lookup tree name a string and an item */
        uint32_t item = 0;
        for (uint32_t i = 0, c = U32(a, lk + 4); i < c && !item; i++) {
            size_t nd = lk + 8 + (size_t)i * 20;
            uint32_t sid = U32(a, nd + 12);
            if (!U16(a, nd) || sid == 0xffffffff) continue;
            size_t se = st + 4 + (size_t)sid * 12, so = st + (size_t)S32(a, se + 4);
            uint32_t sl = U32(a, se + 8);
            if (sl == strlen(k_names[w]) + 1 && in(a, so, sl) && !memcmp(a.b + so, k_names[w], sl)) item = U32(a, nd + 16);
        }
        if ((item >> 24) != 1) continue;
        size_t snd = ref_at(a, sounds, item & 0xffffff);
        if (!snd || U16(a, snd + 12) != 0x2202) continue;                     /* a wave sound */
        uint32_t fid = U32(a, snd);
        float gain = (float)(in(a, snd + 8, 1) ? a.b[snd + 8] : 100) / 127.0f;
        uint32_t wsd_index = U32(a, snd + (size_t)S32(a, snd + 16));
        Buf wsd = group_file(fid, "FWSD");
        size_t wi = wsd.b ? block(wsd, 0, 0x6800) : 0;
        if (!wi) continue;
        wi += 8;
        size_t ids = wi + (size_t)S32(wsd, wi + 4), datas = wi + (size_t)S32(wsd, wi + 12);
        size_t ws = ref_at(wsd, datas, wsd_index);
        if (!ws) continue;
        size_t notes = ws + (size_t)S32(wsd, ws + 20), note = ref_at(wsd, notes, 0);
        if (!note) continue;
        uint32_t wid = U32(wsd, note);
        if (wid >= U32(wsd, ids)) continue;
        uint32_t warc_item = U32(wsd, ids + 4 + (size_t)wid * 8), wav = U32(wsd, ids + 4 + (size_t)wid * 8 + 4);
        size_t wa = ref_at(a, warcs, warc_item & 0xffffff);
        if (!wa) continue;
        Buf war = group_file(U32(a, wa), "FWAR");
        size_t ai = war.b ? block(war, 0, 0x6800) : 0, af = war.b ? block(war, 0, 0x6801) : 0;
        if (!ai || !af) continue;
        ai += 8; af += 8;
        if (wav >= U32(war, ai)) continue;
        size_t e = ai + 4 + (size_t)wav * 12;
        Buf fw = {war.b + af + S32(war, e + 4), U32(war, e + 8)};
        if (!in(war, af + (size_t)S32(war, e + 4), fw.n)) continue;
        if (decode_fwav(fw, &g_wave[w])) { g_wave[w].gain = gain > 1.5f ? 1.5f : gain; got++; }
    }
    (void)files;
    for (int k = 0; k < 3; k++) unmap_file(&g_grp[k]);
    free(raw);
    printf("ui sound: %d of %d menu sounds of the game read\n", got, UISND_COUNT);
    return got > 0;
}

static DWORD WINAPI load_thread(void *arg) {
    (void)arg;
    InterlockedExchange(&g_state, load() ? 2 : 3);
    return 0;
}
void uisnd_prepare(void) {
    if (InterlockedCompareExchange(&g_state, 1, 0) != 0) return;
    if (getenv("SMO_UI_SOUND") && !atoi(getenv("SMO_UI_SOUND"))) { InterlockedExchange(&g_state, 3); return; }
    HANDLE t = CreateThread(NULL, 0, load_thread, NULL, 0, NULL);
    if (t) CloseHandle(t); else InterlockedExchange(&g_state, 3);
}

/* ---------------------------------------------------------------- playing */
void uisnd_play(int which) {
    if (which < 0 || which >= UISND_COUNT) return;
    uisnd_prepare();
    if (g_state != 2 || !g_wave[which].pcm) return;
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < g_nvoice; i++)                /* the same sound again: from its start (fast key repeat) */
        if (g_voice[i].which == which) { g_voice[i] = g_voice[--g_nvoice]; i--; }
    if (g_nvoice == 6) { memmove(g_voice, g_voice + 1, sizeof g_voice[0] * 5); g_nvoice--; }
    g_voice[g_nvoice].which = which; g_voice[g_nvoice].pos = 0; g_nvoice++;
    ReleaseSRWLockExclusive(&g_lock);
}
/* nnaudio.c, the audio thread: adds the playing sounds to frames of stereo samples at `rate` (before the volume) */
int uisnd_mix(float *lr, unsigned frames, int rate) {
    if (!g_nvoice || rate <= 0) return 0;
    AcquireSRWLockExclusive(&g_lock);
    for (int v = 0; v < g_nvoice; v++) {
        const Wave *w = &g_wave[g_voice[v].which];
        double pos = g_voice[v].pos, step = (double)w->rate / (double)rate;
        float g = 0.8f * w->gain;
        for (unsigned i = 0; i < frames; i++, pos += step) {
            int k = (int)pos;
            if (k + 1 >= w->frames) { pos = w->frames; break; }
            float f = (float)(pos - k);
            lr[i * 2] += g * ((1 - f) * w->pcm[k * 2] + f * w->pcm[k * 2 + 2]);
            lr[i * 2 + 1] += g * ((1 - f) * w->pcm[k * 2 + 1] + f * w->pcm[k * 2 + 3]);
        }
        g_voice[v].pos = pos;
        if (pos >= w->frames - 1) { g_voice[v] = g_voice[--g_nvoice]; v--; }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return 1;
}
