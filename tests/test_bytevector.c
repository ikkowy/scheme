#include "bytevector.h"
#include "check.h"

static void test_make(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value b = scheme_false();
    CHECK(scheme_make_bytevector(gc, 4, 0xAB, &b));
    CHECK(scheme_is_bytevector(b));
    CHECK_EQ_INT(scheme_type_of(b), SCHEME_TYPE_BYTEVECTOR);
    CHECK_EQ_INT(scheme_bytevector_length(b), 4);
    for (size_t k = 0; k < 4; k++)
        CHECK_EQ_INT(scheme_bytevector_u8_ref(b, k), 0xAB);

    scheme_value empty = scheme_false();
    CHECK(scheme_make_bytevector(gc, 0, 0, &empty));
    CHECK_EQ_INT(scheme_bytevector_length(empty), 0);

    CHECK(!scheme_is_bytevector(scheme_false()));
    CHECK(!scheme_is_bytevector(scheme_make_fixnum(0)));
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc),
                 2 * sizeof(scheme__bytevector) + 4);
    scheme_gc_free(gc);
}

static void test_set(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value b = scheme_false();
    CHECK(scheme_make_bytevector(gc, 3, 0, &b));
    scheme_bytevector_u8_set(b, 0, 255);
    scheme_bytevector_u8_set(b, 2, 1);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(b, 0), 255);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(b, 1), 0);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(b, 2), 1);

    CHECK(!scheme_is_immutable(b));
    scheme_set_immutable(b);
    CHECK(scheme_is_immutable(b));
    scheme_gc_free(gc);
}

static void test_collection(void)
{
    scheme_gc *gc = scheme_gc_new();
    scheme_value keep = scheme_false();
    SCHEME_GC_PROTECT(gc, keep);
    CHECK(scheme_make_bytevector(gc, 1000, 7, &keep));
    scheme_value garbage = scheme_false();
    CHECK(scheme_make_bytevector(gc, 500, 0, &garbage));

    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), 1);
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc),
                 sizeof(scheme__bytevector) + 1000);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(keep, 999), 7);

    SCHEME_GC_UNPROTECT(gc, keep);
    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_gc_object_count(gc), 0);
    CHECK_EQ_INT(scheme_gc_allocated_bytes(gc), 0);
    scheme_gc_free(gc);
}

int main(void)
{
    test_make();
    test_set();
    test_collection();
    return CHECK_DONE();
}
