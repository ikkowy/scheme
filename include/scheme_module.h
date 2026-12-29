/*
 * Modules: libraries written in C that a host adds to an instance, built
 * apart from the interpreter and linked against nothing of it.
 *
 * A module reaches the interpreter only through the table of functions it
 * is given, and holds Scheme values only through handles, which the
 * interpreter keeps up to date as its collector moves objects. A module
 * built against one version of this header works with every later version
 * of the same major version, whether the interpreter is linked statically
 * or as a shared library.
 *
 * Modules are trusted code, chosen by the host: the table guards against
 * mistakes, such as a value of the wrong type, not against malice. Programs
 * see a module's libraries only after the host added it, and never cause a
 * module to be loaded.
 *
 * What a module allocates through the table counts toward the memory limit
 * of its instance, and long work must be reported with work(), so that the
 * limits of the instance hold for modules as for the rest of a program. A
 * native procedure must not call itself or other code that calls the table
 * recursively in C; Scheme procedures are called through call() instead.
 */

#ifndef SCHEME_MODULE_H
#define SCHEME_MODULE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SCHEME_MODULE_MAJOR 1
#define SCHEME_MODULE_MINOR 1

/** The state of one call of a native procedure, or of a module's init. */
typedef struct scheme_context scheme_context;

/**
 * A Scheme value held for a module. Handles belong to the call that made
 * them and are released when it returns, or earlier by release(). 0 is no
 * value, which functions that fail return.
 */
typedef uint32_t scheme_handle;

/** What a native procedure asks the interpreter to do when it returns. */
typedef enum {
  /* Return the value set by give(), or an unspecified value. */
  SCHEME_NATIVE_RETURN,
  /* Raise what raise(), fail(), fail_kind() or fail_argument() set. */
  SCHEME_NATIVE_RAISE,
  /* Call the procedure set by call() or tail_call(). */
  SCHEME_NATIVE_CALL,
  /*
   * End the evaluation, as memory exhausted, a limit or an interrupt
   * requires; any other result counts as this after such a failure.
   */
  SCHEME_NATIVE_STOP
} scheme_native_result;

/**
 * A procedure written in C. Its arguments are handles 1 to argc; data is
 * what the procedure was made with.
 */
typedef scheme_native_result scheme_native_fn(scheme_context *cx, size_t argc,
                                              void *data);

/** The kind of a value. */
typedef enum {
  SCHEME_VALUE_OTHER,
  SCHEME_VALUE_BOOLEAN,
  SCHEME_VALUE_NULL,
  SCHEME_VALUE_PAIR,
  SCHEME_VALUE_SYMBOL,
  SCHEME_VALUE_STRING,
  SCHEME_VALUE_CHAR,
  SCHEME_VALUE_EXACT_INTEGER,
  /* A number other than an exact integer. */
  SCHEME_VALUE_NUMBER,
  SCHEME_VALUE_VECTOR,
  SCHEME_VALUE_BYTEVECTOR,
  SCHEME_VALUE_PROCEDURE,
  SCHEME_VALUE_PORT,
  SCHEME_VALUE_EOF,
  SCHEME_VALUE_UNSPECIFIED,
  /* An object of a type that a module defined. */
  SCHEME_VALUE_OBJECT
} scheme_value_kind;

/** Values every instance has. */
typedef enum {
  SCHEME_CONSTANT_FALSE,
  SCHEME_CONSTANT_TRUE,
  SCHEME_CONSTANT_NULL,
  SCHEME_CONSTANT_EOF,
  SCHEME_CONSTANT_UNSPECIFIED
} scheme_constant;

/**
 * A type of object that a module defines, identified by the address of
 * this description, which must stay valid while instances hold objects of
 * the type. Its objects hold a fixed number of slots for Scheme values,
 * which the collector traces, and a block of native memory, which never
 * moves and which the module may use as it likes but must not keep Scheme
 * values in.
 */
typedef struct {
  /* sizeof(scheme_object_type), for later additions. */
  size_t size;
  /* For printing, as #<name>; UTF-8. */
  const char *name;
  /*
   * Called when an object with native memory is collected or its instance
   * freed, to release what that memory refers to beyond the interpreter;
   * may be NULL.
   * Must not call the table.
   */
  void (*finalize)(void *native);
} scheme_object_type;

/** When the collector may change the identity hash of a value. */
typedef enum {
  SCHEME_HASH_STABLE, /* never */
  SCHEME_HASH_MAJOR,  /* at the collections that major_moves() counts */
  SCHEME_HASH_ANY     /* at any collection, until it survived a few */
} scheme_hash_life;

