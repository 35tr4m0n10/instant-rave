// SPDX-License-Identifier: GPL-3.0-only
// Instant Rave! by 35tr4m0n10: RAVE 93 Native engines (Ross Fader, GPL-3.0) wrapped for MPC OS / Akai Force via Open MPC's mpc_engine_t.
//
// Sounds come from four groups:
//   FABRICA  the 160 factory presets of the RAVE 93 engine
//   PIRATE   WAV samples in <plugin>/sounds/Pirate/<Bass|FX|Stab|Synth>/ (root notes in sounds/Pirate/roots.txt)
//   HOOVER   the 12 MUTATOR patches of RAVE 93 Native v0.4.1 (PWM saw/pulse + detuned saw-stack hoover engine)
//   USUARIO  presets saved with GUARDAR, in <plugin>/sounds/User/<Bass|FX|Stab|Synth>/*.rgp (text: a source and the values)
// Every sound goes through the same envelope (attack/release), filter (cutoff), Space, TUNE, DRIVE and output.
// Two extra layers (CAPAS: B and C) play any bank sound on top, each with level, pan, transpose and a key range,
// and a tempo-synced 16-step CHOPPER (from RAVE 93 Native v0.4) gates the whole mix.
//
// MIDI Program Change (+ Bank Select CC0) picks a sound per clip:
//   bank 0: PC 0-127 -> factory A01..D32      bank 1: PC 0-31 -> factory E01..F16
//   bank 2: PC n -> pirate sound n (0-127)    bank 3: PC n -> pirate sound 128+n
//   bank 4: PC n -> user preset n             (pirate/user numbering: BASS, FX, STAB, SYNTH, each sorted by name)
//   bank 5: PC 0-11 -> HOOVER patch n
//   banks 16-23: slot (bank-16)*128+PC of MPC's PRESET menu (as get_param("preset:<n>")); a PC for the sound already playing is ignored
extern "C" {
#include "engine.h"
}
#include "engine.hpp"
#include "mutator/engine.hpp"
// Layers B/C: the code stays, the screen and presets don't use them since 2.5.1 (J: only the hoover was wanted).
#ifndef HAS_LAYERS
#define HAS_LAYERS 0
#endif
// Screen language: Spanish by default, English with -DLANG_EN=1 (the share build).
#if defined(LANG_EN) && LANG_EN
#define TR(es, en) en
#else
#define TR(es, en) es
#endif
#include "voicing.hpp"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <new>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <vector>

namespace {
const char *CAT[4] = {"BASS", "FX", "STAB", "SYNTH"};
const char *CAT_DIR[4] = {"Bass", "FX", "Stab", "Synth"};
// Starting attack, release, cutoff, space of a sample of each type (the knobs are offsets from these)
const int CAT_BASE[4][4] = {{0, 15, 100, 0}, {0, 40, 100, 20}, {0, 25, 100, 20}, {5, 40, 100, 25}};
const int HOOVER_N = (int)mutator::factoryCount;
const double SR = 44100.0;

struct Sample {
    std::string name, rel;                  // display name, path below sounds/Pirate
    int cat = 0, root = 60;
    std::vector<int16_t> pcm;
    rave93::ExtSample ext;
    bool loaded = false, bad = false;
};
struct UserPreset {
    std::string name, file;                 // file: path below sounds/User
    int cat = 0;
};
enum { SRC_FACTORY = 0, SRC_PIRATE = 1, SRC_USER = 2, SRC_HOOVER = 3 };

// Values the engine changes itself and reports to the host, one key per call (mpc_engine_changed)
const char *CH_KEY[] = {"preset", "cutoff", "attack", "release", "space", "output", "tune", "loop", "savecat", "snd", "drive",
                        "chop", "cdiv", "swing", "cgate",
                        "cstep", "clevel"};
const int NCH = sizeof(CH_KEY) / sizeof(CH_KEY[0]);
enum : uint64_t { CH_PRESET = 1, CH_CUTOFF = 2, CH_ATTACK = 4, CH_RELEASE = 8, CH_SPACE = 16, CH_OUTPUT = 32, CH_TUNE = 64, CH_LOOP = 128,
                  CH_SAVECAT = 256, CH_SND = 512, CH_DRIVE = 1024, CH_CHOP = 2048 | 4096 | 8192 | 16384 };
const uint64_t CH_STEP = (1ull << 15) | (1ull << 16);   // step editor: selected step and its level
const uint64_t CH_LAYERS = 0;   // layers are not reported since 2.5.1

// One playing sound: the RAVE 93 engine (factory presets and samples) and a MUTATOR engine (hoover patches)
struct Part {
    rave93::Engine eng;
    mutator::Engine mut;
    mutator::Params mbase = mutator::defaults();   // the hoover patch as made
    int play = SRC_FACTORY, pidx = 0;              // factory preset, pirate sample or hoover patch
    int tune = 0;
    int8_t sent[16][128];                          // note the mutator got for each held key (transposed), -1 = none
    int mut_tail = 0;                              // frames of mutator output still to render after its last voice
    Part() {
        eng.prepare(SR); eng.setPreset(0); eng.setGain(1.0f);
        mut.prepare(SR);
        std::memset(sent, -1, sizeof sent);
    }
};
// An extra layer (CAPAS)
struct Layer {
    Part part;
    int on = 0, code = 0, level = 70, pan = 0, tune = 0, lo = 0, hi = 127;
    float gain = 0;                                // smoothed on/level
};

struct Inst {
    Part main;
    Layer lay[2];
    std::string dir;                        // <plugin>/sounds
    std::vector<Sample> pir;                // sorted by category, then name
    std::vector<UserPreset> usr;
    int preset = 0, output = 100, cutoff = 0, attack = 0, release = 0, space = 0, tune = 0, loop = 0, drive = 0;
    int mslot = -1;                         // PRESET menu slot picked past the end of the list (shown as current)
    int src = SRC_FACTORY, idx = 0;         // selected sound (library highlight, name): factory, pirate, user or hoover
    int bank = 0;
    int last_note = -1, last_preset = 0, last_play = SRC_FACTORY;
    int libgrp = 0, libcat = 0, pcat = 0, ucat = 0, libpage = 0, savecat = 3;
    int keys = 0;
    // CHOPPER
    int chop = 0, cdiv = 3, swing = 0, cgate = 95, cpat = 0;
    int steps[16];
    int csel = 0, smem[16];                  // step editor: selected step; level a step had before it was switched off
    double beat = 0, bpm = 120;
    bool playing = false;        // the chopper is locked to the host song position (SYNC)
    double last_ppq = -1;        // host position seen last block
    int held = 0;                // notes held, to restart the chopper on the first note while the song is stopped
    float chop_gain = 1, mix_gain = 1, gate_coef = 0;
    std::string msg = TR("GUARDAR: nuevo sonido en el banco de usuario", "SAVE: new sound in the user bank");
    std::atomic<uint64_t> changed{0};       // CH_* bits: values the engine changed itself, reported to the host
    float buf[2][128], tmp[2][128];
    Inst() {
        for (int i = 0; i < 16; i++) { steps[i] = (int)mutator::desc[mutator::Step1 + i].def; smem[i] = 100; }
        gate_coef = (float)(1 - std::exp(-2 * 3.141592653589793 * 115 / SR));
    }
};

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
bool ends_with(const std::string &s, const char *e) {
    size_t n = std::strlen(e);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; i++) if (std::tolower((unsigned char)s[s.size() - n + i]) != e[i]) return false;
    return true;
}
std::vector<std::string> list_dir(const std::string &d, const char *ext) {
    std::vector<std::string> out;
    if (DIR *h = opendir(d.c_str())) {
        while (dirent *e = readdir(h)) {
            std::string n = e->d_name;
            if (n.empty() || n[0] == '.' || !ends_with(n, ext)) continue;   // also skips macOS "._" files
            out.push_back(n);
        }
        closedir(h);
    }
    std::sort(out.begin(), out.end(), [](const std::string &a, const std::string &b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
    return out;
}
// The key that plays the sample at its own pitch: same note name, moved next to C4 (C4 plays it within +-6 semitones)
int root_near_c4(int midi) { int pc = ((midi % 12) + 12) % 12; return pc <= 5 ? 60 + pc : 48 + pc; }

void scan_pirate(Inst *s) {
    s->pir.clear();
    if (s->dir.empty()) return;
    std::string base = s->dir + "/Pirate";
    std::vector<std::pair<std::string, int>> roots;
    if (FILE *f = std::fopen((base + "/roots.txt").c_str(), "r")) {
        char line[512];
        while (std::fgets(line, sizeof line, f)) {
            char *tab = std::strchr(line, '\t');
            if (!tab) continue;
            *tab = 0;
            roots.push_back({line, std::atoi(tab + 1)});
        }
        std::fclose(f);
    }
    for (int c = 0; c < 4; c++)
        for (const std::string &n : list_dir(base + "/" + CAT_DIR[c], ".wav")) {
            Sample smp;
            smp.cat = c;
            smp.rel = std::string(CAT_DIR[c]) + "/" + n;
            smp.name = n.substr(0, n.size() - 4);
            int r = 60;
            for (auto &p : roots) if (p.first == smp.rel) { r = p.second; break; }
            smp.root = root_near_c4(r);
            s->pir.push_back(std::move(smp));
        }
}
void scan_user(Inst *s) {
    s->usr.clear();
    if (s->dir.empty()) return;
    for (int c = 0; c < 4; c++)
        for (const std::string &n : list_dir(s->dir + "/User/" + CAT_DIR[c], ".rgp")) {
            UserPreset u;
            u.cat = c;
            u.file = std::string(CAT_DIR[c]) + "/" + n;
            u.name = n.substr(0, n.size() - 4);
            s->usr.push_back(u);
        }
}

// A WAV file (8/16/24/32-bit PCM or 32-bit float, mono or stereo) into memory, on first use.
// Kept until the plugin closes, so no voice reads freed data.
bool load_sample(Inst *s, Sample &smp) {
    if (smp.loaded) return true;
    if (smp.bad) return false;
    smp.bad = true;
    FILE *f = std::fopen((s->dir + "/Pirate/" + smp.rel).c_str(), "rb");
    if (!f) return false;
    unsigned char h[12];
    int ch = 0, bits = 0, fmt = 0;
    uint32_t rate = 0;
    bool ok = std::fread(h, 1, 12, f) == 12 && !std::memcmp(h, "RIFF", 4) && !std::memcmp(h + 8, "WAVE", 4);
    while (ok) {
        unsigned char c[8];
        if (std::fread(c, 1, 8, f) != 8) { ok = false; break; }
        uint32_t len = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t)c[7] << 24;
        if (!std::memcmp(c, "fmt ", 4)) {
            unsigned char fm[40] = {0};
            uint32_t got = len < 40 ? len : 40;
            if (len < 16 || std::fread(fm, 1, got, f) != got) { ok = false; break; }
            fmt = fm[0] | fm[1] << 8;
            if (fmt == 0xFFFE && got >= 26) fmt = fm[24] | fm[25] << 8;   // WAVE_FORMAT_EXTENSIBLE: the subformat's tag
            ch = fm[2] | fm[3] << 8;
            rate = fm[4] | fm[5] << 8 | fm[6] << 16 | (uint32_t)fm[7] << 24;
            bits = fm[14] | fm[15] << 8;
            bool pcm = fmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32), flt = fmt == 3 && bits == 32;
            if (!(pcm || flt) || (ch != 1 && ch != 2) || rate < 4000 || rate > 192000) { ok = false; break; }
            std::fseek(f, (long)(len - got + (len & 1)), SEEK_CUR);
        } else if (!std::memcmp(c, "data", 4)) {
            if (!ch) { ok = false; break; }
            // kept as 16-bit; at most 3 minutes
            int bps = bits / 8;
            uint64_t maxb = (uint64_t)rate * ch * bps * 180;
            std::vector<unsigned char> raw(len < maxb ? len : (size_t)maxb);
            raw.resize(std::fread(raw.data(), 1, raw.size(), f));
            size_t n = raw.size() / bps;
            smp.pcm.resize(n);
            for (size_t i = 0; i < n; i++) {
                const unsigned char *b = &raw[i * bps];
                int v;
                if (fmt == 3) { float x; std::memcpy(&x, b, 4); x = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x; v = (int)std::lrintf(x * 32767.0f); }
                else if (bps == 1) v = (b[0] - 128) << 8;
                else if (bps == 2) v = (int16_t)(b[0] | b[1] << 8);
                else v = (int16_t)(b[bps - 2] | b[bps - 1] << 8);   // 24/32-bit: the top 16 bits
                smp.pcm[i] = (int16_t)v;
            }
            break;
        } else std::fseek(f, (long)(len + (len & 1)), SEEK_CUR);
    }
    std::fclose(f);
    if (!ok || smp.pcm.size() < 8) { smp.pcm.clear(); return false; }
    rave93::ExtSample &e = smp.ext;
    e.pcm = smp.pcm.data();
    e.channels = (uint8_t)ch;
    e.frames = (uint32_t)(smp.pcm.size() / ch);
    e.rate = rate;
    e.root = smp.root;
    e.attack = CAT_BASE[smp.cat][0]; e.release = CAT_BASE[smp.cat][1]; e.cutoff = CAT_BASE[smp.cat][2]; e.space = CAT_BASE[smp.cat][3];
    smp.loaded = true;
    smp.bad = false;
    return true;
}

