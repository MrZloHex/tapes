/* Text measuring without a window (a software renderer on a surface): ui_wrap, which measures each
 * line once as it grows, breaks exactly where the old way did (the line measured again from its
 * start before every character), in every style, at several scales, in plain, semibold, mono,
 * spaced and uppercase fonts, on English, Russian, long words, forced breaks and stray bytes, at
 * many widths; and the kerning cache gives what a cold one does, also after many pairs pushed
 * others out. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "font.h"
#include "theme.h"
#include "ui.h"
#include "utf8.h"
#include "testutil.h"

/* The old ui_wrap, as it was: the reference. */
static int old_wrap(ui *u, ui_font f, const char *s, float maxw, ui_span *lines, int max)
{
    int count = 0, n = s ? (int)strlen(s) : 0, i = 0;
    while (i < n) {
        int start = i, last_space = -1, j = i;
        while (j < n && s[j] != '\n') {
            int nx = utf8_next(s, n, j);
            if (ui_strn_w(u, f, s + start, nx - start) > maxw && j > start) break;
            if (s[j] == ' ') last_space = j;
            j = nx;
        }
        int end = j, next = j;
        if (j < n && s[j] == '\n') next = j + 1;
        else if (j < n) {
            if (last_space > start) {
                end = last_space;
                next = last_space + 1;
            }
        }
        if (count < max) lines[count] = (ui_span){ start, end - start };
        count++;
        i = next;
        if (j >= n) break;
    }
    return count;
}

static const char *TEXTS[] = {
    "",
    "a",
    " ",
    "   leading and trailing spaces   ",
    "The quick brown fox jumps over the lazy dog, and then it naps by the fire for a while.",
    "AVAWAYTo Ta Te Yo LT P. F, V. W; kerning pairs: AV WA Ty Vo Yo We Te.",
    "\xD0\x91\xD0\xB0\xD0\xB1\xD1\x83\xD1\x88\xD0\xBA\xD0\xB0 \xD1\x80\xD0\xB0\xD1\x81\xD1\x81\xD0\xBA\xD0\xB0\xD0\xB7"
    "\xD1\x8B\xD0\xB2\xD0\xB0\xD0\xBB\xD0\xB0, \xD0\xBA\xD0\xB0\xD0\xBA \xD0\xBC\xD1\x8B \xD0\xB5\xD0\xB7\xD0\xB4\xD0\xB8"
    "\xD0\xBB\xD0\xB8 \xD0\xBD\xD0\xB0 \xD0\xB4\xD0\xB0\xD1\x87\xD1\x83 \xD0\xB2\xD0\xB5\xD1\x81\xD0\xBD\xD0\xBE\xD0\xB9"
    " \xD0\xB8 \xD0\xBF\xD0\xB8\xD0\xBB\xD0\xB8 \xD1\x87\xD0\xB0\xD0\xB9.",
    "\xD0\xA1\xD0\xB2\xD0\xB5\xD1\x80\xD1\x85\xD1\x8A\xD0\xB5\xD1\x81\xD1\x82\xD0\xB5\xD1\x81\xD1\x82\xD0\xB2\xD0\xB5"
    "\xD0\xBD\xD0\xBD\xD0\xBE\xD0\xB4\xD0\xBE\xD1\x81\xD1\x82\xD1\x83\xD0\xBF\xD0\xBD\xD1\x8B\xD0\xB9 mixed "
    "\xD1\x82\xD0\xB5\xD0\xBA\xD1\x81\xD1\x82 with English words \xC2\xB7 and a dot \xE2\x80\xA6",
    "Supercalifragilisticexpialidociousandthensomemorelettersuntilitisverylongindeed and a short tail",
    "line one\nline two is a little longer\n\nafter an empty one\n",
    "\n\n\n",
    "double  spaces  between   words and a tab\there",
    "bad bytes \xFF\xFE in the \xC3 middle \xE2\x82 and an overlong \xC0\xAF and the end \xF0\x9F",
    "emoji and arrows \xE2\x86\x92 \xE2\x9C\x93 \xF0\x9F\x8E\xB5 and a check \xE2\x9C\x94 there",
    "numbers 0123456789 00:12:34 -12.5 dB 48 kHz 24 bit 1,234,567",
};

static int same(const ui_span *a, int na, const ui_span *b, int nb)
{
    if (na != nb) return 0;
    for (int i = 0; i < na && i < 256; i++)
        if (a[i].start != b[i].start || a[i].len != b[i].len) return 0;
    return 1;
}

