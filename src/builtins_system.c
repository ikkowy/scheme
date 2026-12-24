/* The program's context: command line, environment variables and time. */

#define _POSIX_C_SOURCE 200809L

#include "builtins.h"

#include "number.h"
#include "str.h"
#include "symbol.h"
#include "unicode.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PRIMITIVE(name)                                                    \
    static scheme_status name(scheme_vm *vm, scheme_value *args,           \
                              size_t argc, scheme_value *result)

extern char **environ;

static scheme_status out_of_memory_unless(bool ok)
{
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* A fresh list, so that changing it leaves the command line alone. */
PRIMITIVE(p_command_line)
{
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value line = scheme__vm_get(vm, SCHEME__VM_COMMAND_LINE);
    size_t n = 0;
    for (scheme_value l = line; scheme_is_pair(l); l = scheme_cdr(l))
        n++;
    scheme_value *items = malloc((n > 0 ? n : 1) * sizeof(*items));
    if (items == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t k = 0;
    for (scheme_value l = line; scheme_is_pair(l); l = scheme_cdr(l))
        items[k++] = scheme_car(l);
    bool ok = scheme__list_from(gc, items, n, result);
    free(items);
    return out_of_memory_unless(ok);
}

/* Text from the system as a string, or #f if it is not UTF-8. */
static bool system_string(scheme_gc *gc, const char *text,
                          scheme_value *out)
{
    size_t len = strlen(text);
    if (!unicode_is_valid_utf8((const uint8_t *)text, len)) {
        *out = scheme_false();
        return true;
    }
    return scheme_make_string_utf8(gc, (const uint8_t *)text, len, out);
}

PRIMITIVE(p_get_environment_variable)
{
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s != SCHEME_OK)
        return s;
    size_t len = scheme_string_utf8_length(args[0]);
    char *name = malloc(len + 1);
    if (name == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_string_to_utf8(args[0], (uint8_t *)name);
    name[len] = '\0';
    const char *value = strlen(name) == len ? getenv(name) : NULL;
    free(name);
    *result = scheme_false();
    return value == NULL
               ? SCHEME_OK
               : out_of_memory_unless(
                     system_string(scheme__vm_gc(vm), value, result));
}

/* An association list of the variables that are UTF-8. */
PRIMITIVE(p_get_environment_variables)
{
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value list = scheme_empty_list(), name = scheme_false();
    scheme_value value = scheme_false();
    SCHEME_GC_PROTECT(gc, list);
    SCHEME_GC_PROTECT(gc, name);
    SCHEME_GC_PROTECT(gc, value);
    bool ok = true;
    for (char **e = environ; ok && *e != NULL; e++) {
        const char *eq = strchr(*e, '=');
        if (eq == NULL)
            continue;
        size_t len = (size_t)(eq - *e);
        if (!unicode_is_valid_utf8((const uint8_t *)*e, len)
            || !unicode_is_valid_utf8((const uint8_t *)eq + 1,
                                      strlen(eq + 1)))
            continue;
        scheme_value entry;
        ok = scheme_make_string_utf8(gc, (const uint8_t *)*e, len, &name)
             && system_string(gc, eq + 1, &value)
             && scheme_make_pair(gc, name, value, &entry)
             && scheme_make_pair(gc, entry, list, &list);
    }
    *result = list;
    SCHEME_GC_UNPROTECT(gc, value);
    SCHEME_GC_UNPROTECT(gc, name);
    SCHEME_GC_UNPROTECT(gc, list);
    return out_of_memory_unless(ok);
}

PRIMITIVE(p_current_second)
{
    struct timespec t;
    if (clock_gettime(CLOCK_REALTIME, &t) != 0)
        return SCHEME_ERROR_IO;
    return out_of_memory_unless(scheme_make_flonum(
        scheme__vm_gc(vm), (double)t.tv_sec + (double)t.tv_nsec / 1e9,
        result));
}

#define JIFFIES_PER_SECOND 1000000000L

PRIMITIVE(p_current_jiffy)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0)
        return SCHEME_ERROR_IO;
    return out_of_memory_unless(scheme_make_integer(
        scheme__vm_gc(vm),
        (intmax_t)t.tv_sec * JIFFIES_PER_SECOND + t.tv_nsec, result));
}

PRIMITIVE(p_jiffies_per_second)
{
    *result = scheme_make_fixnum(JIFFIES_PER_SECOND);
    return SCHEME_OK;
}

PRIMITIVE(p_features)
{
    scheme_gc *gc = scheme__vm_gc(vm);
    scheme_value list = scheme_empty_list(), symbol;
    SCHEME_GC_PROTECT(gc, list);
    bool ok = true;
    for (size_t k = scheme__feature_count; ok && k-- > 0;) {
        const char *name = scheme__features[k];
        ok = scheme_intern_utf8(gc, (const uint8_t *)name, strlen(name),
                                &symbol)
             && scheme_make_pair(gc, symbol, list, &list);
    }
    *result = list;
    SCHEME_GC_UNPROTECT(gc, list);
    return out_of_memory_unless(ok);
}

/* (%exit obj) ends the program at once; exit unwinds first. */
PRIMITIVE(p_exit)
{
    scheme__vm_exit(vm, args[0]);
    return SCHEME_OK;
}

const scheme__builtin scheme__system_builtins[] = {
    { "command-line", p_command_line, 0, 0 },
    { "get-environment-variable", p_get_environment_variable, 1, 1 },
    { "get-environment-variables", p_get_environment_variables, 0, 0 },
    { "current-second", p_current_second, 0, 0 },
    { "current-jiffy", p_current_jiffy, 0, 0 },
    { "jiffies-per-second", p_jiffies_per_second, 0, 0 },
    { "features", p_features, 0, 0 },
    { "%exit", p_exit, 1, 1 },
};

const size_t scheme__system_builtin_count =
    sizeof(scheme__system_builtins) / sizeof(scheme__system_builtins[0]);