// ---- what a Part plays ----
// A hoover patch with the knobs' offsets: CUTOFF/SPACE add (SPACE = chorus, and echo when turned up),
// ATTACK/RELEASE scale the times (x1/16 .. x16). The MUTATOR's own chopper is off: the global CHOPPER does it.
mutator::Params hoover_params(const mutator::Params &b, int cutoff, int attack, int release, int space) {
    using namespace mutator;
    Params p = b;
    p[Cutoff] = std::clamp(b[Cutoff] + cutoff, 0.0f, 100.0f);
    p[Attack] = std::clamp(b[Attack] * std::exp2(attack / 25.0f), 1.0f, 200.0f);
    p[Release] = std::clamp(b[Release] * std::exp2(release / 25.0f), 10.0f, 1500.0f);
    p[Chorus] = std::clamp(b[Chorus] + space, 0.0f, 100.0f);
    p[Delay] = std::clamp(b[Delay] + (space > 0 ? space * 0.4f : space * 0.2f), 0.0f, 60.0f);
    p[Chop] = 0;
    return p;
}
void part_cut_mut(Part &p) {   // a new sound on this Part: the hoover voices fade out
    for (int ch = 0; ch < 16; ch++) p.mut.midi((uint8_t)(0xB0 | ch), 123, 0);
    std::memset(p.sent, -1, sizeof p.sent);
}
void part_factory(Part &p, int i) {
    if (p.play == SRC_HOOVER) part_cut_mut(p);
    p.play = SRC_FACTORY; p.pidx = clampi(i, 0, rave93::preset_count - 1);
    p.eng.setPreset(p.pidx);
}
bool part_pirate(Inst *s, Part &p, int i) {
    if (i < 0 || i >= (int)s->pir.size() || !load_sample(s, s->pir[i])) return false;
    if (p.play == SRC_HOOVER) part_cut_mut(p);
    p.play = SRC_PIRATE; p.pidx = i;
    p.eng.setSample(&s->pir[i].ext);
    return true;
}
void part_hoover(Part &p, int i) {
    i = clampi(i, 0, HOOVER_N - 1);
    for (int ch = 0; ch < 16; ch++) p.eng.midi((uint8_t)(0xB0 | ch), 123, 0);   // RAVE 93 voices release
    p.play = SRC_HOOVER; p.pidx = i;
    p.mbase = mutator::factory((unsigned)i);
    p.mut.setParams(hoover_params(p.mbase, 0, 0, 0, 0), true);
}
// A bank code (SRC * 1000 + index) onto a Part
bool part_code(Inst *s, Part &p, int code) {
    int g = code / 1000, i = code % 1000;
    if (g == SRC_FACTORY) { part_factory(p, i); return true; }
    if (g == SRC_PIRATE) return part_pirate(s, p, i);
    if (g == SRC_HOOVER) { part_hoover(p, i); return true; }
    return false;
}
int part_code_of(const Part &p) { return p.play * 1000 + p.pidx; }
// MIDI into a Part: notes to the engine that plays, note-offs to both (a held note of a previous sound must still end)
void part_midi(Part &p, const uint8_t *m, int len) {
    if (len < 3) return;
    uint8_t type = m[0] & 0xF0, ch = m[0] & 15, note = m[1] & 127, vel = m[2] & 127;
    bool on = type == 0x90 && vel, off = type == 0x80 || (type == 0x90 && !vel);
    if (on || off) {
        int8_t &sent = p.sent[ch][note];
        if (off) {
            if (sent >= 0) { p.mut.midi((uint8_t)(0x80 | ch), (uint8_t)sent, 0); sent = -1; }
            p.eng.midi(m[0], m[1], m[2]);
            return;
        }
        if (p.play == SRC_HOOVER) {
            if (sent >= 0) p.mut.midi((uint8_t)(0x80 | ch), (uint8_t)sent, 0);
            sent = (int8_t)clampi(note + p.tune, 0, 127);
            p.mut.midi(m[0], (uint8_t)sent, vel);
            p.mut_tail = (int)(SR * 3);
        } else p.eng.midi(m[0], m[1], m[2]);
        return;
    }
    p.eng.midi(m[0], m[1], m[2]);
    p.mut.midi(m[0], m[1], m[2]);
}
// One block of a Part into l/r (added): RAVE 93 engine always (cheap; its tails), the MUTATOR while it sounds
void part_render(Part &p, float *l, float *r, float *tl, float *tr, int f, float mut_gain) {
    p.eng.process(tl, tr, (uint32_t)f);
    for (int i = 0; i < f; i++) { l[i] += tl[i]; r[i] += tr[i]; }
    if (p.mut.activeVoices() > 0) p.mut_tail = (int)(SR * 3);
    if (p.mut_tail > 0) {
        for (int i = 0; i < f; i++) { mutator::Stereo z = p.mut.next(); l[i] += z.left * mut_gain; r[i] += z.right * mut_gain; }
        p.mut_tail -= f;
    }
}