int main(void)
{
    if (!SDL_Init(0)) {
        printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Surface *sf = SDL_CreateSurface(64, 64, SDL_PIXELFORMAT_ARGB8888);
    SDL_Renderer *r = sf ? SDL_CreateSoftwareRenderer(sf) : NULL;
    fonts *fo = r ? fonts_create(r) : NULL;
    CHECK(fo != NULL);
    if (!fo) TEST_DONE();

    /* a long text (over the 511 bytes an uppercase measure takes) */
    char *longtext = malloc(4096);
    longtext[0] = 0;
    while (strlen(longtext) < 3000)
        strcat(longtext, "words and \xD1\x81\xD0\xBB\xD0\xBE\xD0\xB2\xD0\xB0 of varied length, unbroken"
                         "runsofletterswithoutanyspace too ");
    char *nospace = malloc(1200);
    for (int i = 0; i < 1100; i++) nospace[i] = (char)('a' + i % 26);
    nospace[1100] = 0;

    ui u;
    ui_init(&u, r, fo, STYLE_DEFAULT);
    static const float scales[] = { 1.0f, 1.25f, 1.6f, 2.0f };
    int compared = 0, wrapped = 0;
    for (int st = 0; st < STYLE_COUNT; st++) {
        ui_set_style(&u, st);
        for (size_t sc = 0; sc < sizeof scales / sizeof *scales; sc++) {
            ui_begin(&u, scales[sc], 800, 600, 0);
            ui_font fs[] = { ui_body(&u), ui_f(T_SANS, 11), ui_f(T_SEMI, 14), ui_f(T_MONO, 12), ui_label_font(&u),
                             { T_SANS, 1, 10, 0.08f }, { T_SEMI, 0, 13, 0.02f }, ui_f(T_LCD, 16) };
            for (size_t fi = 0; fi < sizeof fs / sizeof *fs; fi++) {
                for (size_t ti = 0; ti < sizeof TEXTS / sizeof *TEXTS + 2; ti++) {
                    const char *t = ti < sizeof TEXTS / sizeof *TEXTS ? TEXTS[ti]
                                  : ti == sizeof TEXTS / sizeof *TEXTS ? longtext : nospace;
                    for (float w = 1; w < 900; w = w < 40 ? w + 3.5f : w * 1.13f) {
                        ui_span a[256], b[256];
                        int na = ui_wrap(&u, fs[fi], t, w, a, 256), nb = old_wrap(&u, fs[fi], t, w, b, 256);
                        compared++;
                        wrapped += na > 1;
                        if (!same(a, na, b, nb)) {
                            g_failures++;
                            printf("FAIL style %d scale %.2f font %u/%g/%u text %u width %.1f: %d lines, %d before\n", st,
                                   scales[sc], fs[fi].role, fs[fi].px, fs[fi].upper, (unsigned)ti, w, na, nb);
                        }
                        /* the count alone (lines NULL) is the same */
                        CHECK(ui_wrap(&u, fs[fi], t, w, NULL, 0) == na);
                    }
                }
            }
        }
    }
    printf("%d wraps compared (%d of them over more than one line)\n", compared, wrapped);
    CHECK(wrapped > compared / 3);

    /* kerning: measured with a cold cache, then warm, then after many other pairs went through it */
    fonts *cold = fonts_create(r);
    CHECK(cold != NULL);
    if (cold) {
        float w0[sizeof TEXTS / sizeof *TEXTS][FACE_COUNT];
        for (size_t ti = 0; ti < sizeof TEXTS / sizeof *TEXTS; ti++)
            for (int fc = 0; fc < FACE_COUNT; fc++) w0[ti][fc] = fonts_width(cold, fc, 17, 0, TEXTS[ti], -1);
        int ok = 1;
        for (int pass = 0; pass < 2; pass++) {
            for (size_t ti = 0; ti < sizeof TEXTS / sizeof *TEXTS; ti++)
                for (int fc = 0; fc < FACE_COUNT; fc++)
                    if (fonts_width(cold, fc, 17, 0, TEXTS[ti], -1) != w0[ti][fc]) ok = 0;
            /* every pair of Latin and Cyrillic letters in every face: far more than the cache keeps */
            char pair[8];
            for (int fc = 0; fc < FACE_COUNT; fc++)
                for (uint32_t x = 0x41; x < 0x450; x += (x == 0x7A ? 0x410 - 0x7A : 1))
                    for (uint32_t y = 0x41; y < 0x7B; y++) {
                        int k = utf8_encode(x, pair);
                        k += utf8_encode(y, pair + k);
                        fonts_width(cold, fc, 17, 0, pair, k);
                    }
        }
        CHECK(ok);
        /* a width measured in pieces (fonts_run) is the width of the whole */
        for (size_t ti = 0; ti < sizeof TEXTS / sizeof *TEXTS; ti++) {
            const char *t = TEXTS[ti];
            int n = (int)strlen(t);
            fonts_run run;
            fonts_run_init(&run);
            float w = 0;
            for (int i = 0; i < n;) {
                int nx = utf8_next(t, n, i);
                nx = utf8_next(t, n, nx);           /* two characters at a time */
                w = fonts_run_add(cold, FACE_INTER, 15, 0.3f, &run, t + i, nx - i);
                i = nx;
            }
            CHECK(w == fonts_width(cold, FACE_INTER, 15, 0.3f, t, n));
        }
        fonts_destroy(cold);
    }

    free(longtext);
    free(nospace);
    ui_free(&u);
    fonts_destroy(fo);
    SDL_DestroyRenderer(r);
    SDL_DestroySurface(sf);
    SDL_Quit();
    TEST_DONE();
}
