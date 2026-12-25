/*
 * The interpreter as a library: instances that run Scheme programs in
 * isolation from each other and from the host.
 *
 * An instance owns its heap and its definitions; nothing is shared between
 * instances. One thread at a time may use an instance, while different
 * instances may run on different threads at once.
 *
 * A program reaches beyond its instance only through the capabilities the
 * host grants and the procedures the host defines. All limits are optional.
 * A program that exceeds one ends its evaluation, which it cannot prevent,
 * and the instance stays usable.
 *
 * Nothing aborts the process but the system running out of memory in the
 * middle of a garbage collection. For untrusted programs, running the host
 * in a process of its own with restricted system calls adds a second line
 * of defense.
 */

#ifndef SCHEME_H
#define SCHEME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct scheme_instance scheme_instance;

/** What a program may reach beyond its instance. */
enum {
  /* Opening, testing and deleting files, and loading and including them. */
  SCHEME_ALLOW_FILES = 1,
  /* The command line, environment variables, and exit. */
  SCHEME_ALLOW_PROCESS = 2,
  /* The clocks. */
  SCHEME_ALLOW_TIME = 4
};

/** Which output a program writes to. */
typedef enum { SCHEME_OUTPUT, SCHEME_ERROR_OUTPUT } scheme_stream;

/**
 * Settings of an instance. Zero in a field means no limit, or nothing
 * granted, so that a configuration of zeros is a strict sandbox.
 */
typedef struct {
  /* Bytes the heap may hold, the standard library included. A collection
   * may briefly need about as much again. */
  size_t memory_limit;
  /* Stack slots of nested calls that have not returned. */
  size_t stack_limit;
  /* Steps per evaluation: calls, loop iterations and compiler tasks. */
  size_t step_limit;
  /* Seconds per evaluation, checked like the steps. */
  double time_limit;
  /* Bits of an exact integer that arithmetic may produce; a larger result
   * fails as if memory were exhausted. With a memory limit, at most a
   * quarter of it. The limits on steps and time are checked between
   * operations, and some operations take time that grows with the square
   * of the size, such as number->string, which takes seconds beyond about
   * 200000 bits. Against hostile programs, 65536 bits keep every operation
   * short. */
  size_t number_bits;
  /* Bytes per evaluation written to both outputs together; more fail. */
  size_t output_limit;
  /* The SCHEME_ALLOW_ flags granted. */
  unsigned capabilities;
  /* Directories, separated by colons, to search for libraries; may be
   * NULL. Takes effect only with SCHEME_ALLOW_FILES. */
  const char *library_path;

  /**
   * Takes len bytes of UTF-8 that the program wrote. May be NULL to
   * discard output.
   *
   * @return false if writing failed, which the program sees as an error.
   */
  bool (*write)(void *data, scheme_stream stream, const char *text, size_t len);
  /**
   * Reads at most cap bytes into buf for the program's input and sets
   * *count, or sets it to zero at the end of input. May be NULL for no
   * input.
   *
   * @return false if reading failed.
   */
  bool (*read)(void *data, char *buf, size_t cap, size_t *count);
  /* Passed to write and read. */
  void *data;
} scheme_config;

/** How an evaluation ended. */
typedef enum {
  SCHEME_RESULT_OK,
  /* A syntax error, or an error the program did not handle. */
  SCHEME_RESULT_ERROR,
  SCHEME_RESULT_OUT_OF_MEMORY,
  SCHEME_RESULT_STEP_LIMIT,
  SCHEME_RESULT_TIMEOUT,
  SCHEME_RESULT_INTERRUPTED,
  /* The program called exit; see scheme_instance_exit_code(). */
  SCHEME_RESULT_EXIT
} scheme_result;

/**
 * Makes an instance with the standard library loaded.
 *
 * @param config the settings, copied; NULL for zeros.
 * @return NULL if memory is exhausted or the memory limit is too small.
 */
scheme_instance *scheme_instance_new(const scheme_config *config);

/** Releases an instance. Accepts NULL. */
void scheme_instance_free(scheme_instance *instance);

/**
 * Evaluates the forms in len bytes of UTF-8 one after the other, stopping
 * at the first that fails. Definitions stay for later evaluations.
 *
 * @param text_out if not NULL, receives a string to release with free():
 *        the values of the last form written one per line, or a message
 *        telling why the evaluation ended. If the memory left does not
 *        suffice for it, the result is SCHEME_RESULT_OUT_OF_MEMORY.
 */
scheme_result scheme_instance_eval(scheme_instance *instance, const char *text,
                                   size_t len, char **text_out);

/**
 * Stops the evaluation running in the instance, or the next one if none
 * runs. Safe to call from any thread while the instance exists.
 */
void scheme_instance_interrupt(scheme_instance *instance);

/** The exit code a program asked for, after SCHEME_RESULT_EXIT. */
int scheme_instance_exit_code(const scheme_instance *instance);

/**
 * A call of a host procedure. It and everything obtained from it are valid
 * only until the procedure returns.
 */
typedef struct scheme_call scheme_call;

/** The kind of an argument. */
typedef enum {
  SCHEME_KIND_OTHER,
  SCHEME_KIND_BOOLEAN,
  SCHEME_KIND_INTEGER,
  SCHEME_KIND_REAL,
  SCHEME_KIND_STRING
} scheme_kind;

/**
 * A procedure written by the host. It must not evaluate in the instance
 * that calls it.
 *
 * @return true with the result set, unspecified if none was; false to
 *         raise an error, with the message from scheme_call_fail().
 */
typedef bool scheme_host_procedure(scheme_call *call, void *data);

/**
 * Defines a procedure named by the UTF-8 text name for later evaluations.
 * max_args may be SIZE_MAX for any number of arguments.
 *
 * @return false if memory is exhausted.
 */
bool scheme_instance_define(scheme_instance *instance, const char *name,
                            size_t min_args, size_t max_args,
                            scheme_host_procedure *procedure, void *data);

size_t scheme_call_arg_count(const scheme_call *call);

scheme_kind scheme_call_arg_kind(const scheme_call *call, size_t k);

/** @return false unless argument k is a boolean. */
bool scheme_call_arg_boolean(const scheme_call *call, size_t k, bool *out);

/** @return false unless argument k is an exact integer that fits. */
bool scheme_call_arg_integer(const scheme_call *call, size_t k, int64_t *out);

/** @return false unless argument k is a real number. */
bool scheme_call_arg_real(const scheme_call *call, size_t k, double *out);

/**
 * The UTF-8 text of argument k, terminated by NUL, with its length in
 * *len unless len is NULL.
 *
 * @return NULL unless argument k is a string, or if memory is exhausted.
 */
const char *scheme_call_arg_string(scheme_call *call, size_t k, size_t *len);

void scheme_call_return_boolean(scheme_call *call, bool value);

/** @return false if memory is exhausted. */
bool scheme_call_return_integer(scheme_call *call, int64_t value);

/** @return false if memory is exhausted. */
bool scheme_call_return_real(scheme_call *call, double value);

/** Returns a string of len bytes of UTF-8; false if memory is exhausted. */
bool scheme_call_return_string(scheme_call *call, const char *text, size_t len);

/** Sets the message of the error raised when the procedure returns false. */
void scheme_call_fail(scheme_call *call, const char *message);

#endif
