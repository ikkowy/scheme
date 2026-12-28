/*
 * Modules: libraries in C added to a machine through the table of
 * functions of scheme_module.h.
 */

#ifndef SCHEME_MODULE_INTERNAL_H
#define SCHEME_MODULE_INTERNAL_H

#include "foreign.h"
#include "vm.h"

typedef struct scheme__modules scheme__modules;

/**
 * The modules of a machine, which registers roots that must be released
 * before those of the machine.
 *
 * @return NULL if memory is exhausted.
 */
scheme__modules *scheme__modules_new(scheme_vm *vm);

/**
 * Releases the modules, before the machine. Their procedures must not run
 * any more. Accepts NULL.
 */
void scheme__modules_free(scheme__modules *m);

/**
 * Adds a module: checks its version and runs its init, outside of any
 * evaluation of the machine.
 *
 * @param message receives why it failed, malloc'd, or NULL if memory was
 *        short for it.
 * @return SCHEME_OK, a failure that scheme__is_fatal() accepts, or
 *         SCHEME_ERROR_UNCAUGHT for a failure that *message tells.
 */
scheme_status scheme__modules_add(scheme__modules *m,
                                  const scheme_module *module, char **message);

#endif
