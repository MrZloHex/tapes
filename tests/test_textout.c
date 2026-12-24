/* What an export writes beside the sound: plain text, SRT and VTT from a transcript's segments, and
 * the file names from the pattern ("{n} - {title}" gives the names exports always had). */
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
}

int main(void)
{
    test_texts();
    test_names();
    TEST_DONE();
}
