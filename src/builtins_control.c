/* Control: procedures, continuations, exceptions and evaluation. */

#include "builtins.h"

#include "environment.h"
#include "error_object.h"
#include "str.h"
#include "symbol.h"

#include <stdlib.h>
#include <string.h>

SCHEME__PRIMITIVE(p_procedure_p) {
  *result = scheme_make_boolean(scheme_is_procedure(args[0]));
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_apply) {
  size_t n;
  scheme_status s = scheme__expect(vm, scheme_is_procedure(args[0]), 0);
  if (s == SCHEME_OK)
    s = scheme__expect(vm, scheme__list_length(args[argc - 1], &n), argc - 1);
  return s != SCHEME_OK
             ? s
             : scheme__vm_tail_call(vm, args[0], 1, argc - 2, args[argc - 1]);
}

/* (%arity-accepts? proc n): whether proc can be called with n arguments. */
SCHEME__PRIMITIVE(p_arity_accepts_p) {
  size_t n;
  scheme_status s = scheme__expect(vm, scheme_is_procedure(args[0]), 0);
  if (s == SCHEME_OK)
    s = scheme__index(vm, args, 1, SIZE_MAX, &n);
  if (s != SCHEME_OK)
    return s;
  bool ok = true;
  if (scheme__has_type(args[0], SCHEME_TYPE_CLOSURE)) {
    const scheme__code *code =
        scheme__code_of(scheme__closure_of(args[0])->code);
    ok = code->rest ? n >= code->params : n == code->params;
  } else if (scheme__has_type(args[0], SCHEME_TYPE_PRIMITIVE)) {
    const scheme__primitive *p = scheme__primitive_of(args[0]);
    ok = n >= p->min_args && n <= p->max_args;
  }
  *result = scheme_make_boolean(ok);
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_values) {
  return scheme__out_of_memory_unless(
      scheme__make_values(scheme__vm_gc(vm), args, argc, result));
}

/* Calls a procedure with the values of a result as its arguments. */
SCHEME__PRIMITIVE(p_apply_values) {
  scheme_gc *gc = scheme__vm_gc(vm);
  scheme_value list = scheme_empty_list();
  bool ok = true;
  if (scheme__is_values(args[1])) {
    SCHEME_GC_PROTECT(gc, list);
    for (size_t k = scheme__values_of(args[1])->count; ok && k-- > 0;)
      ok = scheme_make_pair(gc, scheme__values_of(args[1])->values[k], list,
                            &list);
    SCHEME_GC_UNPROTECT(gc, list);
  } else {
    ok = scheme_make_pair(gc, args[1], scheme_empty_list(), &list);
  }
  if (!ok)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  return scheme__vm_tail_call(vm, args[0], 0, 0, list);
}

SCHEME__PRIMITIVE(p_call_cc) {
  scheme_status s = scheme__expect(vm, scheme_is_procedure(args[0]), 0);
  scheme_value k, list;
  if (s == SCHEME_OK)
    s = scheme__vm_capture(vm, &k);
  if (s == SCHEME_OK &&
      !scheme_make_pair(scheme__vm_gc(vm), k, scheme_empty_list(), &list))
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  return s != SCHEME_OK ? s : scheme__vm_tail_call(vm, args[0], 0, 0, list);
}

static bool is_continuation(scheme_value v) {
  return scheme__has_type(v, SCHEME_TYPE_CONTINUATION);
}

SCHEME__PRIMITIVE(p_resume) {
  scheme_status s = scheme__expect(vm, is_continuation(args[0]), 0);
  return s != SCHEME_OK ? s : scheme__vm_resume(vm, args[0], args[1]);
}

SCHEME__PRIMITIVE(p_continuation_winders) {
  scheme_status s = scheme__expect(vm, is_continuation(args[0]), 0);
  if (s == SCHEME_OK)
    *result = scheme__continuation_of(args[0])->winders;
  return s;
}

SCHEME__PRIMITIVE(p_winders) {
  *result = scheme__vm_get(vm, SCHEME__VM_WINDERS);
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_set_winders) {
  scheme__vm_set(vm, SCHEME__VM_WINDERS, args[0]);
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_handlers) {
  *result = scheme__vm_get(vm, SCHEME__VM_HANDLERS);
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_set_handlers) {
  scheme__vm_set(vm, SCHEME__VM_HANDLERS, args[0]);
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_uncaught) {
  scheme__vm_uncaught(vm, &args[0]);
  return SCHEME_OK;
}