// ---- the main sound ----
void apply_values(Inst *s) {
    Part &p = s->main;
    p.eng.setGain(s->output / 100.0f);
    p.eng.setTune(s->tune);
    p.tune = s->tune;
    p.eng.setLoop(s->loop != 0);
    p.eng.setOffsets(s->cutoff, s->attack, s->release, s->space);
    if (p.play == SRC_HOOVER) p.mut.setParams(hoover_params(p.mbase, s->cutoff, s->attack, s->release, s->space));
}
void select_factory(Inst *s, int i) {
    part_factory(s->main, i);
    s->preset = s->main.pidx;
    s->src = SRC_FACTORY; s->idx = s->preset;
}
bool select_pirate(Inst *s, int i) {
    if (!part_pirate(s, s->main, i)) return false;
    s->src = SRC_PIRATE; s->idx = i;
    return true;
}
void select_hoover(Inst *s, int i) {
    part_hoover(s->main, i);
    s->src = SRC_HOOVER; s->idx = s->main.pidx;
}
int find_pirate(const Inst *s, const std::string &rel) {
    for (size_t i = 0; i < s->pir.size(); i++) if (s->pir[i].rel == rel) return (int)i;
    return -1;
}
// A sound as text (user presets, state, layers): factory:<n> | pirate:<Cat/File.wav> | hoover:<n>
std::string code_ref(const Inst *s, int code) {
    int g = code / 1000, i = code % 1000;
    if (g == SRC_PIRATE && i < (int)s->pir.size()) return "pirate:" + s->pir[i].rel;
    if (g == SRC_HOOVER) return "hoover:" + std::to_string(i);
    return "factory:" + std::to_string(g == SRC_FACTORY ? i : 0);
}
int ref_code(const Inst *s, const std::string &ref) {   // -1: unknown (a deleted sample)
    if (!ref.compare(0, 8, "factory:")) return clampi(std::atoi(ref.c_str() + 8), 0, rave93::preset_count - 1);
    if (!ref.compare(0, 7, "hoover:")) return 3000 + clampi(std::atoi(ref.c_str() + 7), 0, HOOVER_N - 1);
    if (!ref.compare(0, 7, "pirate:")) { int i = find_pirate(s, ref.substr(7)); return i < 0 ? -1 : 1000 + i; }
    return -1;
}
std::string play_ref(const Inst *s) { return code_ref(s, part_code_of(s->main)); }
bool select_ref(Inst *s, const std::string &ref) {
    int code = ref_code(s, ref);
    if (code < 0) return false;
    int g = code / 1000, i = code % 1000;
    if (g == SRC_FACTORY) { select_factory(s, i); return true; }
    if (g == SRC_HOOVER) { select_hoover(s, i); return true; }
    return select_pirate(s, i);
}

// ---- layers and chopper ----
void layer_apply(Inst *s, int j) {
    Layer &L = s->lay[j];
    L.part.tune = L.tune;
    L.part.eng.setTune(L.tune);
    L.part.eng.setGain(1.0f);
}
void layer_set_code(Inst *s, int j, int code) {
    Layer &L = s->lay[j];
    if (part_code(s, L.part, code)) L.code = code;
    layer_apply(s, j);
}
const int CHOP_PATTERNS = 6;
// patterns, as vst/params.json "cpat": BASE, MENTASM, TODOS, TRANCE, OFFBEAT, SINCOPA
const int CPAT[CHOP_PATTERNS][16] = {
    {100, 0, 85, 20, 100, 0, 80, 0, 100, 60, 0, 100, 0, 50, 100, 0},       // the MUTATOR's default pattern
    {100, 0, 75, 0, 100, 45, 0, 85, 100, 0, 70, 35, 100, 0, 80, 0},        // MENTASM CHOP
    {100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100},
    {100, 0, 100, 0, 100, 0, 100, 0, 100, 0, 100, 0, 100, 0, 100, 0},
    {0, 100, 0, 100, 0, 100, 0, 100, 0, 100, 0, 100, 0, 100, 0, 100},
    {100, 0, 0, 100, 0, 0, 100, 0, 100, 0, 0, 100, 0, 0, 100, 0}};
// The chopper's level now (0..1), from the beat: same step, swing and gate maths as RAVE 93 Native's MUTATOR
float chop_level(const Inst *s) {
    double raw = s->beat * mutator::stepsPerBeat[clampi(s->cdiv, 0, 5)];
    double pair = std::floor(raw * 0.5), within = raw - 2 * pair;
    double first = 1 + s->swing * 0.007;
    bool second = within >= first;
    double local = second ? (within - first) / (2 - first) : within / first;
    int st = (int)std::fmod(pair * 2 + (second ? 1 : 0), 16.0);
    if (st < 0) st += 16;
    return local < s->cgate * 0.01 ? s->steps[st] * 0.01f : 0.0f;
}
int chop_step(const Inst *s) {
    double raw = s->beat * mutator::stepsPerBeat[clampi(s->cdiv, 0, 5)];
    double pair = std::floor(raw * 0.5), within = raw - 2 * pair;
    bool second = within >= 1 + s->swing * 0.007;
    int st = (int)std::fmod(pair * 2 + (second ? 1 : 0), 16.0);
    return st < 0 ? st + 16 : st;
}
// A hoover patch with its own chopper (AMEN CHOP, DARK ROLLER, MENTASM CHOP) brings it; any other bank sound switches it off
void chop_from_pick(Inst *s) {
    using namespace mutator;
    if (s->src == SRC_HOOVER && s->main.mbase[Chop] > 0) {
        const Params &b = s->main.mbase;
        s->chop = (int)b[Chop]; s->cdiv = (int)b[Division]; s->swing = (int)b[Swing]; s->cgate = (int)b[Gate];
        for (int i = 0; i < 16; i++) s->steps[i] = (int)b[Step1 + i];
    } else s->chop = 0;
    s->changed.fetch_or(CH_CHOP);
}

// A user preset: "key=value" lines (src=<ref>, cutoff, attack, release, space, output, tune, loop, drive,
// chop, cdiv, swing, cgate, steps=16 values, lb_on, lb_src=<ref>, lb_level, lb_pan, lb_tune, lb_lo, lb_hi, the same for lc_)
std::map<std::string, std::string> read_kv(const std::string &path) {
    std::map<std::string, std::string> kv;
    FILE *f = std::fopen(path.c_str(), "r");
    if (!f) return kv;
    char line[700];
    while (std::fgets(line, sizeof line, f)) {
        line[std::strcspn(line, "\r\n")] = 0;
        char *eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        kv[line] = eq + 1;
    }
    std::fclose(f);
    return kv;
}
int kv_int(const std::map<std::string, std::string> &kv, const char *k, int def, int lo, int hi) {
    auto it = kv.find(k);
    return it == kv.end() ? def : clampi(std::atoi(it->second.c_str()), lo, hi);
}
// The chopper and layer values from key=value text (missing keys: chopper off, layers off)
void extras_from_kv(Inst *s, const std::map<std::string, std::string> &kv) {
    s->chop = kv_int(kv, "chop", 0, 0, 100);
    s->cdiv = kv_int(kv, "cdiv", 3, 0, 5);
    s->swing = kv_int(kv, "swing", 0, 0, 70);
    s->cgate = kv_int(kv, "cgate", 95, 5, 100);
    auto st = kv.find("steps");
    if (st != kv.end()) {
        const char *c = st->second.c_str();
        for (int i = 0; i < 16 && *c; i++) { s->steps[i] = clampi(std::atoi(c), 0, 100); c = std::strchr(c, ','); if (!c) break; c++; }
    }
    for (int j = 0; j < 2; j++) {
        std::string p = j ? "lc_" : "lb_";
        Layer &L = s->lay[j];
        L.on = kv_int(kv, (p + "on").c_str(), 0, 0, 1);
        auto r = kv.find(p + "src");
        int code = r == kv.end() ? -1 : ref_code(s, r->second);
        if (code < 0) { code = j ? 144 : 12; if (r != kv.end()) L.on = 0; }
        layer_set_code(s, j, code);
        L.level = kv_int(kv, (p + "level").c_str(), 70, 0, 100);
        L.pan = kv_int(kv, (p + "pan").c_str(), 0, -100, 100);
        L.tune = kv_int(kv, (p + "tune").c_str(), 0, -24, 24);
        L.lo = kv_int(kv, (p + "lo").c_str(), 0, 0, 127);
        L.hi = kv_int(kv, (p + "hi").c_str(), 127, 0, 127);
        layer_apply(s, j);
        if (!HAS_LAYERS) L.on = 0;   // layers left the screen in 2.5.1: old presets that used them play their main sound only
    }
    s->changed.fetch_or(CH_CHOP | CH_LAYERS | CH_STEP);
}
std::string extras_text(const Inst *s) {
    char t[1200];
    std::string steps;
    for (int i = 0; i < 16; i++) { if (i) steps += ","; steps += std::to_string(s->steps[i]); }
    int n = std::snprintf(t, sizeof t, "chop=%d\ncdiv=%d\nswing=%d\ncgate=%d\nsteps=%s\n", s->chop, s->cdiv, s->swing, s->cgate, steps.c_str());
    std::string o(t, n);
    for (int j = 0; HAS_LAYERS && j < 2; j++) {
        const Layer &L = s->lay[j];
        const char *p = j ? "lc_" : "lb_";
        n = std::snprintf(t, sizeof t, "%son=%d\n%ssrc=%s\n%slevel=%d\n%span=%d\n%stune=%d\n%slo=%d\n%shi=%d\n", p, L.on, p,
                          code_ref(s, L.code).c_str(), p, L.level, p, L.pan, p, L.tune, p, L.lo, p, L.hi);
        o += std::string(t, n);
    }
    return o;
}
bool select_user(Inst *s, int i) {
    if (i < 0 || i >= (int)s->usr.size()) return false;
    auto kv = read_kv(s->dir + "/User/" + s->usr[i].file);
    if (kv.empty() || !select_ref(s, kv["src"])) return false;
    s->cutoff = kv_int(kv, "cutoff", 0, -100, 100); s->attack = kv_int(kv, "attack", 0, -100, 100);
    s->release = kv_int(kv, "release", 0, -100, 100); s->space = kv_int(kv, "space", 0, -100, 100);
    s->output = kv_int(kv, "output", 100, 0, 100); s->tune = kv_int(kv, "tune", 0, -24, 24);
    s->loop = kv_int(kv, "loop", 0, 0, 1); s->drive = kv_int(kv, "drive", 0, 0, 100);
    apply_values(s);
    extras_from_kv(s, kv);
    s->src = SRC_USER;
    s->idx = i;
    s->savecat = s->usr[i].cat;
    s->changed.fetch_or(CH_CUTOFF | CH_ATTACK | CH_RELEASE | CH_SPACE | CH_OUTPUT | CH_TUNE | CH_LOOP | CH_SAVECAT | CH_DRIVE);
    return true;
}
// A bank sound starts as it was made: the Q-Link controls (cutoff, attack, release, space, tune, drive, loop) go back to 0/off
// and the chopper to the patch's own (off for all but the chopped hoovers). OUTPUT (the level) and the layers stay.
// A user preset brings its own saved values instead (select_user).
void after_pick(Inst *s) {
    s->mslot = -1;
    if (s->src == SRC_PIRATE) s->savecat = s->pir[s->idx].cat;
    else if (s->src == SRC_HOOVER) s->savecat = 3;
    else if (s->src == SRC_FACTORY) { int g = rave93::catalog[s->preset].group; s->savecat = g == 4 ? 0 : g == 2 ? 2 : 3; }
    if (s->src != SRC_USER) {
        s->cutoff = s->attack = s->release = s->space = s->tune = s->drive = s->loop = 0;
        apply_values(s);
        chop_from_pick(s);
        s->changed.fetch_or(CH_CUTOFF | CH_ATTACK | CH_RELEASE | CH_SPACE | CH_TUNE | CH_DRIVE | CH_LOOP);
    }
    s->changed.fetch_or(CH_PRESET | CH_SAVECAT | CH_SND);
}

