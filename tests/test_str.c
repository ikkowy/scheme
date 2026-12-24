#include "check.h"
#include "str.h"

#include <stdlib.h>

static bool make_utf8(scheme_gc *gc, const char *text, scheme_value *out)
{
    return scheme_make_string_utf8(gc, (const uint8_t *)text, strlen(text),
                                   out);
}

/* Checks the UTF-8 form of s against the expected text. */
static void check_utf8(scheme_value s, const char *expected)
{
    size_t len = scheme_string_utf8_length(s);
    uint8_t *buf = malloc(len + 1);
    scheme_string_to_utf8(s, buf);
    CHECK_EQ_BYTES(buf, len, expected);
    free(buf);
}

static void check_from_utf8(const char *text, size_t length, unsigned width)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value s = scheme_false();
    CHECK(make_utf8(gc, text, &s));
    CHECK(scheme_is_string(s));
    CHECK_EQ_INT(scheme_type_of(s), SCHEME_TYPE_STRING);
    CHECK_EQ_INT(scheme_string_length(s), length);
    CHECK_EQ_INT(scheme__string_width(s), width);
    check_utf8(s, text);
    scheme_gc_free(gc);
}

static void test_from_utf8(void)
{
    check_from_utf8("", 0, 1);
    check_from_utf8("hello", 5, 1);
    check_from_utf8("Straße", 6, 1);
    check_from_utf8("\xC3\xBF", 1, 1);           /* U+00FF */
    check_from_utf8("\xC4\x80", 1, 2);           /* U+0100 */
    check_from_utf8("λx", 2, 2);
    check_from_utf8("\xEF\xBF\xBF", 1, 2);       /* U+FFFF */
    check_from_utf8("a\xF0\x9F\x98\x80", 2, 4);  /* U+1F600 */
    check_from_utf8("\xF4\x8F\xBF\xBF", 1, 4);   /* U+10FFFF */

    /* Embedded NUL is an ordinary character. */
    scheme_gc *gc = scheme_gc_new();
    scheme_value s = scheme_false();
    CHECK(scheme_make_string_utf8(gc, (const uint8_t *)"a\0b", 3, &s));
    CHECK_EQ_INT(scheme_string_length(s), 3);
    CHECK_EQ_INT(scheme_string_ref(s, 1), 0);
    scheme_gc_free(gc);
}

static void test_ref(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value s = scheme_false();
    CHECK(make_utf8(gc, "aλ\xF0\x9F\x98\x80z", &s));
    CHECK_EQ_INT(scheme_string_length(s), 4);
    CHECK_EQ_INT(scheme_string_ref(s, 0), 'a');
    CHECK_EQ_INT(scheme_string_ref(s, 1), 0x3BB);
    CHECK_EQ_INT(scheme_string_ref(s, 2), 0x1F600);
    CHECK_EQ_INT(scheme_string_ref(s, 3), 'z');
    scheme_gc_free(gc);
}

static void test_make_string(void)
{
    static const struct {
        unicode_codepoint fill;
        unsigned width;
    } cases[] = {
        { 'a', 1 }, { 0, 1 }, { 0xFF, 1 }, { 0x100, 2 }, { 0xFFFF, 2 },
        { 0x10000, 4 }, { 0x10FFFF, 4 },
    };
    scheme_gc *gc = scheme_gc_new();
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        scheme_value s = scheme_false();
        CHECK(scheme_make_string(gc, 10, cases[i].fill, &s));
        CHECK_EQ_INT(scheme_string_length(s), 10);
        CHECK_EQ_INT(scheme__string_width(s), cases[i].width);
        for (size_t k = 0; k < 10; k++)
            CHECK_EQ_INT(scheme_string_ref(s, k), cases[i].fill);
    }

    scheme_value empty = scheme_false();
    CHECK(scheme_make_string(gc, 0, 0x1F600, &empty));
    CHECK_EQ_INT(scheme_string_length(empty), 0);
    CHECK_EQ_INT(scheme_string_utf8_length(empty), 0);
    scheme_gc_free(gc);
}