/* Raises a new error object with irritants from args[first] on. */
static scheme_status raise_error(scheme_vm *vm, scheme_error_kind kind,
                                 scheme_value message, scheme_value *args,
                                 size_t first, size_t argc,
                                 scheme_lexer_position where,
                                 scheme_value file) {
  scheme_gc *gc = scheme__vm_gc(vm);
  scheme_value irritants, obj;
  SCHEME_GC_PROTECT(gc, message);
  SCHEME_GC_PROTECT(gc, file);
  bool ok =
      scheme__list_from(gc, args + first, argc - first, &irritants) &&
      scheme_make_error_object(gc, kind, message, irritants, where, file, &obj);
  SCHEME_GC_UNPROTECT(gc, file);
  SCHEME_GC_UNPROTECT(gc, message);
  return ok ? scheme__vm_raise(vm, obj) : SCHEME_ERROR_OUT_OF_MEMORY;
}

SCHEME__PRIMITIVE(p_error) {
  scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
  if (s != SCHEME_OK)
    return s;
  scheme_value file;
  scheme_lexer_position where = scheme__vm_position(vm, &file);
  return raise_error(vm, SCHEME_ERROR_KIND_GENERAL, args[0], args, 1, argc,
                     where, file);
}

SCHEME__PRIMITIVE(p_error_object_p) {
  *result = scheme_make_boolean(scheme_is_error_object(args[0]));
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_error_object_message) {
  scheme_status s = scheme__expect(vm, scheme_is_error_object(args[0]), 0);
  if (s == SCHEME_OK)
    *result = scheme_error_object_message(args[0]);
  return s;
}

SCHEME__PRIMITIVE(p_error_object_irritants) {
  scheme_status s = scheme__expect(vm, scheme_is_error_object(args[0]), 0);
  if (s == SCHEME_OK)
    *result = scheme_error_object_irritants(args[0]);
  return s;
}

static bool is_error_of_kind(scheme_value v, scheme_error_kind kind) {
  return scheme_is_error_object(v) && scheme_error_object_kind(v) == kind;
}

SCHEME__PRIMITIVE(p_read_error_p) {
  *result =
      scheme_make_boolean(is_error_of_kind(args[0], SCHEME_ERROR_KIND_READ));
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_file_error_p) {
  *result =
      scheme_make_boolean(is_error_of_kind(args[0], SCHEME_ERROR_KIND_FILE));
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_eval) {
  /* The compiler puts off collections, so make room first. */
  scheme__gc_collect_if_due(scheme__vm_gc(vm));
  scheme_value env = argc > 1 ? args[1] : scheme_vm_environment(vm);
  scheme_status s = scheme__expect(vm, scheme_is_environment(env), 1);
  if (s != SCHEME_OK)
    return s;
  scheme_gc *gc = scheme__vm_gc(vm);
  scheme_value thunk;
  scheme_syntax_error error;
  s = scheme_compile(gc, env, args[0], NULL, &thunk, &error);
  if (s == SCHEME_ERROR_SYNTAX) {
    /* The faulty form is part of args[0], which keeps it alive. */
    args[0] = error.form;
    const char *text = error.message;
    scheme_value message;
    if (!scheme_make_string_utf8(gc, (const uint8_t *)text, strlen(text),
                                 &message))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_value file;
    scheme_lexer_position where = scheme__vm_position(vm, &file);
    return raise_error(vm, SCHEME_ERROR_KIND_GENERAL, message, args, 0, 1,
                       where, file);
  }
  return s != SCHEME_OK
             ? s
             : scheme__vm_tail_call(vm, thunk, 0, 0, scheme_empty_list());
}

/*
 * (%compile-next port env name) reads the next form of the file name from
 * port and compiles it in env, giving a procedure without parameters that
 * evaluates it, or the end-of-file object.
 */