std::string code_name(const Inst *s, int code) {
    int g = code / 1000, i = code % 1000;
    if (g == SRC_PIRATE) return i < (int)s->pir.size() ? s->pir[i].name : "?";
    if (g == SRC_USER) return i < (int)s->usr.size() ? s->usr[i].name : "?";
    if (g == SRC_HOOVER) return mutator::factoryNames[clampi(i, 0, HOOVER_N - 1)];
    return rave93::catalog[clampi(i, 0, rave93::preset_count - 1)].name;
}
std::string sound_name(const Inst *s) { return code_name(s, s->src * 1000 + s->idx); }

void mkdirs(const std::string &p) {
    for (size_t i = 1; i <= p.size(); i++)
        if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0775);
}

// GUARDAR: the current sound and values as a new user preset "<name> NN.rgp" in the chosen category (never overwrites).
void save_user(Inst *s) {
    if (s->dir.empty()) { s->msg = TR("NO SE PUEDE GUARDAR (SIN CARPETA)", "CAN'T SAVE (NO FOLDER)"); return; }
    std::string d = s->dir + "/User/" + CAT_DIR[s->savecat];
    mkdirs(d);
    std::string base = sound_name(s);
    size_t n = base.size();   // drop a previous " NN"
    if (n > 3 && base[n - 3] == ' ' && std::isdigit((unsigned char)base[n - 2]) && std::isdigit((unsigned char)base[n - 1])) base.resize(n - 3);
    for (char &c : base) if (c == '/' || c == '\\' || c == ':' || c == '\n') c = '-';
    std::string name, path;
    struct stat st;
    for (int k = 1; k < 1000; k++) {
        char t[16];
        std::snprintf(t, sizeof t, " %02d", k);
        name = base + t;
        path = d + "/" + name + ".rgp";
        if (stat(path.c_str(), &st) != 0) break;
    }
    FILE *f = std::fopen(path.c_str(), "w");
    if (!f) { s->msg = TR("ERROR AL GUARDAR", "SAVE ERROR"); return; }
    std::fprintf(f, "src=%s\ncutoff=%d\nattack=%d\nrelease=%d\nspace=%d\noutput=%d\ntune=%d\nloop=%d\ndrive=%d\n%s", play_ref(s).c_str(), s->cutoff,
                 s->attack, s->release, s->space, s->output, s->tune, s->loop, s->drive, extras_text(s).c_str());
    if (std::fclose(f) != 0) { s->msg = TR("ERROR AL GUARDAR", "SAVE ERROR"); return; }
    scan_user(s);
    std::string file = std::string(CAT_DIR[s->savecat]) + "/" + name + ".rgp";
    for (size_t i = 0; i < s->usr.size(); i++) if (s->usr[i].file == file) { s->src = SRC_USER; s->idx = (int)i; }
    s->msg = std::string(TR("GUARDADO EN USUARIO ", "SAVED TO USER ")) + CAT[s->savecat] + ": " + name;
}

void *create(const char *data_dir) {
    Inst *s = new (std::nothrow) Inst();
    if (!s) return nullptr;
    if (data_dir) s->dir = data_dir;
    scan_pirate(s);
    scan_user(s);
    layer_set_code(s, 0, 12);    // layer B: a factory stab, layer C: an analog bass (both off), as RAVE 93 Native's defaults
    layer_set_code(s, 1, 144);
    return s;
}
void destroy(void *p) { delete static_cast<Inst *>(p); }

bool pc_pick(Inst *s, int bank, int pc);
void midi(void *p, const uint8_t *m, int len) {
    Inst *s = static_cast<Inst *>(p);
    if (len < 1) return;
    const uint8_t type = m[0] & 0xF0;
    if (type == 0xC0 && len >= 2) {                       // Program Change
        pc_pick(s, s->bank, m[1] & 127);
        return;
    }
    if (type == 0xB0 && len >= 3 && m[1] == 0) {          // Bank Select MSB (0-5 by source, 16-23 by PRESET menu slot)
        s->bank = m[2] & 127;
        return;
    }
    if (len >= 3) {
        bool on = type == 0x90 && (m[2] & 127);
        if (on) {
            s->last_note = m[1] & 127; s->last_preset = s->preset; s->last_play = s->main.play;
            if (!s->playing && s->held == 0) s->beat = 0;   // song stopped: the pattern starts on step 1 with the first note
            s->held++;
        } else if (type == 0x80 || type == 0x90) {
            if (s->held > 0) s->held--;
        }
        if (type == 0xB0 && (m[1] == 123 || m[1] == 120)) s->held = 0;   // all notes / sound off
        part_midi(s->main, m, len);
        for (Layer &L : s->lay) {   // a note-on only within the layer's key range; note-offs and controllers always
            int n = m[1] & 127;
            if (on && (!L.on || n < L.lo || n > L.hi)) continue;
            part_midi(L.part, m, len);
        }
    }
}

