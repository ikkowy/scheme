/*
 * Internal interface between the virtual machine and the standard
 * procedures written in C.
 */

#ifndef SCHEME_BUILTINS_H
#define SCHEME_BUILTINS_H

#include "procedure.h"
#include "vm.h"

typedef struct {
  const char *name;
  scheme_primitive_fn *fn;
  size_t min_args;
  size_t max_args;
} scheme__builtin;

/** Defines a primitive with the parameters of scheme_primitive_fn. */
#define SCHEME__PRIMITIVE(name)                                                \
  static scheme_status name(scheme_vm *vm, scheme_value *args, size_t argc,    \
                            scheme_value *result)

/** Defines a primitive of one argument that tells whether test() holds. */
#define SCHEME__PREDICATE(name, test)                                          \
  SCHEME__PRIMITIVE(name) {                                                    \
    *result = scheme_make_boolean(test(args[0]));                              \
    return SCHEME_OK;                                                          \
  }

static inline scheme_status scheme__out_of_memory_unless(bool ok) {
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

extern const scheme__builtin scheme__base_builtins[];
extern const size_t scheme__base_builtin_count;
extern const scheme__builtin scheme__number_builtins[];
extern const size_t scheme__number_builtin_count;
extern const scheme__builtin scheme__text_builtins[];
extern const size_t scheme__text_builtin_count;
extern const scheme__builtin scheme__vector_builtins[];
extern const size_t scheme__vector_builtin_count;
extern const scheme__builtin scheme__port_builtins[];
extern const size_t scheme__port_builtin_count;
extern const scheme__builtin scheme__control_builtins[];
extern const size_t scheme__control_builtin_count;
extern const scheme__builtin scheme__record_builtins[];
extern const size_t scheme__record_builtin_count;
extern const scheme__builtin scheme__system_builtins[];
extern const size_t scheme__system_builtin_count;

/* Scheme source of the standard procedures that call procedures. */
extern const unsigned char scheme__prelude[];
extern const size_t scheme__prelude_size;

/* Registers of the machine that the standard procedures use. */
typedef enum {
  SCHEME__VM_WINDERS,  /* the dynamic-wind entries in effect */
  SCHEME__VM_HANDLERS, /* the exception handlers in effect */
  SCHEME__VM_INPUT,
  SCHEME__VM_OUTPUT,
  SCHEME__VM_ERROR,
  SCHEME__VM_COMMAND_LINE, /* a list of strings */
  SCHEME__VM_REGISTER_COUNT
} scheme__vm_register;

scheme_gc *scheme__vm_gc(scheme_vm *vm);

/** Notes work of the running primitive; see scheme__budget_work(). */
static inline void scheme__vm_work(scheme_vm *vm, size_t amount) {
  scheme__budget_work(scheme__gc_budget(scheme__vm_gc(vm)), amount);
}

/** The data of the running primitive. */
void *scheme__vm_primitive_data(scheme_vm *vm);

/** The running primitive. */
scheme_value scheme__vm_primitive(const scheme_vm *vm);

scheme_value scheme__vm_get(const scheme_vm *vm, scheme__vm_register r);

void scheme__vm_set(scheme_vm *vm, scheme__vm_register r, scheme_value v);

/** Fails, naming the argument at fault in the error. */
scheme_status scheme__vm_bad_argument(scheme_vm *vm, size_t index,
                                      scheme_status status);

/** Fails with a message, formatted like printf(). */
scheme_status scheme__vm_fail(scheme_vm *vm, scheme_status status,
                              const char *format, ...);

/**
 * Makes the running primitive return by calling proc in its place. The
 * arguments are count of the primitive's arguments from index first on,
 * followed by the elements of a list. The primitive's arguments must not
 * be used afterwards.
 */
scheme_status scheme__vm_tail_call(scheme_vm *vm, scheme_value proc,
                                   size_t first, size_t count,
                                   scheme_value list);

/** The continuation of the running primitive's call. */
scheme_status scheme__vm_capture(scheme_vm *vm, scheme_value *out);

/** Makes the running primitive return value to continuation k instead. */
scheme_status scheme__vm_resume(scheme_vm *vm, scheme_value k,
                                scheme_value value);

/** Makes the running primitive raise obj, which cannot be continued. */
scheme_status scheme__vm_raise(scheme_vm *vm, scheme_value obj);

/**
 * Makes the running primitive raise an error object with len bytes of
 * UTF-8 as its message, a list of irritants and tag, or #f.
 */
scheme_status scheme__vm_raise_error(scheme_vm *vm, scheme_value tag,
                                     const uint8_t *message, size_t len,
                                     scheme_value irritants);

/** Ends the evaluation because no handler took obj. */
void scheme__vm_stop(scheme_vm *vm, scheme_value obj);

/**
 * Like scheme__vm_stop(), noting the calls that led here first, which may
 * collect; obj is a root, such as an argument.
 */
void scheme__vm_uncaught(scheme_vm *vm, scheme_value *obj);

/** Ends the evaluation because the program exits with obj. */
void scheme__vm_exit(scheme_vm *vm, scheme_value obj);

/**
 * Where the running primitive was called from, line 0 if unknown, and the
 * name of the file, a symbol, or #f.
 */
scheme_lexer_position scheme__vm_position(const scheme_vm *vm,
                                          scheme_value *file);

/* Helpers for checking arguments. */

static inline scheme_status scheme__expect(scheme_vm *vm, bool ok,
                                           size_t index) {
  return ok ? SCHEME_OK
            : scheme__vm_bad_argument(vm, index, SCHEME_ERROR_WRONG_TYPE);
}

/** Argument index as an exact integer from 0 to limit. */
scheme_status scheme__index(scheme_vm *vm, const scheme_value *args,
                            size_t index, size_t limit, size_t *out);

/** Argument index as the index of an element of a sequence. */
scheme_status scheme__element(scheme_vm *vm, const scheme_value *args,
                              size_t index, size_t length, size_t *out);

/**
 * The optional start and end at args[index] and args[index + 1] of a
 * sequence of the given length; they default to all of it.
 */
scheme_status scheme__range(scheme_vm *vm, const scheme_value *args,
                            size_t argc, size_t index, size_t length,
                            size_t *start, size_t *end);

/** The port at args[index], or the current one of register r. */
scheme_value scheme__port_argument(scheme_vm *vm, const scheme_value *args,
                                   size_t argc, size_t index,
                                   scheme__vm_register r);

/** Checks that a value may be modified. */
static inline scheme_status scheme__mutable(scheme_vm *vm, scheme_value v,
                                            size_t index) {
  return scheme_is_immutable(v)
             ? scheme__vm_bad_argument(vm, index, SCHEME_ERROR_IMMUTABLE)
             : SCHEME_OK;
}

/** Builds a list of count values from an array of roots. */
bool scheme__list_from(scheme_gc *gc, const scheme_value *values, size_t count,
                       scheme_value *out);

/** Corresponds to eqv? in Scheme. */
bool scheme__is_eqv(scheme_value a, scheme_value b);

/**
 * Corresponds to equal? in Scheme, adding to *work how much it did. It
 * never collects, so it may fail for lack of memory that a collection
 * would free.
 */
scheme_status scheme__is_equal(scheme_gc *gc, scheme_value a, scheme_value b,
                               bool *out, size_t *work);

#endif