static void test_set(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value s = scheme_false();
    CHECK(make_utf8(gc, "hello", &s));

    CHECK(scheme_string_set(gc, s, 0, 'j'));
    CHECK_EQ_INT(scheme__string_width(s), 1);
    check_utf8(s, "jello");

    CHECK(scheme_string_set(gc, s, 1, 0xE9));
    CHECK_EQ_INT(scheme__string_width(s), 1);
    check_utf8(s, "jéllo");

    CHECK(scheme_string_set(gc, s, 4, 0x3BB));
    CHECK_EQ_INT(scheme__string_width(s), 2);
    check_utf8(s, "jéllλ");

    CHECK(scheme_string_set(gc, s, 2, 0x1F600));
    CHECK_EQ_INT(scheme__string_width(s), 4);
    check_utf8(s, "jé\xF0\x9F\x98\x80lλ");

    /* Strings never become narrower again. */
    CHECK(scheme_string_set(gc, s, 2, 'l'));
    CHECK_EQ_INT(scheme__string_width(s), 4);
    check_utf8(s, "jéllλ");

    /* Widening directly from 1 to 4 bytes. */
    scheme_value t = scheme_false();
    CHECK(make_utf8(gc, "abc", &t));
    CHECK(scheme_string_set(gc, t, 2, 0x10FFFF));
    CHECK_EQ_INT(scheme__string_width(t), 4);
    check_utf8(t, "ab\xF4\x8F\xBF\xBF");
    scheme_gc_free(gc);
}

static void test_heap_accounting(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value s = scheme_false();
    SCHEME_GC_PROTECT(gc, s);
    CHECK(make_utf8(gc, "hello", &s));
    size_t base = scheme_gc_allocated_bytes(gc);
    CHECK_EQ_INT(base, sizeof(scheme__string) + 5);

    CHECK(scheme_string_set(gc, s, 0, 0x1F600));
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), base + 15);

    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), 1);
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), base + 15);
    check_utf8(s, "\xF0\x9F\x98\x80" "ello");

    SCHEME_GC_UNPROTECT(gc, s);
    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), 0);
    scheme_gc_free(gc);
}

static void test_strings_in_pairs(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value pair = scheme_false();
    SCHEME_GC_PROTECT(gc, pair);
    scheme_value s = scheme_false();
    CHECK(make_utf8(gc, "car", &s));
    CHECK(scheme_make_pair(gc, s, scheme_empty_list(), &pair));
    CHECK(make_utf8(gc, "garbage", &s));

    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), 2);
    check_utf8(scheme_car(pair), "car");

    SCHEME_GC_UNPROTECT(gc, pair);
    scheme_gc_free(gc);
}

/*
 * The string is held in an unprotected local. That is safe, because during
 * widening it is an argument, which scheme_string_set protects.
 */
static void test_widening_protects_string(void)
{
    enum { LENGTH = 10000, ROUNDS = 100 };
    scheme_gc *gc = scheme_gc_new();
    for (int round = 0; round < ROUNDS; round++) {
        scheme_value s = scheme_false();
        CHECK(scheme_make_string(gc, LENGTH, 'x', &s));
        CHECK(scheme_string_set(gc, s, LENGTH - 1, 0x1F600));
        CHECK_EQ_INT(scheme_string_ref(s, 0), 'x');
        CHECK_EQ_INT(scheme_string_ref(s, LENGTH - 1), 0x1F600);
    }
    scheme_gc_free(gc);
}

static void test_immutable(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value s = scheme_false();
    CHECK(make_utf8(gc, "literal", &s));
    CHECK(!scheme_is_immutable(s));
    scheme_set_immutable(s);
    CHECK(scheme_is_immutable(s));

    scheme_value p = scheme_false();
    CHECK(scheme_make_pair(gc, s, s, &p));
    CHECK(!scheme_is_immutable(p));

    CHECK(scheme_is_immutable(scheme_make_fixnum(1)));
    CHECK(scheme_is_immutable(scheme_empty_list()));
    scheme_gc_free(gc);
}

int main(void)
{
    test_from_utf8();
    test_ref();
    test_make_string();
    test_set();
    test_heap_accounting();
    test_strings_in_pairs();
    test_widening_protects_string();
    test_immutable();
    return CHECK_DONE();
}
