#include "check.h"
#include "value.h"

static void check_fixnum(intptr_t n)
{
    CHECK(scheme_is_in_fixnum_range(n));
    scheme_value v = scheme_make_fixnum(n);
    CHECK(scheme_is_fixnum(v));
    CHECK(!scheme_is_char(v));
    CHECK(!scheme_is_boolean(v));
    CHECK(!scheme_is_false(v));
    CHECK_EQ_INT(scheme_fixnum_value(v), n);
}

static void test_fixnums(void)
{
    static const intptr_t values[] = {
        0, 1, -1, 2, -2, 42, -42, 1000000, -1000000,
        SCHEME_FIXNUM_MAX, SCHEME_FIXNUM_MIN,
        SCHEME_FIXNUM_MAX - 1, SCHEME_FIXNUM_MIN + 1,
        SCHEME_FIXNUM_MAX / 2, SCHEME_FIXNUM_MIN / 2,
    };
    for (size_t i = 0; i < sizeof(values) / sizeof(*values); i++)
        check_fixnum(values[i]);

    for (intptr_t n = -1000; n <= 1000; n++)
        CHECK_EQ_INT(scheme_fixnum_value(scheme_make_fixnum(n)), n);

    CHECK(!scheme_is_in_fixnum_range(SCHEME_FIXNUM_MAX + 1));
    CHECK(!scheme_is_in_fixnum_range(SCHEME_FIXNUM_MIN - 1));
    CHECK(!scheme_is_in_fixnum_range(INTPTR_MAX));
    CHECK(!scheme_is_in_fixnum_range(INTPTR_MIN));

    CHECK(scheme_is_eq(scheme_make_fixnum(7), scheme_make_fixnum(7)));
    CHECK(!scheme_is_eq(scheme_make_fixnum(7), scheme_make_fixnum(8)));
}

static void check_char(unicode_codepoint cp)
{
    scheme_value v = scheme_make_char(cp);
    CHECK(scheme_is_char(v));
    CHECK(!scheme_is_fixnum(v));
    CHECK(!scheme_is_boolean(v));
    CHECK(!scheme_is_empty_list(v));
    CHECK_EQ_INT(scheme_char_value(v), cp);
}

static void test_chars(void)
{
    static const unicode_codepoint values[] = {
        0, 'a', 'Z', 0x7F, 0xFF, 0x3BB, 0xD7FF, 0xE000, 0xFFFF, 0x10000,
        0x10FFFF,
    };
    for (size_t i = 0; i < sizeof(values) / sizeof(*values); i++)
        check_char(values[i]);

    CHECK(scheme_is_eq(scheme_make_char('a'), scheme_make_char('a')));
    CHECK(!scheme_is_eq(scheme_make_char('a'), scheme_make_char('b')));
}

static void test_constants(void)
{
    scheme_value constants[] = {
        scheme_false(), scheme_true(), scheme_empty_list(), scheme_eof(),
        scheme_unspecified(),
    };
    size_t n = sizeof(constants) / sizeof(*constants);

    for (size_t i = 0; i < n; i++) {
        scheme_value v = constants[i];
        CHECK(!scheme_is_fixnum(v));
        CHECK(!scheme_is_char(v));
        CHECK(!scheme_is_eq(v, scheme_make_fixnum(0)));
        CHECK(!scheme_is_eq(v, scheme_make_char(0)));
        for (size_t j = 0; j < n; j++)
            CHECK(scheme_is_eq(v, constants[j]) == (i == j));
    }

    CHECK(scheme_is_false(scheme_false()));
    CHECK(!scheme_is_false(scheme_true()));
    CHECK(!scheme_is_false(scheme_empty_list()));
    CHECK(!scheme_is_false(scheme_make_fixnum(0)));

    CHECK(scheme_is_boolean(scheme_false()));
    CHECK(scheme_is_boolean(scheme_true()));
    CHECK(!scheme_is_boolean(scheme_empty_list()));
    CHECK(scheme_is_eq(scheme_make_boolean(true), scheme_true()));
    CHECK(scheme_is_eq(scheme_make_boolean(false), scheme_false()));

    CHECK(scheme_is_empty_list(scheme_empty_list()));
    CHECK(!scheme_is_empty_list(scheme_false()));
    CHECK(scheme_is_eof(scheme_eof()));
    CHECK(!scheme_is_eof(scheme_unspecified()));
    CHECK(scheme_is_unspecified(scheme_unspecified()));
    CHECK(!scheme_is_unspecified(scheme_eof()));
}

static void test_type_of(void)
{
    CHECK_EQ_INT(scheme_type_of(scheme_make_fixnum(0)), SCHEME_TYPE_FIXNUM);
    CHECK_EQ_INT(scheme_type_of(scheme_make_fixnum(-1)), SCHEME_TYPE_FIXNUM);
    CHECK_EQ_INT(scheme_type_of(scheme_make_fixnum(SCHEME_FIXNUM_MIN)),
                 SCHEME_TYPE_FIXNUM);
    CHECK_EQ_INT(scheme_type_of(scheme_make_char(0)), SCHEME_TYPE_CHAR);
    CHECK_EQ_INT(scheme_type_of(scheme_make_char(0x10FFFF)),
                 SCHEME_TYPE_CHAR);
    CHECK_EQ_INT(scheme_type_of(scheme_false()), SCHEME_TYPE_BOOLEAN);
    CHECK_EQ_INT(scheme_type_of(scheme_true()), SCHEME_TYPE_BOOLEAN);
    CHECK_EQ_INT(scheme_type_of(scheme_empty_list()), SCHEME_TYPE_EMPTY_LIST);
    CHECK_EQ_INT(scheme_type_of(scheme_eof()), SCHEME_TYPE_EOF);
    CHECK_EQ_INT(scheme_type_of(scheme_unspecified()),
                 SCHEME_TYPE_UNSPECIFIED);
}

int main(void)
{
    test_fixnums();
    test_chars();
    test_constants();
    test_type_of();
    return CHECK_DONE();
}