SCHEME__PRIMITIVE(p_compile_next) {
  scheme_status s = scheme__expect(
      vm, scheme_is_input_port(args[0]) && scheme_is_textual_port(args[0]), 0);
  if (s == SCHEME_OK)
    s = scheme__expect(vm, scheme_is_environment(args[1]), 1);
  if (s == SCHEME_OK)
    s = scheme__expect(vm, scheme_is_string(args[2]), 2);
  if (s != SCHEME_OK)
    return s;
  scheme_gc *gc = scheme__vm_gc(vm);
  /* The reader and the compiler put off collections, so make room first. */
  scheme__gc_collect_if_due(gc);
  size_t len = scheme_string_utf8_length(args[2]);
  /* May collect, which updates args. */
  char *name = scheme__gc_temp_malloc(gc, len + 1);
  scheme_source_map *map = scheme_source_map_new(gc);
  if (name == NULL || map == NULL) {
    scheme__gc_temp_free(name);
    scheme_source_map_free(map);
    return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  scheme_string_to_utf8(args[2], (uint8_t *)name);
  name[len] = '\0';
  bool ok = scheme_source_map_set_name(map, name);
  scheme__gc_temp_free(name);
  scheme_value form;
  scheme_read_error read_error;
  scheme_syntax_error error;
  s = ok ? scheme_read(gc, args[0], map, &form, &read_error)
         : SCHEME_ERROR_OUT_OF_MEMORY;
  if (s == SCHEME_ERROR_READ) {
    /* The name of the file as a symbol in args[1], which keeps it alive. */
    const char *file = scheme_source_map_name(map);
    const char *text = scheme_read_error_message(&read_error);
    scheme_value message;
    s = scheme_intern_utf8(gc, (const uint8_t *)file, strlen(file), &args[1]) &&
                scheme_make_string_utf8(gc, (const uint8_t *)text, strlen(text),
                                        &message)
            ? raise_error(vm, SCHEME_ERROR_KIND_READ, message, args, 0, 0,
                          read_error.position, args[1])
            : SCHEME_ERROR_OUT_OF_MEMORY;
  } else if (s == SCHEME_OK && scheme_is_eof(form)) {
    *result = form;
  } else if (s == SCHEME_OK) {
    s = scheme_compile(gc, args[1], form, map, result, &error);
    if (s == SCHEME_ERROR_SYNTAX) {
      /* The faulty form is part of args[0], which keeps it alive. */
      args[0] = error.form;
      args[1] = error.file;
      scheme_value message;
      s = scheme_make_string_utf8(gc, (const uint8_t *)error.message,
                                  strlen(error.message), &message)
              ? raise_error(vm, SCHEME_ERROR_KIND_GENERAL, message, args, 0, 1,
                            error.position, args[1])
              : SCHEME_ERROR_OUT_OF_MEMORY;
    }
  }
  scheme_source_map_free(map);
  return s;
}

/* An empty environment that the standard one stands behind. */
SCHEME__PRIMITIVE(p_make_environment) {
  scheme_value env = scheme_vm_environment(vm);
  scheme_value system = scheme__environment_of(env)->system;
  if (scheme_is_false(system))
    system = env;
  if (!scheme_make_environment(scheme__vm_gc(vm), result))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme__environment_of(*result)->system = system;
  scheme__gc_write_barrier(scheme__vm_gc(vm), scheme__object_of(*result),
                           system);
  return SCHEME_OK;
}

SCHEME__PRIMITIVE(p_interaction_environment) {
  *result = scheme_vm_environment(vm);
  return SCHEME_OK;
}

#define ANY SCHEME_ANY_ARGS

const scheme__builtin scheme__control_builtins[] = {
    {"procedure?", p_procedure_p, 1, 1},
    {"apply", p_apply, 2, ANY},
    {"%arity-accepts?", p_arity_accepts_p, 2, 2},
    {"values", p_values, 0, ANY},
    {"%apply-values", p_apply_values, 2, 2},
    {"call-with-current-continuation", p_call_cc, 1, 1},
    {"call/cc", p_call_cc, 1, 1},
    {"%resume", p_resume, 2, 2},
    {"%continuation-winders", p_continuation_winders, 1, 1},
    {"%winders", p_winders, 0, 0},
    {"%set-winders!", p_set_winders, 1, 1},
    {"%handlers", p_handlers, 0, 0},
    {"%set-handlers!", p_set_handlers, 1, 1},
    {"%uncaught", p_uncaught, 1, 1},
    {"error", p_error, 1, ANY},
    {"error-object?", p_error_object_p, 1, 1},
    {"error-object-message", p_error_object_message, 1, 1},
    {"error-object-irritants", p_error_object_irritants, 1, 1},
    {"read-error?", p_read_error_p, 1, 1},
    {"file-error?", p_file_error_p, 1, 1},
    {"eval", p_eval, 1, 2},
    {"interaction-environment", p_interaction_environment, 0, 0},
    {"%compile-next", p_compile_next, 3, 3},
    {"%make-environment", p_make_environment, 0, 0},
};

const size_t scheme__control_builtin_count =
    sizeof(scheme__control_builtins) / sizeof(*scheme__control_builtins);