// ---- library ----
// Items are codes: SRC * 1000 + index (factory preset, pirate sample, user preset or hoover patch).
// BANCO: one bank by sound type, factory presets first, then the Rave Pirate Bank samples of that type.
//   PADS  = factory pads of banks A-B + motion pads (C)     STABS = factory stabs A-B + motion stabs (D) + pirate STAB
//   SYNTH = analog chords (E) + pirate SYNTH                  BASS  = analog bass (F) + pirate BASS      FX = pirate FX
//   HOOVER = the 12 MUTATOR patches
// USUARIO: the saved presets, by BASS / FX / STAB / SYNTH.
const int NBANK = 6;
const int BANK_PIRATE_CAT[NBANK] = {-1, 2, 3, 0, 1, -1};   // pirate category shown under each bank type
std::vector<int> bank_list(const Inst *s, int cat) {
    std::vector<int> v;
    if (cat == 0) { for (int i = 0; i < 64; i++) if (rave93::catalog[i].group == 1) v.push_back(i); for (int i = 64; i < 96; i++) v.push_back(i); }
    if (cat == 1) { for (int i = 0; i < 64; i++) if (rave93::catalog[i].group == 2) v.push_back(i); for (int i = 96; i < 128; i++) v.push_back(i); }
    if (cat == 2) for (int i = 128; i < 144; i++) v.push_back(i);
    if (cat == 3) for (int i = 144; i < 160; i++) v.push_back(i);
    if (cat == 5) for (int i = 0; i < HOOVER_N; i++) v.push_back(3000 + i);
    int pc = BANK_PIRATE_CAT[clampi(cat, 0, NBANK - 1)];
    if (pc >= 0) for (size_t i = 0; i < s->pir.size(); i++) if (s->pir[i].cat == pc) v.push_back(1000 + (int)i);
    return v;
}
std::vector<int> user_list(const Inst *s, int cat) {
    std::vector<int> v;
    for (size_t i = 0; i < s->usr.size(); i++) if (s->usr[i].cat == cat) v.push_back(2000 + (int)i);
    return v;
}
std::vector<int> lib_items(const Inst *s) { return s->libgrp == 0 ? bank_list(s, s->libcat) : user_list(s, s->ucat); }
int lib_pages(const Inst *s) { int n = (int)lib_items(s).size(); return n ? (n + 15) / 16 : 1; }
int lib_item(const Inst *s, int slot) {   // slot 1..16 -> code, or -1
    std::vector<int> v = lib_items(s);
    int i = s->libpage * 16 + slot - 1;
    return (slot >= 1 && slot <= 16 && i >= 0 && i < (int)v.size()) ? v[i] : -1;
}
int cur_code(const Inst *s) { return s->src * 1000 + s->idx; }
std::string preset_code(int pr) {   // "A05"
    static const int START[6] = {0, 32, 64, 96, 128, 144};
    int b = pr >= 144 ? 5 : pr >= 128 ? 4 : pr / 32;
    char t[16]; std::snprintf(t, sizeof t, "%c%02d", 'A' + b, pr - START[b] + 1); return t;
}
bool pick_code(Inst *s, int code) {
    int grp = code / 1000, i = code % 1000;
    bool ok = true;
    if (grp == SRC_FACTORY) select_factory(s, i);
    else if (grp == SRC_PIRATE) ok = select_pirate(s, i);
    else if (grp == SRC_USER) ok = select_user(s, i);
    else if (i < HOOVER_N) select_hoover(s, i);
    else ok = false;
    if (ok) after_pick(s);
    return ok;
}
// The whole bank in order (PADS, STABS, SYNTH, BASS, FX, HOOVER): the "preset" param and MPC's PRESET menu
std::vector<int> bank_seq(const Inst *s) {
    std::vector<int> v;
    for (int c = 0; c < NBANK; c++) { auto b = bank_list(s, c); v.insert(v.end(), b.begin(), b.end()); }
    return v;
}
// MPC's PRESET menu: the bank, then every user preset (BASS, FX, STAB, SYNTH). Names come from get_param("preset:<n>"),
// so samples or user presets added to the sounds folder show up without rebuilding the plugin (vst/params.json: 0..MENU_MAX).
int bank_pos(const Inst *s);
const int MENU_MAX = 998;
const char *UCAT_NAME[4] = {"BASS", "FX", "STAB", "SYNTH"};
const char *BANK_NAME[NBANK] = {"PADS", "STABS", "SYNTH", "BASS", "FX", "HOOVER"};
std::vector<int> menu_seq(const Inst *s) {
    std::vector<int> v = bank_seq(s);
    for (int c = 0; c < 4; c++) { auto u = user_list(s, c); v.insert(v.end(), u.begin(), u.end()); }
    if ((int)v.size() > MENU_MAX + 1) v.resize(MENU_MAX + 1);
    return v;
}
std::string title_case(const char *t) {   // "DEEP ORBIT" -> "Deep Orbit", as the menu always showed factory names
    std::string o(t);
    bool start = true;
    for (char &c : o) { c = start ? (char)std::toupper((unsigned char)c) : (char)std::tolower((unsigned char)c); start = !std::isalnum((unsigned char)c); }
    return o;
}
int bank_type(const Inst *s, int code) {   // which BANCO type a bank code is listed under
    for (int c = 0; c < NBANK; c++) for (int x : bank_list(s, c)) if (x == code) return c;
    return -1;
}
std::string menu_name(const Inst *s, int code) {
    int g = code / 1000, i = code % 1000;
    if (g == SRC_USER) return std::string("USER ") + UCAT_NAME[clampi(s->usr[i].cat, 0, 3)] + " - " + s->usr[i].name;
    int c = bank_type(s, code);
    if (c < 0) return "-";
    std::string n = g == SRC_FACTORY || g == SRC_HOOVER ? title_case(code_name(s, code).c_str()) : s->pir[i].name;
    return std::string(BANK_NAME[c]) + " - " + n;
}
int menu_pos(const Inst *s) {
    if (s->mslot >= 0) return s->mslot;
    if (s->src == SRC_USER) {
        std::vector<int> v = menu_seq(s);
        for (size_t i = 0; i < v.size(); i++) if (v[i] == cur_code(s)) return (int)i;
    }
    return bank_pos(s);
}
// Program Change: banks 0-5 by source (see the top of this file); banks 16-23 by slot in MPC's PRESET menu,
// slot = (bank - 16) * 128 + PC, the same numbering as get_param("preset:<n>"). Any other bank acts as bank 5.
// A PC for the sound already playing does nothing, so a clip that sends it on every loop keeps the knob settings.
bool pc_pick(Inst *s, int bank, int pc) {
    int code;
    if (bank >= 16 && bank <= 23) {
        std::vector<int> v = menu_seq(s);
        int slot = (bank - 16) * 128 + pc;
        if (slot >= (int)v.size()) return false;
        code = v[slot];
    }
    else if (bank <= 1) code = SRC_FACTORY * 1000 + bank * 128 + pc;
    else if (bank <= 3) code = SRC_PIRATE * 1000 + (bank - 2) * 128 + pc;
    else if (bank == 4) code = SRC_USER * 1000 + pc;
    else code = SRC_HOOVER * 1000 + pc;
    if (code == cur_code(s)) return true;
    if (!pick_code(s, code)) return false;
    s->mslot = -1;
    return true;
}
// The sound selector's order: the bank, or the user bank when a user preset is selected
std::vector<int> snd_seq(const Inst *s) {
    if (s->src != SRC_USER) return bank_seq(s);
    std::vector<int> v;
    for (int c = 0; c < 4; c++) { auto u = user_list(s, c); v.insert(v.end(), u.begin(), u.end()); }
    return v;
}
// Position in the bank of what is playing (a user preset counts as its source sound)
int bank_pos(const Inst *s) {
    std::vector<int> v = bank_seq(s);
    int code = part_code_of(s->main);
    for (size_t i = 0; i < v.size(); i++) if (v[i] == code) return (int)i;
    return 0;
}
int snd_pos(const Inst *s) {
    std::vector<int> v = snd_seq(s);
    int code = cur_code(s);
    for (size_t i = 0; i < v.size(); i++) if (v[i] == code) return (int)i;
    return 0;
}
void snd_select(Inst *s, int n) {
    std::vector<int> v = snd_seq(s);
    if (v.empty()) return;
    int cur = snd_pos(s), to = clampi(n, 0, (int)v.size() - 1);
    if (to == cur) { s->changed.fetch_or(CH_SND); return; }
    int d = to > cur ? 1 : -1;
    for (int i = to; i >= 0 && i < (int)v.size(); i += d)   // skips a sample that fails to load
        if (pick_code(s, v[i])) return;
}
int layer_pos(const Inst *s, int j) {   // a layer's sound as a position in the bank
    std::vector<int> v = bank_seq(s);
    for (size_t i = 0; i < v.size(); i++) if (v[i] == s->lay[j].code) return (int)i;
    return 0;
}
void layer_select(Inst *s, int j, int n) {
    std::vector<int> v = bank_seq(s);
    if (v.empty()) return;
    int cur = layer_pos(s, j), to = clampi(n, 0, (int)v.size() - 1);
    if (to == cur) return;
    int d = to > cur ? 1 : -1;
    for (int i = to; i >= 0 && i < (int)v.size(); i += d) {
        int before = s->lay[j].code;
        layer_set_code(s, j, v[i]);
        if (s->lay[j].code != before || v[i] == before) return;
    }
}

// On-screen keyboard: 3 octaves from the C of the chord's root. Lists: kw (21 white keys), ka<o> (C#, D#), kc<o> (F#, G#, A#)
int key_semitone(const char *k) {
    static const int WHITE[7] = {0, 2, 4, 5, 7, 9, 11};
    int a = 0, b = 0;
    if (std::sscanf(k, "kw_%d", &a) == 1 && a >= 1 && a <= 21) return (a - 1) / 7 * 12 + WHITE[(a - 1) % 7];
    if (std::sscanf(k, "ka%d_%d", &a, &b) == 2 && a >= 0 && a < 3 && b >= 1 && b <= 2) return a * 12 + (b == 1 ? 1 : 3);
    if (std::sscanf(k, "kc%d_%d", &a, &b) == 2 && a >= 0 && a < 3 && b >= 1 && b <= 3) return a * 12 + 4 + 2 * b;
    return -1;
}
// Notes sounding for the last note-on: the factory voicing, or just the note for a sample or hoover (one note)
rave93::Voicing last_voicing(const Inst *s) {
    if (s->last_play == SRC_FACTORY) return rave93::voicing({s->last_note + s->tune, s->last_preset});
    rave93::Voicing v{};
    v.root = s->last_note;
    v.count = 1;
    v.notes[0] = s->last_note;
    return v;
}

