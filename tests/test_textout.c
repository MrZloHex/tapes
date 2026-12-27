/* What an export writes beside the sound: plain text, SRT and VTT from a transcript's segments, and
 * the file names from the pattern ("{n} - {title}" gives the names exports always had). Many notes
 * as one document (TXT, Markdown, RTF, one SRT timeline) and its name; the titles a text proposes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "textout.h"
#include "testutil.h"

static void test_texts(void)
{
    lib_segment v[3] = {
        { 1200, 3400, "Hello there.", NULL },
        { 3723456, 3725000, "An hour --> later", NULL },
        { 3726000, 0, "no end\n\nsecond line", NULL },          /* no end: until 2 s later; no empty line */
    };
    char *t = textout_txt(v, 3);
    CHECK(t && !strcmp(t, "00:01  Hello there.\n62:03  An hour --> later\n62:06  no end\n\nsecond line\n"));
    free(t);
    char *s = textout_srt(v, 3);
    CHECK(s && !strcmp(s, "1\n00:00:01,200 --> 00:00:03,400\nHello there.\n\n"
                          "2\n01:02:03,456 --> 01:02:05,000\nAn hour --> later\n\n"
                          "3\n01:02:06,000 --> 01:02:08,000\nno end\nsecond line\n\n"));
    free(s);
    char *w = textout_vtt(v, 3);
    CHECK(w && !strcmp(w, "WEBVTT\n\n00:00:01.200 --> 00:00:03.400\nHello there.\n\n"
                          "01:02:03.456 --> 01:02:05.000\nAn hour --&gt; later\n\n"
                          "01:02:06.000 --> 01:02:08.000\nno end\nsecond line\n\n"));
    free(w);
    CHECK(textout_srt(v, 0) == NULL && textout_vtt(NULL, 3) == NULL && textout_txt(v, 0) == NULL);
    /* an end before its start: until the next one */
    lib_segment b[2] = { { 5000, 1000, "a", NULL }, { 6500, 7000, "b", NULL } };
    s = textout_srt(b, 2);
    CHECK(s && strstr(s, "00:00:05,000 --> 00:00:06,500\na\n"));
    free(s);
    char st[32];
    textout_stamp(st, sizeof st, -5, ',');
    CHECK(!strcmp(st, "00:00:00,000"));
    textout_stamp(st, sizeof st, 36000000 + 59999, '.');
    CHECK(!strcmp(st, "10:00:59.999"));
}

