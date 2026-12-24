/* Equivalence, booleans, pairs and lists, and symbols. */

#include "builtins.h"

#include "bytevector.h"
#include "idmap.h"
#include "str.h"
#include "symbol.h"
#include "vector.h"

#include <stdlib.h>
#include <string.h>

#define PRIMITIVE(name)                                                    \
    static scheme_status name(scheme_vm *vm, scheme_value *args,           \
                              size_t argc, scheme_value *result)

PRIMITIVE(p_eq)
{
    *result = scheme_make_boolean(scheme_is_eq(args[0], args[1]));
    return SCHEME_OK;
}

PRIMITIVE(p_eqv)
{
    *result = scheme_make_boolean(scheme__is_eqv(args[0], args[1]));
    return SCHEME_OK;
}

/* Union-find over compound objects already found equal. */
static scheme_value find(idmap *parents, scheme_value v)
{
    uintptr_t parent;
    scheme_value root = v;
    while (idmap_get(parents, root, &parent) && parent != root)
        root = parent;
    /* Path compression keeps later searches short. */
    while (idmap_get(parents, v, &parent) && parent != root) {
        idmap_put(parents, v, root);
        v = parent;
    }
    return root;
}

static bool is_equal_string(scheme_value a, scheme_value b)
{
    size_t n = scheme_string_length(a);
    if (n != scheme_string_length(b))
        return false;
    for (size_t k = 0; k < n; k++) {
        if (scheme_string_ref(a, k) != scheme_string_ref(b, k))
            return false;
    }
    return true;
}

static bool is_equal_bytevector(scheme_value a, scheme_value b)
{
    size_t n = scheme_bytevector_length(a);
    return n == scheme_bytevector_length(b)
           && (n == 0
               || memcmp(scheme__bytevector_of(a)->bytes,
                         scheme__bytevector_of(b)->bytes, n) == 0);
}

/*
 * Compares without recursion, and terminates on cycles: two pairs or
 * vectors met again are assumed equal, which holds if no difference turns
 * up anywhere else.
 */
