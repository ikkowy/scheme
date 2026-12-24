#include "check.h"
#include "str.h"
#include "vector.h"

static void test_make(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value v = scheme_false();
    CHECK(scheme_make_vector(gc, 3, scheme_make_fixnum(7), &v));
    CHECK(scheme_is_vector(v));
    CHECK_EQ_INT(scheme_type_of(v), SCHEME_TYPE_VECTOR);
    CHECK_EQ_INT(scheme_vector_length(v), 3);
    for (size_t k = 0; k < 3; k++)
        CHECK_EQ_INT(scheme_fixnum_value(scheme_vector_ref(v, k)), 7);

    scheme_value empty = scheme_false();
    CHECK(scheme_make_vector(gc, 0, scheme_false(), &empty));
    CHECK_EQ_INT(scheme_vector_length(empty), 0);
    CHECK(!scheme_is_eq(empty, v));

    CHECK(!scheme_is_vector(scheme_empty_list()));
    CHECK(!scheme_is_vector(scheme_make_fixnum(0)));
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc),
                 2 * sizeof(scheme__vector) + 3 * sizeof(scheme_value));
    scheme_gc_free(gc);
}

static void test_set(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value v = scheme_false();
    CHECK(scheme_make_vector(gc, 4, scheme_false(), &v));
    scheme_vector_set(gc, v, 0, scheme_make_char('a'));
    scheme_vector_set(gc, v, 3, scheme_empty_list());
    CHECK_EQ_INT(scheme_char_value(scheme_vector_ref(v, 0)), 'a');
    CHECK(scheme_is_false(scheme_vector_ref(v, 1)));
    CHECK(scheme_is_false(scheme_vector_ref(v, 2)));
    CHECK(scheme_is_empty_list(scheme_vector_ref(v, 3)));

    CHECK(!scheme_is_immutable(v));
    scheme_set_immutable(v);
    CHECK(scheme_is_immutable(v));
    scheme_gc_free(gc);
}

static void test_elements_are_reachable(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value v = scheme_false();
    SCHEME_GC_PROTECT(gc, v);
    CHECK(scheme_make_vector(gc, 100, scheme_false(), &v));
    for (size_t k = 0; k < 100; k += 2) {
        scheme_value s = scheme_false();
        CHECK(scheme_make_string(gc, k, 'x', &s));
        scheme_vector_set(gc, v, k, s);
    }
    scheme_value garbage = scheme_false();
    CHECK(scheme_make_string(gc, 5, 'g', &garbage));

    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), 51);
    for (size_t k = 0; k < 100; k += 2)
        CHECK_EQ_INT(scheme_string_length(scheme_vector_ref(v, k)), k);

    SCHEME_GC_UNPROTECT(gc, v);
    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), 0);
    scheme_gc_free(gc);
}

/* The fill is held in an unprotected local; scheme_make_vector protects it. */
static void test_fill_is_protected(void)
{
    scheme_gc *gc = scheme_gc_new();
    for (int round = 0; round < 200; round++) {
        scheme_value s = scheme_false(), v = scheme_false();
        CHECK(scheme_make_string(gc, 3, 'f', &s));
        CHECK(scheme_make_vector(gc, 1000, s, &v));
        CHECK_EQ_INT(scheme_string_ref(scheme_vector_ref(v, 999), 0), 'f');
    }
    scheme_gc_free(gc);
}

static void test_deep_nesting(void)
{
    enum { DEPTH = 200000 };
    scheme_gc *gc = scheme_gc_new();
    scheme_value v = scheme_empty_list();
    SCHEME_GC_PROTECT(gc, v);
    for (int i = 0; i < DEPTH; i++)
        CHECK(scheme_make_vector(gc, 1, v, &v));
    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), DEPTH);

    scheme_value inner = v;
    for (int i = 0; i < DEPTH; i++)
        inner = scheme_vector_ref(inner, 0);
    CHECK(scheme_is_empty_list(inner));
    SCHEME_GC_UNPROTECT(gc, v);
    scheme_gc_free(gc);
}

/* A wide vector pushes many children at once onto the mark stack. */
static void test_wide_vector_with_small_mark_stack(void)
{
    enum { WIDTH = 5000 };
    static const size_t limits[] = { 0, 1, 10, SIZE_MAX };
    for (size_t i = 0; i < sizeof(limits) / sizeof(*limits); i++) {
        scheme_gc *gc = scheme_gc_new();
        scheme_value v = scheme_false();
        SCHEME_GC_PROTECT(gc, v);
        CHECK(scheme_make_vector(gc, WIDTH, scheme_false(), &v));
        for (size_t k = 0; k < WIDTH; k++) {
            scheme_value p = scheme_false();
            CHECK(scheme_make_pair(gc, scheme_make_fixnum((intptr_t)k),
                                   scheme_empty_list(), &p));
            scheme_vector_set(gc, v, k, p);
        }
        scheme__gc_set_mark_stack_limit(gc, limits[i]);
        scheme_gc_collect(gc);
        CHECK_EQ_INT(scheme_gc_object_count(gc), WIDTH + 1);
        bool intact = true;
        for (size_t k = 0; k < WIDTH; k++)
            intact = intact
                     && scheme_fixnum_value(scheme_car(scheme_vector_ref(v, k)))
                            == (intptr_t)k;
        CHECK(intact);
        SCHEME_GC_UNPROTECT(gc, v);
        scheme_gc_free(gc);
    }
}

int main(void)
{
    test_make();
    test_set();
    test_elements_are_reachable();
    test_fill_is_protected();
    test_deep_nesting();
    test_wide_vector_with_small_mark_stack();
    return CHECK_DONE();
}