static void test_names(void)
{
    char out[160];
    textout_fields f = { 2, 2, "Second: draft", "Tape 01", 'A', 1766563200, 222 };
    /* the default: today's names */
    CHECK(textout_name(TEXTOUT_PATTERN_DEFAULT, &f, out, sizeof out) == 0 && !strcmp(out, "02 - Second_ draft"));
    f.number = 7;
    f.digits = 3;
    CHECK(textout_name("{n} - {title}", &f, out, sizeof out) == 0 && !strcmp(out, "007 - Second_ draft"));
    f.digits = 2;
    /* the other fields */
    CHECK(textout_name("{tape} {side} {n}", &f, out, sizeof out) == 0 && !strcmp(out, "Tape 01 A 07"));
    CHECK(textout_name("{length}_{title}", &f, out, sizeof out) == 0 && !strcmp(out, "03m42s_Second_ draft"));
    CHECK(textout_name("{date}", &f, out, sizeof out) == 0 && strlen(out) == 10 && out[4] == '-' && out[7] == '-');
    CHECK(textout_name("{time}", &f, out, sizeof out) == 0 && strlen(out) == 5 && out[2] == '-');
    /* an unknown {word} stays; slashes and such in the pattern are made safe */
    CHECK(textout_name("{who} {n}", &f, out, sizeof out) == 0 && !strcmp(out, "{who} 07"));
    CHECK(textout_name("a/b\\c:{n}", &f, out, sizeof out) == 0 && !strcmp(out, "a_b_c_07"));
    CHECK(textout_name("{n} {title", &f, out, sizeof out) == 0 && !strcmp(out, "07 {title"));
    /* the title as a name of its own first: no dots or spaces at its ends, untitled when empty */
    f.title = " ..Hello. ";
    CHECK(textout_name("{n} - {title}", &f, out, sizeof out) == 0 && !strcmp(out, "07 - Hello"));
    f.title = "";
    CHECK(textout_name("{n} - {title}", &f, out, sizeof out) == 0 && !strcmp(out, "07 - untitled"));
    f.title = NULL;
    f.tape = NULL;
    CHECK(textout_name("{tape}{n}", &f, out, sizeof out) == 0 && !strcmp(out, "07"));
    /* nothing: the default's name, and -1 */
    f.title = "x";
    CHECK(textout_name("", &f, out, sizeof out) == -1 && !strcmp(out, "07 - x"));
    CHECK(textout_name(NULL, &f, out, sizeof out) == -1 && !strcmp(out, "07 - x"));
    CHECK(textout_name("...", &f, out, sizeof out) == 0 && !strcmp(out, "untitled"));
    /* UTF-8 stays, a broken byte does not */
    f.title = "\xD0\x97\xD0\xB0\xD0\xBC\xD0\xB5\xD1\x82\xD0\xBA\xD0\xB0 \xFF";
    CHECK(textout_name("{title}", &f, out, sizeof out) == 0 && !strcmp(out, "\xD0\x97\xD0\xB0\xD0\xBC\xD0\xB5\xD1\x82\xD0\xBA\xD0\xB0 _"));
    /* a short buffer: cut, still a string */
    char tiny[6];
    f.title = "a long title";
    textout_name("{title}", &f, tiny, sizeof tiny);
    CHECK(strlen(tiny) < sizeof tiny);
    CHECK(textout_pattern_numbers("{n} - {title}") && !textout_pattern_numbers("{title}") && !textout_pattern_numbers(NULL));
    textout_safe_name("con:a*b?\"c\"<d>|e", out, sizeof out);
    CHECK(!strcmp(out, "con_a_b__c__d__e"));
    /* the names Windows keeps for devices, any case, any extension */
    static const char *const dev[][2] = {
        { "CON", "CON_" }, { "con", "con_" }, { "Nul.txt", "Nul_.txt" }, { "aux.tar.gz", "aux_.tar.gz" },
        { "PRN", "PRN_" }, { "com1", "com1_" }, { "LPT9.md", "LPT9_.md" }, { "COM0", "COM0" }, { "COM10", "COM10" },
        { "console", "console" }, { "lpt", "lpt" }, { "connect.txt", "connect.txt" },
    };
    for (size_t i = 0; i < sizeof dev / sizeof *dev; i++) {
        textout_safe_name(dev[i][0], out, sizeof out);
        if (strcmp(out, dev[i][1])) printf("safe name \"%s\" for \"%s\"\n", out, dev[i][0]);
        CHECK(!strcmp(out, dev[i][1]));
    }
    f.title = "nul";
    CHECK(textout_name("{title}", &f, out, sizeof out) == 0 && !strcmp(out, "nul_"));
    char small[6];
    textout_safe_name("CON.txt", small, sizeof small);
    CHECK(!strcmp(small, "CON_."));
}


/* Three notes: one with marks of every kind in its text, one in Russian (and a character past
 * U+FFFF, and one past U+7FFF), one without text. The date is noon UTC: the same day in any zone. */
static lib_segment doc_a[3] = {
    { 1200, 3400, " Hello {there} \\ \"quoted\" *star* _u_ [x] #1 <b> a|b ~ AT&T &amp;", NULL },
    { 65000, 0, "Line\ntwo", NULL },
    { 3723000, 3725000, "late", NULL },
};
static lib_segment doc_b[2] = {
    { 0, 2000, "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82, \xD0\xBC\xD0\xB8\xD1\x80 \xF0\x9F\x98\x80 \xEA\xB0\x80", NULL },
    { 2500, 4000, "  ", NULL },                                 /* nothing said: no line */
};
#define ZAMETKA "\xD0\x97\xD0\xB0\xD0\xBC\xD0\xB5\xD1\x82\xD0\xBA\xD0\xB0"             /* Заметка */
#define PRIVET "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82, \xD0\xBC\xD0\xB8\xD1\x80 \xF0\x9F\x98\x80 \xEA\xB0\x80"
#define MD "\xC2\xB7"

