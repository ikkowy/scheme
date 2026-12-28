/*
 * Virtual machine: evaluates compiled code with the standard procedures.
 *
 * The machine keeps its frames on a stack of its own, so evaluation never
 * recurses in C, and calls in tail position do not grow the stack. Errors
 * are raised as Scheme exceptions; one that no handler takes ends the
 * evaluation with SCHEME_ERROR_UNCAUGHT.
 *
 * The machine registers roots with the collector when it is created and
 * releases them when it is freed, so roots registered in between must be
 * released before.
 */

#ifndef SCHEME_VM_H
#define SCHEME_VM_H

#include "compiler.h"

typedef struct scheme_vm scheme_vm;

/**
 * Creates a machine whose current ports are the given ones, with a global
 * environment holding the standard procedures.
 */
scheme_status scheme_vm_new(scheme_gc *gc, scheme_value input,
                            scheme_value output, scheme_value error,
                            scheme_vm **out);

/** Accepts NULL. */
void scheme_vm_free(scheme_vm *vm);

scheme_value scheme_vm_environment(const scheme_vm *vm);

/**
 * Evaluates a top-level form. The result stays protected until the next
 * evaluation. An expression that returns other than one value yields an
 * object for which scheme_vm_value_count() tells how many there are.
 *
 * @param map    Where the form came from, for error positions; may be NULL.
 * @param error  Describes a syntax error; may be NULL.
 * @return SCHEME_ERROR_SYNTAX for a malformed form, SCHEME_ERROR_UNCAUGHT
 *         for an exception no handler took, or SCHEME_ERROR_OUT_OF_MEMORY.
 */
scheme_status scheme_vm_eval(scheme_vm *vm, scheme_value form,
                             const scheme_source_map *map, scheme_value *result,
                             scheme_syntax_error *error);

/** Like scheme_vm_eval(), in another environment. */
scheme_status scheme__vm_eval_in(scheme_vm *vm, scheme_value env,
                                 scheme_value form,
                                 const scheme_source_map *map,
                                 scheme_value *result,
                                 scheme_syntax_error *error);

/** Calls a procedure with a list of arguments, like scheme_vm_eval(). */
scheme_status scheme_vm_apply(scheme_vm *vm, scheme_value procedure,
                              scheme_value args, scheme_value *result);

/**
 * Sets what command-line returns: the program's name and arguments, as
 * main() receives them.
 */
scheme_status scheme_vm_set_command_line(scheme_vm *vm, int argc,
                                         char *const argv[]);

/** The status the program asked for when an evaluation gave SCHEME_EXIT. */
int scheme_vm_exit_code(const scheme_vm *vm);

/** The object raised by the last evaluation that was not handled. */
scheme_value scheme_vm_raised(const scheme_vm *vm);

/** The slots of each entry of a trace. */
enum { SCHEME__TRACE_SLOTS = 7 };

/**
 * The calls that led to where the last evaluation failed, if an exception
 * was not handled or a limit or an interrupt ended it, innermost first;
 * #f if there are none or memory was short. Calls in tail position leave
 * none. A vector: the number of calls left out after the entries, then for
 * each entry SCHEME__TRACE_SLOTS slots: the procedure's name, a symbol or
 * #f, or #t for a top-level form, the name of the file, a symbol or #f, the
 * line and column of the call or of where it failed, how often it repeats
 * in a row, as recursion makes, how many entries a cycle of calls starting
 * there takes, as mutual recursion makes: 1 for none, and 0 for the
 * entries inside a cycle, and how often the cycle repeats.
 */
scheme_value scheme_vm_trace(const scheme_vm *vm);

/** How many values a result holds. */
size_t scheme_vm_value_count(scheme_value result);

/** Value k of a result; k must be less than its count. */
scheme_value scheme_vm_value(scheme_value result, size_t k);

/**
 * Limits the stack to the given number of slots; deeper calls raise a
 * stack overflow error.
 */
void scheme__vm_set_stack_limit(scheme_vm *vm, size_t slots);

/**
 * Limits the steps of all later evaluation, so that an endless loop ends;
 * once they are used up, evaluation fails with SCHEME_ERROR_STEP_LIMIT.
 * SIZE_MAX means no limit, the default.
 */
void scheme__vm_set_fuel(scheme_vm *vm, size_t steps);

#endif