/** Outcome of reading a character from a port. */
typedef enum {
  SCHEME_READ_CHAR,
  SCHEME_READ_EOF,
  /* The port is not an open textual input port, or reading failed. */
  SCHEME_READ_FAILED
} scheme_read_status;

/**
 * The functions of the interpreter. New functions are added at the end
 * only, and size tells how many there are.
 *
 * A function that allocates returns 0 if memory is exhausted or a limit of
 * the instance, such as on the size of integers, is reached, after which
 * the caller must return SCHEME_NATIVE_STOP: memory exhausted ends the
 * evaluation, while a limit raises an error that programs may handle. A
 * function that reads a value of the wrong kind returns 0 or false and
 * changes nothing. Handles that are not valid, text that is not UTF-8,
 * other arguments that a function does not allow, such as a code point
 * that is not a Unicode scalar value, and calls out of place are mistakes:
 * the function fails, and when the call returns, it raises an error that
 * tells the first mistake.
 */
typedef struct scheme_module_api {
  size_t size;
  int major;
  int minor;

  /* Handles. */

  /** The number of handles the call holds, to release() back to later. */
  size_t (*mark)(scheme_context *cx);
  /** Releases the handles made after mark, which loops need. */
  void (*release)(scheme_context *cx, size_t mark);
  /** A new handle to the same value. */
  scheme_handle (*copy)(scheme_context *cx, scheme_handle h);
  /**
   * Makes h refer to the value of v, so that a loop can keep values in
   * handles made before its mark while it releases the others.
   */
  void (*assign)(scheme_context *cx, scheme_handle h, scheme_handle v);

  /*
   * Results, for native procedures. Each returns what the native
   * procedure must return, and the last one called counts.
   */

  scheme_native_result (*give)(scheme_context *cx, scheme_handle value);
  /** Returns count values. */
  scheme_native_result (*give_values)(scheme_context *cx, size_t count,
                                      const scheme_handle *values);
  /** Raises obj, which cannot be continued. */
  scheme_native_result (*raise)(scheme_context *cx, scheme_handle obj);
  /**
   * Raises an error object with the message, in UTF-8, and count
   * irritants, as error does. In init, makes init fail with the message.
   */
  scheme_native_result (*fail)(scheme_context *cx, const char *message,
                               size_t count, const scheme_handle *irritants);
  /**
   * Raises an error object, as fail() does, that also carries kind, any
   * value the module chose, so that a predicate of the module can tell its
   * errors apart while error-object? holds for them as for others.
   */
  scheme_native_result (*fail_kind)(scheme_context *cx, scheme_handle kind,
                                    const char *message, size_t count,
                                    const scheme_handle *irritants);
  /** The kind of an error object raised by fail_kind(), or 0. */
  scheme_handle (*error_kind)(scheme_context *cx, scheme_handle obj);
  /** Raises the error of argument k, counted from 1, being of a wrong type. */
  scheme_native_result (*fail_argument)(scheme_context *cx, size_t k);
  /** Returns by calling proc with count arguments in its place. */
  scheme_native_result (*tail_call)(scheme_context *cx, scheme_handle proc,
                                    size_t count, const scheme_handle *args);
  /**
   * Calls proc with count arguments, then resume with state, or #f if it
   * is 0, as its first argument and the values proc returned as the rest,
   * all as a call of its own, in which native_state() gives 0. Nothing of
   * this call survives but state, which resume reaches as handle 1, and
   * data, which resume is given. The call is not nested in C,
   * so it may capture and resume continuations, raise, and take as long as
   * the limits allow. The instance keeps each pair of resume and data it
   * sees, so there should be few, such as fixed functions with fixed data.
   */
  scheme_native_result (*call)(scheme_context *cx, scheme_handle proc,
                               size_t count, const scheme_handle *args,
                               scheme_native_fn *resume, void *data,
                               scheme_handle state);

  /* Limits. */

  /**
   * Counts amount steps toward the step limit, as for the elements of a
   * long loop, and checks the time and interrupts now and then.
   *
   * @return false if the evaluation must end; return SCHEME_NATIVE_STOP
   *         then without calling the table further.
   */
  bool (*work)(scheme_context *cx, size_t amount);
  /** Whether the host granted all of the SCHEME_ALLOW_ flags. */
  bool (*allowed)(scheme_context *cx, unsigned capabilities);

  /* Values. */

  scheme_value_kind (*kind)(scheme_context *cx, scheme_handle h);
  scheme_handle (*constant)(scheme_context *cx, scheme_constant c);
  /** Whether h is anything but #f. */
  bool (*is_true)(scheme_context *cx, scheme_handle h);

  scheme_handle (*make_integer)(scheme_context *cx, int64_t n);
  scheme_handle (*make_real)(scheme_context *cx, double x);
  /**
   * A number from text in the syntax of the reader, exact or inexact as
   * the text says, within the instance's limit on the size of integers;
   * #f if the text is not a number. The radix is 2, 8, 10 or 16.
   */
  scheme_handle (*parse_number)(scheme_context *cx, const char *text,
                                size_t len, int radix);
  /** @return false unless h is an exact integer that fits. */
  bool (*integer_value)(scheme_context *cx, scheme_handle h, int64_t *out);
  /** @return false unless h is a real number. */
  bool (*real_value)(scheme_context *cx, scheme_handle h, double *out);
  /**
   * The number written in radix, 10 for inexact numbers, in a buffer valid
   * until the call ends.
   */
  const char *(*number_text)(scheme_context *cx, scheme_handle h, int radix,
                             size_t *len);

  /** @return 0 unless code_point is a Unicode scalar value. */
  scheme_handle (*make_char)(scheme_context *cx, uint32_t code_point);
  bool (*char_value)(scheme_context *cx, scheme_handle h, uint32_t *out);

  scheme_handle (*make_string)(scheme_context *cx, const char *utf8,
                               size_t len);
  /**
   * The UTF-8 of a string, terminated by NUL, in a buffer valid until the
   * call ends.
   */
  const char *(*string_text)(scheme_context *cx, scheme_handle h, size_t *len);
  /** The number of characters of a string; 0 for anything else. */
  size_t (*string_length)(scheme_context *cx, scheme_handle h);
  bool (*string_ref)(scheme_context *cx, scheme_handle h, size_t k,
                     uint32_t *out);

  scheme_handle (*intern)(scheme_context *cx, const char *utf8, size_t len);
  /**
   * The UTF-8 name of a symbol, terminated by NUL, in a buffer valid until
   * the call ends.
   */
  const char *(*symbol_name)(scheme_context *cx, scheme_handle h, size_t *len);

  scheme_handle (*cons)(scheme_context *cx, scheme_handle car,
                        scheme_handle cdr);
  scheme_handle (*car)(scheme_context *cx, scheme_handle pair);
  scheme_handle (*cdr)(scheme_context *cx, scheme_handle pair);
  /** @return false unless pair is a mutable pair. */
  bool (*set_car)(scheme_context *cx, scheme_handle pair, scheme_handle v);
  bool (*set_cdr)(scheme_context *cx, scheme_handle pair, scheme_handle v);

  scheme_handle (*make_vector)(scheme_context *cx, size_t length,
                               scheme_handle fill);
  /** The number of elements of a vector; 0 for anything else. */
  size_t (*vector_length)(scheme_context *cx, scheme_handle h);
  scheme_handle (*vector_ref)(scheme_context *cx, scheme_handle h, size_t k);
  /** @return false unless h is a mutable vector with an element k. */
  bool (*vector_set)(scheme_context *cx, scheme_handle h, size_t k,
                     scheme_handle v);

  scheme_handle (*make_bytevector)(scheme_context *cx, const uint8_t *bytes,
                                   size_t len);
  size_t (*bytevector_length)(scheme_context *cx, scheme_handle h);
  /** Copies len bytes from index start on into out. */
  bool (*bytevector_copy)(scheme_context *cx, scheme_handle h, size_t start,
                          size_t len, uint8_t *out);

  /*
   * Comparing and hashing. Hashes are keyed per instance, so that programs
   * cannot choose many values of the same hash.
   */

  bool (*eq)(scheme_context *cx, scheme_handle a, scheme_handle b);
  bool (*eqv)(scheme_context *cx, scheme_handle a, scheme_handle b);
  /**
   * equal?, which reports its own work; false with *failed set if the
   * evaluation must end.
   */
  bool (*equal)(scheme_context *cx, scheme_handle a, scheme_handle b,
                bool *failed);
  /**
   * A hash agreeing with eq?, which may change when the collector moves
   * the object; *stable tells whether it never does, as for symbols.
   */
  uint64_t (*hash_eq)(scheme_context *cx, scheme_handle h, bool *stable);
  /** Like hash_eq(), agreeing with eqv?. */
  uint64_t (*hash_eqv)(scheme_context *cx, scheme_handle h, bool *stable);
  /**
   * Counts the collections, which may have moved objects, so that a table
   * of hashes that are not stable is to be rehashed when it changed.
   */
  uint64_t (*moves)(scheme_context *cx);
  /**
   * A hash agreeing with equal?, which looks at a bounded part of the
   * value and never changes while the value does not.
   */
  uint64_t (*hash_equal)(scheme_context *cx, scheme_handle h);
  /**
   * A hash of a string, agreeing with string=?, or with string-ci=? if
   * fold; 0 for anything else.
   */
  uint64_t (*hash_string)(scheme_context *cx, scheme_handle h, bool fold);

  /* Procedures. */

  /**
   * A procedure that calls fn with data, and with state reachable through
   * native_state() during its calls; state may be 0 for none. The name,
   * UTF-8, must stay valid while the instance exists. max_args may be
   * SIZE_MAX for any number.
   */
  scheme_handle (*make_procedure)(scheme_context *cx, const char *name,
                                  size_t min_args, size_t max_args,
                                  scheme_native_fn *fn, void *data,
                                  scheme_handle state);
  /** The state of the running native procedure, or 0 if it has none. */
  scheme_handle (*native_state)(scheme_context *cx);

  /* Objects of types modules define. */

  /**
   * An object of type with slots set to #f and native_size bytes of
   * native memory set to zero.
   */
  scheme_handle (*make_object)(scheme_context *cx,
                               const scheme_object_type *type, size_t slots,
                               size_t native_size);
  /** Whether h is an object of type. */
  bool (*is_object)(scheme_context *cx, scheme_handle h,
                    const scheme_object_type *type);
  /**
   * The native memory of an object of type, NULL for anything else or for
   * none; valid while the object is reachable, as through a handle.
   */
  void *(*object_native)(scheme_context *cx, scheme_handle h,
                         const scheme_object_type *type);
  /** Slot k of an object of type, or 0. */
  scheme_handle (*slot_ref)(scheme_context *cx, scheme_handle obj,
                            const scheme_object_type *type, size_t k);
  bool (*slot_set)(scheme_context *cx, scheme_handle obj,
                   const scheme_object_type *type, size_t k, scheme_handle v);

  /* Ports. */

  scheme_read_status (*read_char)(scheme_context *cx, scheme_handle port,
                                  uint32_t *out);
  scheme_read_status (*peek_char)(scheme_context *cx, scheme_handle port,
                                  uint32_t *out);
  /** @return false unless port is an open textual output port. */
  bool (*write_text)(scheme_context *cx, scheme_handle port, const char *utf8,
                     size_t len);
  scheme_handle (*current_input)(scheme_context *cx);
  scheme_handle (*current_output)(scheme_context *cx);

  /* Definitions, for init only. */

  /**
   * Defines name, UTF-8, in the environment of the module's Scheme code.
   * While init runs, the names defined there make a library named
   * (native), which that code may import and programs never see.
   */
  bool (*define)(scheme_context *cx, const char *name, scheme_handle value);
  /**
   * Evaluates Scheme source, UTF-8, in that environment, which holds the
   * standard procedures, typically define-library forms that make the
   * module's libraries, which programs may then import.
   *
   * @return false if it failed, which makes init fail with the reason.
   */
  bool (*evaluate)(scheme_context *cx, const char *utf8, size_t len);

  /*
   * A value the module keeps for the instance, such as one made by init,
   * reachable in every call; 0 until set.
   */
  scheme_handle (*module_state)(scheme_context *cx);
  void (*set_module_state)(scheme_context *cx, scheme_handle state);

  /* Since version 1.1. */

  /**
   * Counts the collections that may move objects which survived others,
   * fewer than moves() counts, so that a table of hashes that change only
   * then need not look at them after the other collections.
   */
  uint64_t (*major_moves)(scheme_context *cx);
  /**
   * A hash agreeing with eq?, or eqv? if asked, as hash_eq() and
   * hash_eqv() give it, and in *life when the collector may change it.
   */
  uint64_t (*identity_hash)(scheme_context *cx, scheme_handle h, bool eqv,
                            scheme_hash_life *life);
} scheme_module_api;

/**
 * A module, as it describes itself. The interpreter refuses a module of
 * another major version or of a later minor version than its own before
 * calling init; a module that uses functions of later minor versions only
 * when present checks the size of the table itself. The description must
 * stay valid while the instances it was added to exist.
 */
typedef struct scheme_module {
  /* The version of this header the module was built with. */
  int major;
  int minor;
  /* For messages, such as "json"; UTF-8. */
  const char *name;
  /**
   * Prepares the module in an instance: defines its procedures and
   * libraries. Runs outside of evaluations, with no arguments; the results
   * other than fail() are not for it.
   *
   * @return SCHEME_NATIVE_RETURN on success.
   */
  scheme_native_result (*init)(scheme_context *cx,
                               const scheme_module_api *api);
} scheme_module;

/**
 * The function a shared object exports under this name, which a host looks
 * up to add the module.
 */
#define SCHEME_MODULE_ENTRY "scheme_module_entry"
typedef const scheme_module *scheme_module_entry_fn(void);

#endif