static void test_doc(void)
{
    textout_doc_note v[3] = {
        { "Second: draft", "Tape 01", 'A', 1766577600, "", "errands, home", 222, 10, doc_a, 3, NULL, NULL, 0 },
        { ZAMETKA, "Tape 01", 'B', 1766577600, "spring 1996", "", 4, 5, doc_b, 2, NULL, NULL, 0 },
        { "", "Tape 01", 'B', 1766577600, NULL, NULL, 33, 20, NULL, 0, NULL, NULL, 0 },
    };
    char *t = textout_doc(TEXTOUT_DOC_TXT, "Tape 01", v, 3);
    CHECK(t && !strcmp(t, "Tape 01\n=======\n\n"
                          "Second: draft\n-------------\nTape 01, side A " MD " 2025-12-24 " MD " 03:42\nTags: errands, home\n\n"
                          "[00:01] Hello {there} \\ \"quoted\" *star* _u_ [x] #1 <b> a|b ~ AT&T &amp;\n"
                          "[01:05] Line two\n[1:02:03] late\n\n"
                          ZAMETKA "\n-------\nTape 01, side B " MD " 2025-12-24 " MD " 00:04 " MD " recorded spring 1996\n\n"
                          "[00:00] " PRIVET "\n\n"
                          "Untitled note\n-------------\nTape 01, side B " MD " 2025-12-24 " MD " 00:33\n\n(no text)\n"));
    free(t);
    t = textout_doc(TEXTOUT_DOC_MD, "Tape 01", v, 3);
    CHECK(t && !strcmp(t, "# Tape 01\n\n"
                          "## Second: draft\n\n*Tape 01, side A " MD " 2025-12-24 " MD " 03:42*\n\nTags: errands, home\n\n"
                          "- `00:01` Hello {there} \\\\ \"quoted\" \\*star\\* \\_u\\_ \\[x\\] \\#1 \\<b\\> a\\|b \\~ AT&T \\&amp;\n"
                          "- `01:05` Line two\n- `1:02:03` late\n\n"
                          "## " ZAMETKA "\n\n*Tape 01, side B " MD " 2025-12-24 " MD " 00:04 " MD " recorded spring 1996*\n\n"
                          "- `00:00` " PRIVET "\n\n"
                          "## Untitled note\n\n*Tape 01, side B " MD " 2025-12-24 " MD " 00:33*\n\n*(no text)*\n"));
    free(t);
    t = textout_doc(TEXTOUT_DOC_RTF, "Tape 01", v, 3);
    CHECK(t && !strcmp(t,
        "{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1\n{\\fonttbl{\\f0\\fswiss\\fcharset0 Arial;}}\n"
        "{\\colortbl;\\red110\\green110\\blue110;}\n\\viewkind4\\pard\\plain\\f0\\fs22\n"
        "{\\pard\\plain\\f0\\sa240\\b\\fs36 Tape 01\\par}\n"
        "{\\pard\\plain\\f0\\keepn\\sb240\\sa60\\b\\fs28 Second: draft\\par}\n"
        "{\\pard\\plain\\f0\\keepn\\sa60\\cf1\\fs20 Tape 01, side A \\u183? 2025-12-24 \\u183? 03:42\\par}\n"
        "{\\pard\\plain\\f0\\keepn\\sa60\\fs20 Tags: errands, home\\par}\n"
        "{\\pard\\plain\\f0\\fi-900\\li900\\tx900\\sa60\\fs22{\\cf1 [00:01]}\\tab Hello \\{there\\} \\\\ \"quoted\" *star* _u_ [x] #1 <b> a|b ~ AT&T &amp;\\par}\n"
        "{\\pard\\plain\\f0\\fi-900\\li900\\tx900\\sa60\\fs22{\\cf1 [01:05]}\\tab Line two\\par}\n"
        "{\\pard\\plain\\f0\\fi-900\\li900\\tx900\\sa60\\fs22{\\cf1 [1:02:03]}\\tab late\\par}\n"
        "{\\pard\\plain\\f0\\keepn\\sb240\\sa60\\b\\fs28 \\u1047?\\u1072?\\u1084?\\u1077?\\u1090?\\u1082?\\u1072?\\par}\n"
        "{\\pard\\plain\\f0\\keepn\\sa60\\cf1\\fs20 Tape 01, side B \\u183? 2025-12-24 \\u183? 00:04 \\u183? recorded spring 1996\\par}\n"
        "{\\pard\\plain\\f0\\fi-900\\li900\\tx900\\sa60\\fs22{\\cf1 [00:00]}\\tab "
        "\\u1055?\\u1088?\\u1080?\\u1074?\\u1077?\\u1090?, \\u1084?\\u1080?\\u1088? \\u-10179?\\u-8704? \\u-21504?\\par}\n"
        "{\\pard\\plain\\f0\\keepn\\sb240\\sa60\\b\\fs28 Untitled note\\par}\n"
        "{\\pard\\plain\\f0\\keepn\\sa60\\cf1\\fs20 Tape 01, side B \\u183? 2025-12-24 \\u183? 00:33\\par}\n"
        "{\\pard\\plain\\f0\\sa60\\i\\cf1\\fs22 (no text)\\par}\n}\n"));
    /* every byte of it ASCII */
    int ascii = 1;
    for (const char *p = t; p && *p; p++) ascii &= (unsigned char)*p < 0x80;
    CHECK(ascii);
    free(t);
    /* one timeline: each note at its place on its side, the second one after the first one's last line */
    t = textout_doc(TEXTOUT_DOC_SRT, "Tape 01", v, 3);
    CHECK(t && !strcmp(t, "1\n00:00:11,200 --> 00:00:13,400\nHello {there} \\ \"quoted\" *star* _u_ [x] #1 <b> a|b ~ AT&T &amp;\n\n"
                          "2\n00:01:15,000 --> 01:02:13,000\nLine two\n\n"
                          "3\n01:02:13,000 --> 01:02:15,000\nlate\n\n"
                          "4\n01:02:15,000 --> 01:02:17,000\n" PRIVET "\n\n"));
    free(t);
    textout_doc_note w[2] = { { "a", "T", 'A', 0, NULL, NULL, 10, 60, doc_b, 1, NULL, NULL, 0 },
                              { "b", "T", 'A', 0, NULL, NULL, 10, 90, doc_b, 1, NULL, NULL, 0 } };
    t = textout_doc(TEXTOUT_DOC_SRT, NULL, w, 2);
    CHECK(t && !strcmp(t, "1\n00:01:00,000 --> 00:01:02,000\n" PRIVET "\n\n2\n00:01:30,000 --> 00:01:32,000\n" PRIVET "\n\n"));
    free(t);
    /* no title, no date: no heading, no date */
    t = textout_doc(TEXTOUT_DOC_TXT, "", w, 1);
    CHECK(t && !strcmp(t, "a\n-\nT, side A " MD " 00:10\n\n[00:00] " PRIVET "\n"));
    free(t);
    t = textout_doc(TEXTOUT_DOC_MD, NULL, NULL, 0);
    CHECK(t && !strcmp(t, ""));
    free(t);
    CHECK(textout_doc(TEXTOUT_DOC_COUNT, "x", w, 1) == NULL && textout_doc(-1, "x", w, 1) == NULL);
    CHECK(!strcmp(textout_doc_ext(TEXTOUT_DOC_MD), ".md") && !strcmp(textout_doc_ext(TEXTOUT_DOC_RTF), ".rtf") &&
          !strcmp(textout_doc_label(TEXTOUT_DOC_MD), "Markdown") && !strcmp(textout_doc_ext(9), ""));

    /* its name: the pattern without one note's fields */
    char out[160];
    textout_fields f = { 0, 2, "Tape 01", "Tape 01", 0, 1766577600, 600 };
    CHECK(textout_doc_name(TEXTOUT_PATTERN_DEFAULT, &f, out, sizeof out) == 0 && !strcmp(out, "Tape 01"));
    CHECK(textout_doc_name("{date} {tape} {side}{n}", &f, out, sizeof out) == 0 && !strcmp(out, "2025-12-24 Tape 01"));
    CHECK(textout_doc_name("{n}", &f, out, sizeof out) == 0 && !strcmp(out, "Tape 01"));
    CHECK(textout_doc_name("", &f, out, sizeof out) == -1 && !strcmp(out, "Tape 01"));
    /* what is left between them once, and nothing filled is the title */
    CHECK(textout_doc_name("{tape} {n}  {side} {title}", &f, out, sizeof out) == 0 && !strcmp(out, "Tape 01 Tape 01"));
    CHECK(textout_doc_name("{tape} - {n} - {title}", &f, out, sizeof out) == 0 && !strcmp(out, "Tape 01 - Tape 01"));
    f.date = 0;
    CHECK(textout_doc_name("{n} {date}", &f, out, sizeof out) == 0 && !strcmp(out, "Tape 01"));
    f.date = 1766577600;
    f.title = "Tape 01, 3 notes";
    CHECK(textout_doc_name("{title} ({length})", &f, out, sizeof out) == 0 && !strcmp(out, "Tape 01, 3 notes (10m00s)"));
}