static scheme_status is_equal(scheme_value a, scheme_value b, bool *out)
{
    idmap *parents = idmap_new();
    scheme_value *stack = NULL;
    size_t depth = 0, cap = 0;
    bool ok = parents != NULL, equal = true;
    scheme_value x = a, y = b;
    for (;;) {
        if (!scheme__is_eqv(x, y)) {
            if (scheme_is_string(x) && scheme_is_string(y)) {
                equal = is_equal_string(x, y);
            } else if (scheme_is_bytevector(x) && scheme_is_bytevector(y)) {
                equal = is_equal_bytevector(x, y);
            } else if ((scheme_is_pair(x) && scheme_is_pair(y))
                       || (scheme_is_vector(x) && scheme_is_vector(y)
                           && scheme_vector_length(x)
                                  == scheme_vector_length(y))) {
                scheme_value rx = find(parents, x), ry = find(parents, y);
                if (!scheme_is_eq(rx, ry)) {
                    size_t n = scheme_is_pair(x) ? 2
                                                 : scheme_vector_length(x);
                    ok = idmap_put(parents, rx, ry)
                         && idmap_put(parents, ry, ry);
                    while (ok && cap - depth < 2 * n) {
                        size_t c = cap != 0 ? cap * 2 : 64;
                        scheme_value *p = realloc(stack, c * sizeof(*p));
                        ok = p != NULL;
                        if (ok) {
                            stack = p;
                            cap = c;
                        }
                    }
                    for (size_t k = 0; ok && k < n; k++) {
                        if (scheme_is_pair(x)) {
                            stack[depth++] = k == 0 ? scheme_car(x)
                                                    : scheme_cdr(x);
                            stack[depth++] = k == 0 ? scheme_car(y)
                                                    : scheme_cdr(y);
                        } else {
                            stack[depth++] = scheme_vector_ref(x, k);
                            stack[depth++] = scheme_vector_ref(y, k);
                        }
                    }
                }
            } else {
                equal = false;
            }
        }
        if (!ok || !equal || depth == 0)
            break;
        y = stack[--depth];
        x = stack[--depth];
    }
    free(stack);
    idmap_free(parents);
    *out = equal;
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

PRIMITIVE(p_equal)
{
    bool equal;
    scheme_status s = is_equal(args[0], args[1], &equal);
    *result = scheme_make_boolean(equal);
    return s;
}

PRIMITIVE(p_not)
{
    *result = scheme_make_boolean(scheme_is_false(args[0]));
    return SCHEME_OK;
}

PRIMITIVE(p_boolean_p)
{
    *result = scheme_make_boolean(scheme_is_boolean(args[0]));
    return SCHEME_OK;
}

/* All arguments satisfy the predicate and are eq? to each other. */
static scheme_status all_eq(scheme_vm *vm, scheme_value *args, size_t argc,
                            bool (*is_kind)(scheme_value),
                            scheme_value *result)
{
    bool same = true;
    for (size_t k = 0; k < argc; k++) {
        if (!is_kind(args[k]))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
        if (!scheme_is_eq(args[k], args[0]))
            same = false;
    }
    *result = scheme_make_boolean(same);
    return SCHEME_OK;
}

PRIMITIVE(p_boolean_eq)
{
    return all_eq(vm, args, argc, scheme_is_boolean, result);
}

PRIMITIVE(p_pair_p)
{
    *result = scheme_make_boolean(scheme_is_pair(args[0]));
    return SCHEME_OK;
}

PRIMITIVE(p_cons)
{
    return scheme_make_pair(scheme__vm_gc(vm), args[0], args[1], result)
               ? SCHEME_OK
               : SCHEME_ERROR_OUT_OF_MEMORY;
}

PRIMITIVE(p_car)
{
    scheme_status s = scheme__expect(vm, scheme_is_pair(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_car(args[0]);
    return s;
}

PRIMITIVE(p_cdr)
{
    scheme_status s = scheme__expect(vm, scheme_is_pair(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_cdr(args[0]);
    return s;
}

/* Follows a path of a and d from right to left, as in cadr. */
static scheme_status cxr(scheme_vm *vm, scheme_value v, const char *path,
                         scheme_value *result)
{
    for (size_t k = strlen(path); k-- > 0;) {
        if (!scheme_is_pair(v))
            return scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_WRONG_TYPE);
        v = path[k] == 'a' ? scheme_car(v) : scheme_cdr(v);
    }
    *result = v;
    return SCHEME_OK;
}

#define CXR(path)                                                          \
    PRIMITIVE(p_c##path##r)                                                \
    {                                                                      \
        return cxr(vm, args[0], #path, result);                            \
    }

CXR(aa) CXR(ad) CXR(da) CXR(dd)
CXR(aaa) CXR(aad) CXR(ada) CXR(add) CXR(daa) CXR(dad) CXR(dda) CXR(ddd)
CXR(aaaa) CXR(aaad) CXR(aada) CXR(aadd) CXR(adaa) CXR(adad) CXR(adda)
CXR(addd) CXR(daaa) CXR(daad) CXR(dada) CXR(dadd) CXR(ddaa) CXR(ddad)
CXR(ddda) CXR(dddd)

PRIMITIVE(p_set_car)
{
    scheme_status s = scheme__expect(vm, scheme_is_pair(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        scheme_set_car(scheme__vm_gc(vm), args[0], args[1]);
    return s;
}

PRIMITIVE(p_set_cdr)
{
    scheme_status s = scheme__expect(vm, scheme_is_pair(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        scheme_set_cdr(scheme__vm_gc(vm), args[0], args[1]);
    return s;
}

PRIMITIVE(p_null_p)
{
    *result = scheme_make_boolean(scheme_is_empty_list(args[0]));
    return SCHEME_OK;
}

PRIMITIVE(p_list_p)
{
    size_t n;
    *result = scheme_make_boolean(scheme__list_length(args[0], &n));
    return SCHEME_OK;
}

PRIMITIVE(p_list)
{
    return scheme__list_from(scheme__vm_gc(vm), args, argc, result)
               ? SCHEME_OK
               : SCHEME_ERROR_OUT_OF_MEMORY;
}

PRIMITIVE(p_make_list)
{
    size_t n;
    scheme_status s = scheme__index(vm, args, 0, SIZE_MAX, &n);
    if (s != SCHEME_OK)
        return s;
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value fill = argc > 1 ? args[1] : scheme_unspecified();
    scheme_value list = scheme_empty_list();
    SCHEME_GC_PROTECT(gc, list);
    for (size_t k = 0; k < n && s == SCHEME_OK; k++) {
        if (!scheme_make_pair(gc, fill, list, &list))
            s = SCHEME_ERROR_OUT_OF_MEMORY;
    }
    SCHEME_GC_UNPROTECT(gc, list);
    *result = list;
    return s;
}

PRIMITIVE(p_length)
{
    size_t n;
    if (!scheme__list_length(args[0], &n))
        return scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_WRONG_TYPE);
    if (n > SCHEME_FIXNUM_MAX)
        return SCHEME_ERROR_RESTRICTION;
    *result = scheme_make_fixnum((intptr_t)n);
    return SCHEME_OK;
}

/*
 * Copies the pairs of a proper list, ending the copy with tail. With
 * improper set, the copy ends with the original's final cdr instead.
 */
static scheme_status copy_list(scheme_gc *gc, scheme_value list,
                               scheme_value tail, bool improper,
                               scheme_value *out)
{
    scheme_value head = scheme_empty_list(), last = scheme_false();
    SCHEME_GC_PROTECT(gc, list);
    SCHEME_GC_PROTECT(gc, tail);
    SCHEME_GC_PROTECT(gc, head);
    scheme_status s = SCHEME_OK;
    for (; scheme_is_pair(list); list = scheme_cdr(list)) {
        scheme_value pair;
        if (!scheme_make_pair(gc, scheme_car(list), scheme_empty_list(),
                              &pair)) {
            s = SCHEME_ERROR_OUT_OF_MEMORY;
            break;
        }
        if (scheme_is_empty_list(head))
            head = pair;
        else
            scheme_set_cdr(gc, last, pair);
        last = pair;
    }
    if (s == SCHEME_OK) {
        scheme_value end = improper ? list : tail;
        if (scheme_is_empty_list(head))
            head = end;
        else
            scheme_set_cdr(gc, last, end);
        *out = head;
    }
    SCHEME_GC_UNPROTECT(gc, head);
    SCHEME_GC_UNPROTECT(gc, tail);
    SCHEME_GC_UNPROTECT(gc, list);
    return s;
}

PRIMITIVE(p_append)
{
    if (argc == 0) {
        *result = scheme_empty_list();
        return SCHEME_OK;
    }
    for (size_t k = 0; k + 1 < argc; k++) {
        size_t n;
        if (!scheme__list_length(args[k], &n))
            return scheme__vm_bad_argument(vm, k, SCHEME_ERROR_WRONG_TYPE);
    }
    /* From the right, each copy ends in the result so far. */
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value acc = args[argc - 1];
    SCHEME_GC_PROTECT(gc, acc);
    scheme_status s = SCHEME_OK;
    for (size_t k = argc - 1; k-- > 0 && s == SCHEME_OK;)
        s = copy_list(gc, args[k], acc, false, &acc);
    SCHEME_GC_UNPROTECT(gc, acc);
    *result = acc;
    return s;
}

PRIMITIVE(p_reverse)
{
    size_t n;
    if (!scheme__list_length(args[0], &n))
        return scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_WRONG_TYPE);
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value acc = scheme_empty_list();
    SCHEME_GC_PROTECT(gc, acc);
    scheme_status s = SCHEME_OK;
    for (scheme_value l = args[0]; scheme_is_pair(l); l = scheme_cdr(l)) {
        if (!scheme_make_pair(gc, scheme_car(l), acc, &acc)) {
            s = SCHEME_ERROR_OUT_OF_MEMORY;
            break;
        }
    }
    SCHEME_GC_UNPROTECT(gc, acc);
    *result = acc;
    return s;
}

/* The list after k pairs, which must exist. */
static scheme_status tail_of(scheme_vm *vm, scheme_value *args,
                             scheme_value *out)
{
    size_t k;
    scheme_status s = scheme__index(vm, args, 1, SIZE_MAX, &k);
    if (s != SCHEME_OK)
        return s;
    scheme_value l = args[0];
    for (; k > 0; k--) {
        if (!scheme_is_pair(l))
            return scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_OUT_OF_RANGE);
        l = scheme_cdr(l);
    }
    *out = l;
    return SCHEME_OK;
}

PRIMITIVE(p_list_tail)
{
    return tail_of(vm, args, result);
}

PRIMITIVE(p_list_ref)
{
    scheme_value l = scheme_false();
    scheme_status s = tail_of(vm, args, &l);
    if (s == SCHEME_OK && !scheme_is_pair(l))
        s = scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_OUT_OF_RANGE);
    if (s == SCHEME_OK)
        *result = scheme_car(l);
    return s;
}

PRIMITIVE(p_list_set)
{
    scheme_value l = scheme_false();
    scheme_status s = tail_of(vm, args, &l);
    if (s == SCHEME_OK && !scheme_is_pair(l))
        s = scheme__vm_bad_argument(vm, 1, SCHEME_ERROR_OUT_OF_RANGE);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, l, 0);
    if (s == SCHEME_OK)
        scheme_set_car(scheme__vm_gc(vm), l, args[2]);
    return s;
}

PRIMITIVE(p_list_copy)
{
    size_t n;
    if (!scheme__list_length(args[0], &n) && scheme_is_pair(args[0])) {
        /* A circular list has no end to copy to. */
        scheme_value slow = args[0], fast = args[0];
        while (scheme_is_pair(fast) && scheme_is_pair(scheme_cdr(fast))) {
            fast = scheme_cdr(scheme_cdr(fast));
            slow = scheme_cdr(slow);
            if (scheme_is_eq(slow, fast))
                return scheme__vm_bad_argument(vm, 0,
                                               SCHEME_ERROR_WRONG_TYPE);
        }
    }
    return copy_list(scheme__vm_gc(vm), args[0], scheme_empty_list(), true,
                     result);
}

/*
 * Searches a list for an element matching obj, comparing by eq? or eqv?.
 * With alist set, the elements are pairs compared by their cars.
 */
static scheme_status search(scheme_vm *vm, scheme_value *args, bool eqv,
                            bool alist, scheme_value *result)
{
    scheme_value slow = args[1];
    size_t steps = 0;
    for (scheme_value l = args[1]; scheme_is_pair(l); l = scheme_cdr(l)) {
        scheme_value e = scheme_car(l);
        if (alist) {
            if (!scheme_is_pair(e))
                return scheme__vm_bad_argument(vm, 1,
                                               SCHEME_ERROR_WRONG_TYPE);
            e = scheme_car(e);
        }
        if (eqv ? scheme__is_eqv(args[0], e) : scheme_is_eq(args[0], e)) {
            *result = alist ? scheme_car(l) : l;
            return SCHEME_OK;
        }
        if (++steps % 2 == 0) {
            slow = scheme_cdr(slow);
            if (scheme_is_eq(slow, scheme_cdr(l)))
                return scheme__vm_bad_argument(vm, 1,
                                               SCHEME_ERROR_WRONG_TYPE);
        }
    }
    *result = scheme_false();
    return SCHEME_OK;
}

PRIMITIVE(p_memq)
{
    return search(vm, args, false, false, result);
}

PRIMITIVE(p_memv)
{
    return search(vm, args, true, false, result);
}

PRIMITIVE(p_assq)
{
    return search(vm, args, false, true, result);
}

PRIMITIVE(p_assv)
{
    return search(vm, args, true, true, result);
}

PRIMITIVE(p_symbol_p)
{
    *result = scheme_make_boolean(scheme_is_symbol(args[0]));
    return SCHEME_OK;
}

PRIMITIVE(p_symbol_eq)
{
    return all_eq(vm, args, argc, scheme_is_symbol, result);
}

PRIMITIVE(p_symbol_to_string)
{
    scheme_status s = scheme__expect(vm, scheme_is_symbol(args[0]), 0);
    if (s == SCHEME_OK
        && !scheme_symbol_to_string(scheme__vm_gc(vm), args[0], result))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    return s;
}

PRIMITIVE(p_string_to_symbol)
{
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK
        && !scheme_string_to_symbol(scheme__vm_gc(vm), args[0], result))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    return s;
}

#define ANY SCHEME_ANY_ARGS

const scheme__builtin scheme__base_builtins[] = {
    { "eq?", p_eq, 2, 2 },
    { "eqv?", p_eqv, 2, 2 },
    { "equal?", p_equal, 2, 2 },
    { "not", p_not, 1, 1 },
    { "boolean?", p_boolean_p, 1, 1 },
    { "boolean=?", p_boolean_eq, 1, ANY },
    { "pair?", p_pair_p, 1, 1 },
    { "cons", p_cons, 2, 2 },
    { "car", p_car, 1, 1 },
    { "cdr", p_cdr, 1, 1 },
    { "caar", p_caar, 1, 1 },
    { "cadr", p_cadr, 1, 1 },
    { "cdar", p_cdar, 1, 1 },
    { "cddr", p_cddr, 1, 1 },
    { "caaar", p_caaar, 1, 1 },
    { "caadr", p_caadr, 1, 1 },
    { "cadar", p_cadar, 1, 1 },
    { "caddr", p_caddr, 1, 1 },
    { "cdaar", p_cdaar, 1, 1 },
    { "cdadr", p_cdadr, 1, 1 },
    { "cddar", p_cddar, 1, 1 },
    { "cdddr", p_cdddr, 1, 1 },
    { "caaaar", p_caaaar, 1, 1 },
    { "caaadr", p_caaadr, 1, 1 },
    { "caadar", p_caadar, 1, 1 },
    { "caaddr", p_caaddr, 1, 1 },
    { "cadaar", p_cadaar, 1, 1 },
    { "cadadr", p_cadadr, 1, 1 },
    { "caddar", p_caddar, 1, 1 },
    { "cadddr", p_cadddr, 1, 1 },
    { "cdaaar", p_cdaaar, 1, 1 },
    { "cdaadr", p_cdaadr, 1, 1 },
    { "cdadar", p_cdadar, 1, 1 },
    { "cdaddr", p_cdaddr, 1, 1 },
    { "cddaar", p_cddaar, 1, 1 },
    { "cddadr", p_cddadr, 1, 1 },
    { "cdddar", p_cdddar, 1, 1 },
    { "cddddr", p_cddddr, 1, 1 },
    { "set-car!", p_set_car, 2, 2 },
    { "set-cdr!", p_set_cdr, 2, 2 },
    { "null?", p_null_p, 1, 1 },
    { "list?", p_list_p, 1, 1 },
    { "list", p_list, 0, ANY },
    { "make-list", p_make_list, 1, 2 },
    { "length", p_length, 1, 1 },
    { "append", p_append, 0, ANY },
    { "reverse", p_reverse, 1, 1 },
    { "list-tail", p_list_tail, 2, 2 },
    { "list-ref", p_list_ref, 2, 2 },
    { "list-set!", p_list_set, 3, 3 },
    { "list-copy", p_list_copy, 1, 1 },
    { "memq", p_memq, 2, 2 },
    { "memv", p_memv, 2, 2 },
    { "assq", p_assq, 2, 2 },
    { "assv", p_assv, 2, 2 },
    { "symbol?", p_symbol_p, 1, 1 },
    { "symbol=?", p_symbol_eq, 1, ANY },
    { "symbol->string", p_symbol_to_string, 1, 1 },
    { "string->symbol", p_string_to_symbol, 1, 1 },
};

const size_t scheme__base_builtin_count =
    sizeof(scheme__base_builtins) / sizeof(*scheme__base_builtins);