// State (project save): key=value lines, "IR3" first. Older projects: "preset output cutoff ... [drive ref]" numbers.
std::string state_text(const Inst *s) {
    char t[400];
    int n = std::snprintf(t, sizeof t, "IR3\nsrc=%s\nkind=%d\nuser=%d\npreset=%d\ncutoff=%d\nattack=%d\nrelease=%d\nspace=%d\noutput=%d\ntune=%d\nloop=%d\ndrive=%d\n",
                          play_ref(s).c_str(), s->src, s->src == SRC_USER ? s->idx : -1, s->preset, s->cutoff, s->attack, s->release, s->space,
                          s->output, s->tune, s->loop, s->drive);
    return std::string(t, n) + extras_text(s);
}
void state_restore(Inst *s, const char *v) {
    if (!std::strncmp(v, "IR3", 3)) {
        std::map<std::string, std::string> kv;
        for (const char *l = v; *l;) {
            const char *e = std::strchr(l, '\n');
            std::string line(l, e ? e - l : std::strlen(l));
            size_t q = line.find('=');
            if (q != std::string::npos) kv[line.substr(0, q)] = line.substr(q + 1);
            if (!e) break;
            l = e + 1;
        }
        if (!select_ref(s, kv["src"])) select_factory(s, kv_int(kv, "preset", 0, 0, 159));
        s->cutoff = kv_int(kv, "cutoff", 0, -100, 100); s->attack = kv_int(kv, "attack", 0, -100, 100);
        s->release = kv_int(kv, "release", 0, -100, 100); s->space = kv_int(kv, "space", 0, -100, 100);
        s->output = kv_int(kv, "output", 100, 0, 100); s->tune = kv_int(kv, "tune", 0, -24, 24);
        s->loop = kv_int(kv, "loop", 0, 0, 1); s->drive = kv_int(kv, "drive", 0, 0, 100);
        int user = kv_int(kv, "user", -1, -1, 100000);
        if (kv_int(kv, "kind", 0, 0, 3) == SRC_USER && user >= 0 && user < (int)s->usr.size()) { s->src = SRC_USER; s->idx = user; }
        apply_values(s);
        extras_from_kv(s, kv);
        return;
    }
    int a[11] = {0, 100, 0, 0, 0, 0, 0, 0, 0, -1, 0}, used = 0;
    int got = std::sscanf(v, "%d %d %d %d %d %d %d %d %d %d %d %n", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7], &a[8], &a[9], &a[10], &used);
    if (got == 11) s->drive = clampi(a[10], 0, 100);
    else { s->drive = 0; a[10] = 0; used = 0; got = std::sscanf(v, "%d %d %d %d %d %d %d %d %d %d %n", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7], &a[8], &a[9], &used); }
    if (got >= 6) {
        select_factory(s, a[0]);
        s->output = clampi(a[1], 0, 100);
        s->cutoff = clampi(a[2], -100, 100); s->attack = clampi(a[3], -100, 100);
        s->release = clampi(a[4], -100, 100); s->space = clampi(a[5], -100, 100);
        if (got >= 10) {
            s->tune = clampi(a[6], -24, 24); s->loop = a[7] ? 1 : 0;
            std::string ref = used > 0 ? std::string(v + used) : "";
            if (a[8] != SRC_FACTORY && select_ref(s, ref) && a[8] == SRC_USER && a[9] >= 0 && a[9] < (int)s->usr.size()) {
                s->src = SRC_USER;
                s->idx = a[9];
            }
        }
        apply_values(s);
    }
}

// "lb_level" -> layer 0, "level"
bool layer_key(const char *k, int &j, const char *&rest) {
    if ((k[0] == 'l') && (k[1] == 'b' || k[1] == 'c') && k[2] == '_') { j = k[1] == 'c'; rest = k + 3; return true; }
    return false;
}

void set_param(void *p, const char *k, const char *v) {
    Inst *s = static_cast<Inst *>(p);
    if (!std::strcmp(k, "state")) { state_restore(s, v); return; }
    int n = (int)std::strtol(v, nullptr, 10);
    if (!std::strncmp(k, "lib_", 4)) {                     // a library tile: a tap selects (ignore the 0 echo)
        int code = lib_item(s, std::atoi(k + 4));
        if (n != 0 && code >= 0) pick_code(s, code);
        return;
    }
    if (!std::strncmp(k, "stp_", 4)) {   // a chopper step tile: a tap selects the step and turns it off, or back on at its last level
        int i = std::atoi(k + 4) - 1;
        if (n != 0 && i >= 0 && i < 16) {
            s->csel = i;
            if (s->steps[i] > 0) { s->smem[i] = s->steps[i]; s->steps[i] = 0; }
            else s->steps[i] = s->smem[i] > 0 ? s->smem[i] : 100;
            s->changed.fetch_or(CH_STEP);
        }
        return;
    }
    if (!std::strcmp(k, "cstep")) { s->csel = clampi(n, 1, 16) - 1; s->changed.fetch_or(1ull << 16); return; }
    if (!std::strcmp(k, "clevel")) {   // level of the selected step; 0 = off
        int v = clampi(n, 0, 100);
        s->steps[s->csel] = v; if (v > 0) s->smem[s->csel] = v;
        return;
    }
    int j;
    const char *r;
    if (layer_key(k, j, r)) {
        if (!HAS_LAYERS) return;
        Layer &L = s->lay[j];
        if (!std::strcmp(r, "on")) L.on = n ? 1 : 0;
        else if (!std::strcmp(r, "snd")) layer_select(s, j, n);
        else if (!std::strcmp(r, "level")) L.level = clampi(n, 0, 100);
        else if (!std::strcmp(r, "pan")) L.pan = clampi(n, -100, 100);
        else if (!std::strcmp(r, "tune")) { L.tune = clampi(n, -24, 24); layer_apply(s, j); }
        else if (!std::strcmp(r, "lo")) L.lo = clampi(n, 0, 127);
        else if (!std::strcmp(r, "hi")) L.hi = clampi(n, 0, 127);
        return;
    }
    if (!std::strcmp(k, "save")) { if (n) save_user(s); return; }
    if (!std::strcmp(k, "snd")) { snd_select(s, n); return; }   // sound selector (data wheel / Q-Link 1)
    if (!std::strcmp(k, "libpg_prev")) { if (n && s->libpage > 0) s->libpage--; return; }
    if (!std::strcmp(k, "libpg_next")) { if (n && s->libpage + 1 < lib_pages(s)) s->libpage++; return; }
    if (!std::strcmp(k, "libgrp")) { int g = clampi(n, 0, 1); if (g != s->libgrp) { s->libgrp = g; s->libpage = 0; } return; }
    if (!std::strcmp(k, "libcat")) { int c = clampi(n, 0, NBANK - 1); if (c != s->libcat) { s->libcat = c; s->libpage = 0; } return; }
    if (!std::strcmp(k, "pcat")) { int c = clampi(n, 0, 3); if (c != s->pcat) { s->pcat = c; s->libpage = 0; } return; }
    if (!std::strcmp(k, "ucat")) { int c = clampi(n, 0, 3); if (c != s->ucat) { s->ucat = c; s->libpage = 0; } return; }
    if (!std::strcmp(k, "libpage")) { s->libpage = clampi(n, 0, lib_pages(s) - 1); return; }
    if (!std::strcmp(k, "savecat")) { s->savecat = clampi(n, 0, 3); return; }
    if (!std::strcmp(k, "keys")) { s->keys = clampi(n, 0, 1); return; }
    if (!std::strcmp(k, "chop")) { s->chop = clampi(n, 0, 100); return; }
    if (!std::strcmp(k, "cdiv")) { s->cdiv = clampi(n, 0, 5); return; }
    if (!std::strcmp(k, "swing")) { s->swing = clampi(n, 0, 70); return; }
    if (!std::strcmp(k, "cgate")) { s->cgate = clampi(n, 5, 100); return; }
    if (!std::strcmp(k, "cpat")) {                         // a pattern preset loads its 16 steps
        int c = clampi(n, 0, CHOP_PATTERNS - 1);
        if (c != s->cpat) { s->cpat = c; for (int i = 0; i < 16; i++) { s->steps[i] = CPAT[c][i]; s->smem[i] = 100; } s->changed.fetch_or(CH_STEP); }
        return;
    }
    if (!std::strcmp(k, "preset")) {   // MPC's PRESET menu: position in the bank + user presets (past the end: the last one)
        std::vector<int> v = menu_seq(s);
        if (!v.empty()) {
            int slot = clampi(n, 0, MENU_MAX), i = std::min(slot, (int)v.size() - 1);   // past the end: the last sound
            if (v[i] != cur_code(s)) pick_code(s, v[i]);
            s->mslot = slot >= (int)v.size() ? slot : -1;
            s->changed.fetch_and(~(uint64_t)CH_PRESET);
        }
        return;
    }
    if (!std::strcmp(k, "output")) s->output = clampi(n, 0, 100);
    else if (!std::strcmp(k, "cutoff")) s->cutoff = clampi(n, -100, 100);
    else if (!std::strcmp(k, "attack")) s->attack = clampi(n, -100, 100);
    else if (!std::strcmp(k, "release")) s->release = clampi(n, -100, 100);
    else if (!std::strcmp(k, "space")) s->space = clampi(n, -100, 100);
    else if (!std::strcmp(k, "tune")) s->tune = clampi(n, -24, 24);
    else if (!std::strcmp(k, "loop")) s->loop = n ? 1 : 0;
    else if (!std::strcmp(k, "drive")) { s->drive = clampi(n, 0, 100); return; }
    else return;
    apply_values(s);
}