/* The document's options. Paragraphs: a pause of 3 s or more starts one, and so does a sentence's end
 * once one holds six segments. A note on another tape, one untitled with a proposed title, one
 * without text. */
static lib_segment para_a[4] = {
    { 0, 2000, "First one.", NULL },
    { 2500, 4000, "- dash, not a list", NULL },
    { 9000, 10000, "After a pause", NULL },
    { 10200, 0, "goes on.", NULL },
};
static lib_segment para_b[8] = {
    { 0, 1000, "One.", NULL }, { 1000, 2000, "Two.", NULL }, { 2000, 3000, "Three.", NULL },
    { 3000, 4000, "Four", NULL }, { 4000, 5000, "five.", NULL }, { 5000, 6000, "Six.", NULL },
    { 6000, 7000, "Seven.", NULL }, { 62000, 63000, "1. Late", NULL },
};

static void test_doc_options(void)
{
    textout_doc_note p[3] = {
        { "Walk", "Tape 02", 'B', 1766577600, "spring 1996", "park", 70, 30, para_a, 4, "Bring\r\n  the  map \n\n- and water",
          NULL, 2 },
        { "", "Tape 01", 'A', 0, NULL, NULL, 63, 0, para_b, 8, NULL, "Counting to seven", 1 },
        { "Silent", "Tape 01", 'A', 0, NULL, NULL, 5, 90, NULL, 0, NULL, NULL, 1 },
    };
    textout_doc_opts o;
    textout_doc_opts_default(&o, TEXTOUT_DOC_TXT);
    CHECK(o.times && o.details && o.tags && o.recorded && !o.notes && o.empty && o.layout == TEXTOUT_LINES && !o.proposed &&
          o.order == TEXTOUT_AS_LISTED);

    /* paragraphs with their times, the Notes field */
    o.layout = TEXTOUT_PARAS;
    o.notes = 1;
    char *t = textout_doc_with(&o, "Doc", p, 3);
    CHECK(t && !strcmp(t, "Doc\n===\n\n"
                          "Walk\n----\nTape 02, side B " MD " 2025-12-24 " MD " 01:10 " MD " recorded spring 1996\nTags: park\n"
                          "Notes: Bring\nthe  map\n- and water\n\n"
                          "[00:00] First one. - dash, not a list\n\n[00:09] After a pause goes on.\n\n"
                          "Untitled note\n-------------\nTape 01, side A " MD " 01:03\n\n"
                          "[00:00] One. Two. Three. Four five. Six.\n\n[00:06] Seven.\n\n[01:02] 1. Late\n\n"
                          "Silent\n------\nTape 01, side A " MD " 00:05\n\n(no text)\n"));
    free(t);

    /* Markdown paragraphs without times, the proposed titles, in tape order, no details line (the
     * Recorded field alone), the note without text left out */
    o.format = TEXTOUT_DOC_MD;
    o.times = o.details = o.empty = 0;
    o.proposed = 1;
    o.order = TEXTOUT_TAPE_ORDER;
    t = textout_doc_with(&o, "Doc", p, 3);
    CHECK(t && !strcmp(t, "# Doc\n\n"
                          "## Counting to seven\n\n"
                          "One. Two. Three. Four five. Six.\n\nSeven.\n\n1\\. Late\n\n"
                          "## Walk\n\n*Recorded spring 1996*\n\nTags: park\n\nNotes: Bring\\\nthe  map\\\n\\- and water\n\n"
                          "First one. - dash, not a list\n\nAfter a pause goes on.\n"));
    free(t);

    /* plain text a line for each segment without times, no tags, no Recorded field, no Notes field,
     * the note without text left out, as listed */
    textout_doc_opts_default(&o, TEXTOUT_DOC_TXT);
    o.times = o.tags = o.recorded = o.empty = 0;
    t = textout_doc_with(&o, NULL, p, 3);
    CHECK(t && !strcmp(t, "Walk\n----\nTape 02, side B " MD " 2025-12-24 " MD " 01:10\n\n"
                          "First one.\n- dash, not a list\nAfter a pause\ngoes on.\n\n"
                          "Untitled note\n-------------\nTape 01, side A " MD " 01:03\n\n"
                          "One.\nTwo.\nThree.\nFour\nfive.\nSix.\nSeven.\n1. Late\n"));
    free(t);
    /* no details and no Recorded field: no line under the title */
    o.details = 0;
    t = textout_doc_with(&o, NULL, p, 1);
    CHECK(t && !strcmp(t, "Walk\n----\n\nFirst one.\n- dash, not a list\nAfter a pause\ngoes on.\n"));
    free(t);
    /* Markdown without times: still a list, nothing in it read as markup */
    o.format = TEXTOUT_DOC_MD;
    t = textout_doc_with(&o, NULL, &p[1], 1);
    CHECK(t && !strcmp(t, "## Untitled note\n\n- One.\n- Two.\n- Three.\n- Four\n- five.\n- Six.\n- Seven.\n- 1\\. Late\n"));
    free(t);
    t = textout_doc_with(&o, NULL, p, 1);
    CHECK(t && strstr(t, "\n- First one.\n- \\- dash, not a list\n"));
    free(t);

    /* RTF: paragraphs with times, a line for each segment without; the Notes field's lines kept */
    textout_doc_opts_default(&o, TEXTOUT_DOC_RTF);
    o.details = o.recorded = o.tags = 0;
    o.notes = 1;
    o.layout = TEXTOUT_PARAS;
    t = textout_doc_with(&o, NULL, p, 1);
    const char *body = t ? strstr(t, "{\\pard\\plain\\f0\\keepn\\sb240") : NULL;
    CHECK(body && !strcmp(body, "{\\pard\\plain\\f0\\keepn\\sb240\\sa60\\b\\fs28 Walk\\par}\n"
                                "{\\pard\\plain\\f0\\keepn\\sa60\\fs20 Notes: Bring\\line the  map\\line - and water\\par}\n"
                                "{\\pard\\plain\\f0\\sa120\\fs22{\\cf1 [00:00]} First one. - dash, not a list\\par}\n"
                                "{\\pard\\plain\\f0\\sa120\\fs22{\\cf1 [00:09]} After a pause goes on.\\par}\n}\n"));
    free(t);
    o.layout = TEXTOUT_LINES;
    o.times = o.notes = 0;
    t = textout_doc_with(&o, NULL, p, 1);
    CHECK(t && strstr(t, "Walk\\par}\n{\\pard\\plain\\f0\\sa60\\fs22 First one.\\par}\n{\\pard\\plain\\f0\\sa60\\fs22 - dash"));
    free(t);

    /* SRT: by tape, side and place whatever the order asked; the rest does not apply */
    textout_doc_opts_default(&o, TEXTOUT_DOC_SRT);
    o.empty = o.times = 0;
    o.layout = TEXTOUT_PARAS;
    t = textout_doc_with(&o, "Doc", p, 3);
    const char *first = "1\n00:00:00,000 --> 00:00:01,000\nOne.\n\n";
    CHECK(t && !strncmp(t, first, strlen(first)));
    CHECK(t && strstr(t, "8\n00:01:02,000 --> 00:01:03,000\n1. Late\n\n9\n00:01:03,000 --> 00:01:05,000\nFirst one.\n\n"));
    free(t);
    CHECK(textout_doc_with(NULL, "x", p, 1) == NULL);
}

static int proposes(const char *text, const char *want)
{
    char out[200];
    int r = textout_propose_title(text, out, sizeof out);
    int ok = want ? r == 1 && !strcmp(out, want) : r == 0 && !out[0];
    if (!ok) printf("proposed \"%s\" for \"%s\", not \"%s\"\n", out, text ? text : "(null)", want ? want : "");
    return ok;
}

#define ELL "\xE2\x80\xA6"

static void test_propose(void)
{
    /* English: the first sentence, or eight words cut at a word, not on "the" or "about" */
    CHECK(proposes("Where did I put the keys? I can't find them.", "Where did I put the keys?"));
    CHECK(proposes(" the garden needs water. Tomorrow the fence.", "The garden needs water"));
    CHECK(proposes("um so today I want to talk about the garden and the new fence", "So today I want to talk" ELL));
    CHECK(proposes("Uhh, well, okay. The meeting moved to Friday at ten", "The meeting moved to Friday at ten"));
    /* a sentence of fewer than three words goes on into the next one */
    CHECK(proposes("Hello. Today I went to the shop and bought bread.", "Hello. Today I went to the shop" ELL));
    CHECK(proposes("Mr. Smith called about the roof.", "Mr. Smith called about the roof"));
    /* whisper's marks, dashes and dots before the words */
    CHECK(proposes("[music] (laughs) *sigh* -- ...and then it rained!", "And then it rained!"));
    /* a mark not closed soon: the word that opens it goes, never the title */
    CHECK(proposes("(this is not closed and goes on and on for a while", "Is not closed and goes" ELL));
    CHECK(proposes("[music", NULL) && proposes("(laughs", NULL) && proposes("*", NULL) && proposes("* [x", NULL));
    CHECK(proposes("[music playing] hello there", "Hello there"));
    CHECK(proposes("a-a-a, we start now", "We start now") && proposes("A good start", "A good start"));
    /* never bytes that are no UTF-8, never control characters */
    CHECK(proposes("ab\xff" "cd efg hij.", "Abcd efg hij"));
    CHECK(proposes("hello\x01world...", "Helloworld"));
    CHECK(proposes("\x7f\xc0\xaf\xed\xa0\x80tab\there\nnow", "Tab here now"));      /* overlong, a surrogate */
    CHECK(proposes("\xc2\x85next \xf4\x90\x80\x80line", "Next line"));               /* C1, past U+10FFFF */
    /* a word not after a comma is said: kept */
    CHECK(proposes("So I went home", "So I went home"));
    CHECK(proposes("Okay", "Okay"));
    /* Russian: fillers, "а" alone kept, "а-а" not; capitals for ё too */
    CHECK(proposes(" \xD0\xAD-\xD1\x8D-\xD1\x8D, \xD0\xBD\xD1\x83, \xD0\xB7\xD0\xBD\xD0\xB0\xD1\x87\xD0\xB8\xD1\x82, "
                   "\xD0\xB7\xD0\xB0\xD0\xB2\xD1\x82\xD1\x80\xD0\xB0 \xD0\xBA\xD1\x83\xD0\xBF\xD0\xB8\xD1\x82\xD1\x8C "
                   "\xD1\x85\xD0\xBB\xD0\xB5\xD0\xB1. \xD0\x98 \xD0\xB5\xD1\x89\xD1\x91.",
                   "\xD0\x97\xD0\xB0\xD0\xB2\xD1\x82\xD1\x80\xD0\xB0 \xD0\xBA\xD1\x83\xD0\xBF\xD0\xB8\xD1\x82\xD1\x8C "
                   "\xD1\x85\xD0\xBB\xD0\xB5\xD0\xB1"));                  /* Э-э-э, ну, значит, завтра купить хлеб. И ещё. */
    CHECK(proposes("\xD0\xB0-\xD0\xB0, \xD0\xB0 \xD0\xBF\xD0\xBE\xD1\x82\xD0\xBE\xD0\xBC \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9",
                   "\xD0\x90 \xD0\xBF\xD0\xBE\xD1\x82\xD0\xBE\xD0\xBC \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9"));   /* а-а, а потом домой */
    CHECK(proposes("\xD0\xBC\xD0\xBC\xD0\xBC \xD1\x91\xD0\xBB\xD0\xBA\xD0\xB0", "\xD0\x81\xD0\xBB\xD0\xBA\xD0\xB0"));  /* ммм ёлка */
    /* это было в девяносто шестом году, летом, на даче у бабушки: eight words, the comma goes */
    CHECK(proposes("\xD1\x8D\xD1\x82\xD0\xBE \xD0\xB1\xD1\x8B\xD0\xBB\xD0\xBE \xD0\xB2 "
                   "\xD0\xB4\xD0\xB5\xD0\xB2\xD1\x8F\xD0\xBD\xD0\xBE\xD1\x81\xD1\x82\xD0\xBE "
                   "\xD1\x88\xD0\xB5\xD1\x81\xD1\x82\xD0\xBE\xD0\xBC \xD0\xB3\xD0\xBE\xD0\xB4\xD1\x83, "
                   "\xD0\xBB\xD0\xB5\xD1\x82\xD0\xBE\xD0\xBC, \xD0\xBD\xD0\xB0 \xD0\xB4\xD0\xB0\xD1\x87\xD0\xB5 "
                   "\xD1\x83 \xD0\xB1\xD0\xB0\xD0\xB1\xD1\x83\xD1\x88\xD0\xBA\xD0\xB8",
                   "\xD0\xAD\xD1\x82\xD0\xBE \xD0\xB1\xD1\x8B\xD0\xBB\xD0\xBE \xD0\xB2 "
                   "\xD0\xB4\xD0\xB5\xD0\xB2\xD1\x8F\xD0\xBD\xD0\xBE\xD1\x81\xD1\x82\xD0\xBE "
                   "\xD1\x88\xD0\xB5\xD1\x81\xD1\x82\xD0\xBE\xD0\xBC \xD0\xB3\xD0\xBE\xD0\xB4\xD1\x83, "
                   "\xD0\xBB\xD0\xB5\xD1\x82\xD0\xBE\xD0\xBC" ELL));
    /* завтра нужно позвонить в архив и спросить про письма: not ending on "про" */
    CHECK(proposes("\xD0\xB7\xD0\xB0\xD0\xB2\xD1\x82\xD1\x80\xD0\xB0 \xD0\xBD\xD1\x83\xD0\xB6\xD0\xBD\xD0\xBE "
                   "\xD0\xBF\xD0\xBE\xD0\xB7\xD0\xB2\xD0\xBE\xD0\xBD\xD0\xB8\xD1\x82\xD1\x8C \xD0\xB2 "
                   "\xD0\xB0\xD1\x80\xD1\x85\xD0\xB8\xD0\xB2 \xD0\xB8 \xD1\x81\xD0\xBF\xD1\x80\xD0\xBE\xD1\x81\xD0\xB8\xD1\x82\xD1\x8C "
                   "\xD0\xBF\xD1\x80\xD0\xBE \xD0\xBF\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xB0",
                   "\xD0\x97\xD0\xB0\xD0\xB2\xD1\x82\xD1\x80\xD0\xB0 \xD0\xBD\xD1\x83\xD0\xB6\xD0\xBD\xD0\xBE "
                   "\xD0\xBF\xD0\xBE\xD0\xB7\xD0\xB2\xD0\xBE\xD0\xBD\xD0\xB8\xD1\x82\xD1\x8C \xD0\xB2 "
                   "\xD0\xB0\xD1\x80\xD1\x85\xD0\xB8\xD0\xB2 \xD0\xB8 \xD1\x81\xD0\xBF\xD1\x80\xD0\xBE\xD1\x81\xD0\xB8\xD1\x82\xD1\x8C" ELL));
    /* a long first word: cut at 49 characters, never inside one */
    CHECK(proposes("Supercalifragilisticexpialidocioussupercalifragilisticexpialidocious is a word",
                   "Supercalifragilisticexpialidocioussupercalifragil" ELL));
    {
        char ru[200] = "";
        for (int i = 0; i < 60; i++) strcat(ru, "\xD1\x8F");              /* яяя...: 60 letters, 2 bytes each */
        char want[200] = "\xD0\xAF";
        for (int i = 1; i < 49; i++) strcat(want, "\xD1\x8F");
        strcat(want, ELL);
        CHECK(proposes(ru, want));
    }
    /* a short buffer: cut, never inside a character, with its "…" */
    char tiny[8];
    CHECK(textout_propose_title("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 \xD0\xB2\xD1\x81\xD0\xB5\xD0\xBC", tiny, sizeof tiny) == 1 &&
          !strcmp(tiny, "\xD0\x9F\xD1\x80" ELL));
    char t4[4];                                                     /* no room for "…" and a letter: the letters */
    CHECK(textout_propose_title("hello world", t4, sizeof t4) == 1 && !strcmp(t4, "Hel"));
    char t10[10];                                                   /* cut already: the "…" stays */
    CHECK(textout_propose_title("one two three four five six seven eight nine", t10, sizeof t10) == 1 &&
          !strcmp(t10, "One" ELL));
    /* whatever it is given, a proposal is clean UTF-8 without control characters */
    {
        char junk[64], o[200];
        unsigned x = 7;
        for (int round = 0; round < 2000; round++) {
            for (int i = 0; i < 63; i++) {
                x = x * 1103515245u + 12345u;
                junk[i] = (char)((x >> 16) & 0xFF);
                if (!junk[i]) junk[i] = ' ';
            }
            junk[63] = 0;
            textout_propose_title(junk, o, sizeof o);
            int ok = 1;
            for (const unsigned char *q = (const unsigned char *)o; *q && ok; q++) {
                if (*q < 0x20 || *q == 0x7F) ok = 0;
                else if (*q >= 0x80) {
                    int n = (*q & 0xE0) == 0xC0 ? 1 : (*q & 0xF0) == 0xE0 ? 2 : (*q & 0xF8) == 0xF0 ? 3 : -1;
                    if (n < 0 || (*q == 0xC0 || *q == 0xC1)) ok = 0;
                    for (int k = 1; ok && k <= n; k++) ok = (q[k] & 0xC0) == 0x80;
                    if (ok) q += n;
                }
            }
            if (!ok) {
                printf("not clean: %s\n", o);
                g_failures++;
                break;
            }
        }
    }
    /* nothing to propose */
    CHECK(proposes("", NULL));
    CHECK(proposes(NULL, NULL));
    CHECK(proposes("   \n ", NULL));
    CHECK(proposes("Um... uh, hmm.", NULL));
    CHECK(proposes("[music]", NULL));
    CHECK(proposes("\xD1\x8D-\xD1\x8D, \xD0\xBD\xD1\x83", NULL));               /* э-э, ну */
    CHECK(textout_propose_title("x", NULL, 0) == 0);
}

int main(void)
{
    test_texts();
    test_names();
    test_doc();
    test_doc_options();
    test_propose();
    TEST_DONE();
}