const char *NOTE[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
const char *GROUP[] = {"", "ATMOSPHERIC PAD", "RAVE STAB", "ANALOG CHORD", "ANALOG BASS"};
std::string pitch(int n) { return std::string(NOTE[rave93::pitch_class(n)]) + std::to_string(rave93::pitch_octave(n)); }
int base_of(const Inst *s, const std::string &k) {   // the starting value the knob's offset moves from
    int i = k == "attack" ? 0 : k == "release" ? 1 : k == "cutoff" ? 2 : 3;
    if (s->main.play == SRC_PIRATE) return CAT_BASE[s->pir[s->main.pidx].cat][i];
    if (s->main.play == SRC_HOOVER) return (int)std::lround(s->main.mbase[i == 2 ? mutator::Cutoff : mutator::Chorus]);
    const auto &c = rave93::catalog[s->preset];
    return i == 0 ? c.attack : i == 1 ? c.release : i == 2 ? c.cutoff : c.space;
}
int count_cat(const Inst *s, int grp, int cat) {
    int n = 0;
    if (grp == 1) { for (auto &x : s->pir) n += x.cat == cat; }
    else for (auto &x : s->usr) n += x.cat == cat;
    return n;
}

int get_param(void *p, const char *k, char *b, int n) {
    Inst *s = static_cast<Inst *>(p);
    if (!std::strcmp(k, "libgrp")) return std::snprintf(b, n, "%d", s->libgrp);
    if (!std::strcmp(k, "libcat")) return std::snprintf(b, n, "%d", s->libcat);
    if (!std::strcmp(k, "pcat")) return std::snprintf(b, n, "%d", s->pcat);
    if (!std::strcmp(k, "ucat")) return std::snprintf(b, n, "%d", s->ucat);
    if (!std::strcmp(k, "savecat")) return std::snprintf(b, n, "%d", s->savecat);
    if (!std::strcmp(k, "keys")) return std::snprintf(b, n, "%d", s->keys);
    if (!std::strcmp(k, "libpage")) return std::snprintf(b, n, "%d", s->libpage);
    if (!std::strcmp(k, "libpinfo")) {
        int items = (int)lib_items(s).size();
        if (!items) return std::snprintf(b, n, "%s", s->libgrp == 1 ? TR("VACIO: usa GUARDAR", "EMPTY: use SAVE") : TR("SIN SONIDOS", "NO SOUNDS"));
        return std::snprintf(b, n, TR("PAG %d / %d   (%d)", "PAGE %d / %d   (%d)"), s->libpage + 1, lib_pages(s), items);
    }
    {
        size_t L = std::strlen(k);
        bool on = L > 3 && !std::strcmp(k + L - 3, "_on");
        std::string base(k, on ? L - 3 : L);
        if (!std::strncmp(base.c_str(), "lib_", 4)) {
            int code = lib_item(s, std::atoi(base.c_str() + 4));
            if (on) return std::snprintf(b, n, "%d", code >= 0 && code == cur_code(s) ? 1 : 0);
            if (code < 0) return std::snprintf(b, n, " ");
            int g = code / 1000, i = code % 1000;
            if (g == SRC_FACTORY) return std::snprintf(b, n, "%s  %s", preset_code(i).c_str(), rave93::catalog[i].name);
            if (g == SRC_HOOVER) return std::snprintf(b, n, "H%02d  %s", i + 1, mutator::factoryNames[i]);
            return std::snprintf(b, n, "%s", code_name(s, code).c_str());
        }
        if (!std::strncmp(base.c_str(), "stp_", 4)) {
            int i = std::atoi(base.c_str() + 4) - 1;
            if (i < 0 || i > 15) return std::snprintf(b, n, " ");
            if (on) return std::snprintf(b, n, "%d", s->steps[i] > 0 ? 1 : 0);
            // tile text: step number, its level when it is not full, and a marker on the selected step
            if (s->steps[i] <= 0) return std::snprintf(b, n, i == s->csel ? "[%d]" : "%d", i + 1);
            if (s->steps[i] >= 100) return std::snprintf(b, n, i == s->csel ? "[%d]" : "%d", i + 1);
            return std::snprintf(b, n, i == s->csel ? "[%d] %d" : "%d %d", i + 1, s->steps[i]);
        }
        int semi = key_semitone(base.c_str());
        if (semi >= 0) {
            int lit = 0, note = -1;
            if (s->last_note >= 0) {
                rave93::Voicing v = last_voicing(s);
                note = v.root / 12 * 12 + semi;
                if (note == s->last_note) lit = 1;
                for (int i = 0; i < v.count; i++) if (v.notes[i] == note) lit = 1;
            }
            if (on) return std::snprintf(b, n, "%d", lit);
            return std::snprintf(b, n, "%s", lit ? pitch(note).c_str() : " ");
        }
    }
    int j;
    const char *r;
    if (layer_key(k, j, r)) {
        const Layer &L = s->lay[j];
        if (!std::strcmp(r, "on")) return std::snprintf(b, n, "%d", L.on);
        if (!std::strcmp(r, "snd")) return std::snprintf(b, n, "%d", layer_pos(s, j));
        if (!std::strcmp(r, "level")) return std::snprintf(b, n, "%d", L.level);
        if (!std::strcmp(r, "pan")) return std::snprintf(b, n, "%d", L.pan);
        if (!std::strcmp(r, "tune")) return std::snprintf(b, n, "%d", L.tune);
        if (!std::strcmp(r, "lo")) return std::snprintf(b, n, "%d", L.lo);
        if (!std::strcmp(r, "hi")) return std::snprintf(b, n, "%d", L.hi);
        if (!std::strcmp(r, "name")) {
            int c = bank_type(s, L.code);
            return std::snprintf(b, n, "%s%s%s", c >= 0 ? BANK_NAME[c] : "", c >= 0 ? "  " : "", code_name(s, L.code).c_str());
        }
        if (!std::strcmp(r, "level_v")) return std::snprintf(b, n, "%d%%", L.level);
        if (!std::strcmp(r, "pan_v")) return L.pan == 0 ? std::snprintf(b, n, "C") : std::snprintf(b, n, "%s%d", L.pan < 0 ? "L" : "R", std::abs(L.pan));
        if (!std::strcmp(r, "tune_v")) return std::snprintf(b, n, "%+d st", L.tune);
        if (!std::strcmp(r, "lo_v")) return std::snprintf(b, n, "%s", pitch(L.lo).c_str());
        if (!std::strcmp(r, "hi_v")) return std::snprintf(b, n, "%s", pitch(L.hi).c_str());
        return 0;
    }
    if (!std::strcmp(k, "chop")) return std::snprintf(b, n, "%d", s->chop);
    if (!std::strcmp(k, "cdiv")) return std::snprintf(b, n, "%d", s->cdiv);
    if (!std::strcmp(k, "swing")) return std::snprintf(b, n, "%d", s->swing);
    if (!std::strcmp(k, "cgate")) return std::snprintf(b, n, "%d", s->cgate);
    if (!std::strcmp(k, "cpat")) return std::snprintf(b, n, "%d", s->cpat);
    if (!std::strcmp(k, "chop_v")) return s->chop ? std::snprintf(b, n, "%d%%", s->chop) : std::snprintf(b, n, "OFF");
    if (!std::strcmp(k, "swing_v")) return std::snprintf(b, n, "%d%%", s->swing);
    if (!std::strcmp(k, "cgate_v")) return std::snprintf(b, n, "%d%%", s->cgate);
    if (!std::strcmp(k, "cstep")) return std::snprintf(b, n, "%d", s->csel + 1);
    if (!std::strcmp(k, "clevel")) return std::snprintf(b, n, "%d", s->steps[s->csel]);
    if (!std::strcmp(k, "cstep_v")) return std::snprintf(b, n, TR("PASO %d", "STEP %d"), s->csel + 1);
    if (!std::strcmp(k, "clevel_v")) return s->steps[s->csel] > 0 ? std::snprintf(b, n, "%d%%", s->steps[s->csel]) : std::snprintf(b, n, "OFF");
    if (!std::strcmp(k, "cinfo")) {
        if (!s->chop) return std::snprintf(b, n, TR("CHOPPER APAGADO: sube CHOP", "CHOPPER OFF: turn up CHOP"));
        return std::snprintf(b, n, TR("%s   %.0f BPM   %s   PASO %d", "%s   %.0f BPM   %s   STEP %d"), mutator::divisionNames[clampi(s->cdiv, 0, 5)], s->bpm,
                             s->playing ? "SYNC" : TR("CON LA NOTA", "FROM NOTE"), chop_step(s) + 1);
    }
    if (!std::strcmp(k, "kbrange")) {
        if (s->last_note < 0) return std::snprintf(b, n, "-");
        int c = last_voicing(s).root / 12 * 12;
        return std::snprintf(b, n, "%s - %s", pitch(c).c_str(), pitch(c + 35).c_str());
    }
    if (!std::strcmp(k, "pname")) return std::snprintf(b, n, "%s", sound_name(s).c_str());
    if (!std::strcmp(k, "pinfo")) {
        if (s->src == SRC_PIRATE) {
            const Sample &x = s->pir[s->idx];
            int pos = 0;
            for (int i = 0; i < s->idx; i++) pos += s->pir[i].cat == x.cat;
            return std::snprintf(b, n, TR("BANCO %s  (PIRATE)  %03d / %03d", "BANK %s  (SAMPLES)  %03d / %03d"), CAT[x.cat], pos + 1, count_cat(s, 1, x.cat));
        }
        if (s->src == SRC_USER) {
            const UserPreset &u = s->usr[s->idx];
            int pos = 0;
            for (int i = 0; i < s->idx; i++) pos += s->usr[i].cat == u.cat;
            return std::snprintf(b, n, TR("USUARIO %s  %03d / %03d", "USER %s  %03d / %03d"), CAT[u.cat], pos + 1, count_cat(s, 2, u.cat));
        }
        if (s->src == SRC_HOOVER) return std::snprintf(b, n, "HOOVER (MUTATOR)  %02d / %02d", s->idx + 1, HOOVER_N);
        const auto &c = rave93::catalog[s->preset];
        return std::snprintf(b, n, "%s  %03d / 160", GROUP[c.group >= 1 && c.group <= 4 ? c.group : 0], s->preset + 1);
    }
    if (!std::strcmp(k, "savemsg")) return std::snprintf(b, n, "%s", s->msg.c_str());
    if (!std::strcmp(k, "chord") || !std::strcmp(k, "notes")) {
        if (s->last_note < 0) return std::snprintf(b, n, "%s", k[0] == 'c' ? "PLAY A NOTE" : "-");
        rave93::Voicing v = last_voicing(s);
        if (k[0] == 'c') {
            if (s->last_play == SRC_HOOVER) return std::snprintf(b, n, "%s  HOOVER", pitch(s->last_note).c_str());
            if (s->last_play != SRC_FACTORY) return std::snprintf(b, n, "%s  SAMPLE", pitch(s->last_note).c_str());
            return std::snprintf(b, n, "%s  %s %s", pitch(s->last_note).c_str(), NOTE[rave93::pitch_class(v.root)],
                                 rave93::catalog[s->last_preset].quality);
        }
        std::string t;
        for (int i = 0; i < v.count; i++) { if (i) t += "  "; t += pitch(v.notes[i]); }
        return std::snprintf(b, n, "%s", t.c_str());
    }
    if (!std::strcmp(k, "cutoff_v") || !std::strcmp(k, "attack_v") || !std::strcmp(k, "release_v") || !std::strcmp(k, "space_v")) {
        std::string key(k, std::strlen(k) - 2);
        int off = key == "cutoff" ? s->cutoff : key == "attack" ? s->attack : key == "release" ? s->release : s->space;
        if (s->main.play == SRC_HOOVER && (key == "attack" || key == "release")) {   // hoover times in ms
            mutator::Params q = hoover_params(s->main.mbase, s->cutoff, s->attack, s->release, s->space);
            return std::snprintf(b, n, "%d ms", (int)std::lround(q[key == "attack" ? mutator::Attack : mutator::Release]));
        }
        int base = base_of(s, key);
        return std::snprintf(b, n, "%d / %d", clampi(base + off, 0, 100), base);
    }
    if (!std::strcmp(k, "tune_v")) {
        if (s->main.play == SRC_PIRATE) return std::snprintf(b, n, "%+d st  (%s)", s->tune, pitch(s->pir[s->main.pidx].root).c_str());
        return std::snprintf(b, n, "%+d st", s->tune);
    }
    if (!std::strcmp(k, "output_v")) return std::snprintf(b, n, "%d%%", s->output);
    if (!std::strcmp(k, "state")) return std::snprintf(b, n, "%s", state_text(s).c_str());
    if (!std::strcmp(k, "preset")) return std::snprintf(b, n, "%d", menu_pos(s));
    if (!std::strncmp(k, "preset:", 7)) {   // a PRESET menu entry's name, without loading it
        std::vector<int> v = menu_seq(s);
        int i = std::atoi(k + 7);
        return std::snprintf(b, n, "%s", i >= 0 && i < (int)v.size() ? menu_name(s, v[i]).c_str() : "-");
    }
    if (!std::strcmp(k, "output")) return std::snprintf(b, n, "%d", s->output);
    if (!std::strcmp(k, "cutoff")) return std::snprintf(b, n, "%d", s->cutoff);
    if (!std::strcmp(k, "attack")) return std::snprintf(b, n, "%d", s->attack);
    if (!std::strcmp(k, "release")) return std::snprintf(b, n, "%d", s->release);
    if (!std::strcmp(k, "space")) return std::snprintf(b, n, "%d", s->space);
    if (!std::strcmp(k, "tune")) return std::snprintf(b, n, "%d", s->tune);
    if (!std::strcmp(k, "snd")) return std::snprintf(b, n, "%d", snd_pos(s));
    if (!std::strcmp(k, "drive")) return std::snprintf(b, n, "%d", s->drive);
    if (!std::strcmp(k, "drive_v")) return std::snprintf(b, n, "%d%%", s->drive);
    if (!std::strcmp(k, "loop")) return std::snprintf(b, n, "%d", s->loop);
    return 0;
}

int16_t to16(float x) {
    float y = x * 32767.0f;
    if (y > 32767.0f) y = 32767.0f;
    if (y < -32767.0f) y = -32767.0f;
    return (int16_t)y;
}
float soft_peak(float x) {   // multi-layer mixes: gentle limit above 0.95 (as RAVE 93 Native's layer mixer)
    if (std::fabs(x) <= 0.95f) return x;
    return std::copysign(0.95f + 0.05f * std::tanh((std::fabs(x) - 0.95f) / 0.05f), x);
}

// Host song position, once per block (vst.json HAS_SONG_POS): the chopper follows the song while it plays
void song_pos(void *p, double ppq, double bpm, int playing, int frames) {
    (void)frames;
    Inst *s = static_cast<Inst *>(p);
    if (bpm >= 20 && bpm <= 400) s->bpm = bpm;   // the chopper always runs at the host tempo
    // Locked to the song while it plays. An instance whose own track is idle can report "stopped" while the song runs
    // (docs/MIDI_TIMING.md), so a position that moves counts as playing too.
    bool moving = ppq >= 0 && s->last_ppq >= 0 && std::fabs(ppq - s->last_ppq) > 1e-6;
    s->playing = ppq >= 0 && (playing || moving);
    if (s->playing) s->beat = ppq;
    s->last_ppq = ppq;
}

void render(void *p, int16_t *out, int frames) {
    Inst *s = static_cast<Inst *>(p);
    const float coef = 0.01f;
    while (frames > 0) {
        int f = frames > 128 ? 128 : frames;
        float *l = s->buf[0], *r = s->buf[1];
        std::memset(l, 0, sizeof(float) * f);
        std::memset(r, 0, sizeof(float) * f);
        part_render(s->main, l, r, s->tmp[0], s->tmp[1], f, s->output / 100.0f);
        // layers B and C, with level, balance and on/off ramps
        int active = 1;
        float extra[2][128];
        for (int j = 0; j < 2; j++) {
            Layer &L = s->lay[j];
            float want = L.on ? L.level / 100.0f : 0.0f;
            if (L.on) active++;
            if (want == 0 && L.gain < 1e-4f) {
                L.gain = 0;
                if (L.part.mut_tail > 0 || L.part.mut.activeVoices() > 0) { part_cut_mut(L.part); L.part.mut_tail = 0; L.part.mut.reset(); }
                continue;
            }
            std::memset(extra[0], 0, sizeof(float) * f);
            std::memset(extra[1], 0, sizeof(float) * f);
            part_render(L.part, extra[0], extra[1], s->tmp[0], s->tmp[1], f, 1.0f);
            float pl = L.pan > 0 ? 1 - L.pan / 100.0f : 1, pr = L.pan < 0 ? 1 + L.pan / 100.0f : 1;
            for (int i = 0; i < f; i++) {
                L.gain += (want - L.gain) * coef;
                l[i] += extra[0][i] * L.gain * pl;
                r[i] += extra[1][i] * L.gain * pr;
            }
        }
        float mix_want = 1.0f / std::sqrt((float)active);
        bool limit = active > 1 || s->mix_gain < 0.999f;
        for (int i = 0; i < f; i++) {
            s->mix_gain += (mix_want - s->mix_gain) * coef;
            if (limit) { l[i] = soft_peak(l[i] * s->mix_gain); r[i] = soft_peak(r[i] * s->mix_gain); }
        }
        if (s->drive > 0) {   // DRIVE: asymmetric tanh overdrive, gain up to x41, level kept roughly constant
            float d = s->drive / 100.0f, g = 1.0f + 40.0f * d * d, bias = 0.15f * d, off = std::tanh(bias);
            float mix = d < 0.1f ? d * 10.0f : 1.0f, comp = 0.9f / std::sqrt(g);
            for (int c = 0; c < 2; c++)
                for (int i = 0; i < f; i++) {
                    float x = s->buf[c][i], y = (std::tanh(g * x + bias) - off) * comp;
                    s->buf[c][i] = x + (y - x) * mix;
                }
        }
        // CHOPPER: tempo-synced 16-step gate on the whole mix; its clock runs on while the song is stopped
        double step = s->bpm / (60.0 * SR);
        if (s->chop > 0 || s->chop_gain < 0.9999f) {
            float depth = s->chop / 100.0f;
            for (int i = 0; i < f; i++) {
                float want = (1 - depth) + depth * chop_level(s);
                s->chop_gain += s->gate_coef * (want - s->chop_gain);
                l[i] *= s->chop_gain; r[i] *= s->chop_gain;
                s->beat += step;
            }
        } else s->beat += step * f;
        if (!s->playing && s->beat > 1e6) s->beat = std::fmod(s->beat, 16.0);
        for (int i = 0; i < f; i++) { out[2 * i] = to16(l[i]); out[2 * i + 1] = to16(r[i]); }
        out += 2 * f;
        frames -= f;
    }
}

const mpc_engine_t ENGINE = {create, destroy, midi, set_param, get_param, render, nullptr, song_pos};
}  // namespace

extern "C" const mpc_engine_t *mpc_engine(void) { return &ENGINE; }

// Values the engine changed itself (Program Change, a library pick, a user preset): one key per call, so the Force screen follows.
extern "C" int mpc_engine_changed(void *inst, char *key, int len) {
    Inst *s = static_cast<Inst *>(inst);
    uint64_t c = s->changed.load();
    for (int i = 0; i < NCH; i++)
        if (c & (1ull << i)) { s->changed.fetch_and(~(1ull << i)); std::snprintf(key, len, "%s", CH_KEY[i]); return 1; }
    return 0;
}
