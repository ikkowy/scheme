/*
 * What an instance may spend on running programs: steps, time, and a stop
 * that another thread may request.
 */

#ifndef SCHEME_BUDGET_H
#define SCHEME_BUDGET_H

#include "value.h"

#include <stdatomic.h>
#include <time.h>

/*
 * Every closure entry, loop iteration and continuation call is a step, and
 * so is every task of the compiler. Every so many steps, the budget checks
 * the limits.
 */
typedef struct {
  size_t ticks; /* steps before the next check */
  size_t fuel;  /* steps left beyond ticks; SIZE_MAX means no limit */
  bool has_deadline;
  struct timespec deadline;
  atomic_bool interrupt;
} scheme__budget;

void scheme__budget_init(scheme__budget *b);

/** Checks the limits and lets more steps go; called when ticks are out. */
scheme_status scheme__budget_check(scheme__budget *b);

/**
 * Takes a step.
 *
 * @return SCHEME_ERROR_STEP_LIMIT, SCHEME_ERROR_TIMEOUT or
 *         SCHEME_ERROR_INTERRUPTED if the step is beyond what is allowed.
 */
static inline scheme_status scheme__budget_step(scheme__budget *b) {
  if (b->ticks == 0)
    return scheme__budget_check(b);
  b->ticks--;
  return SCHEME_OK;
}

/** Allows steps more steps; SIZE_MAX means no limit. */
void scheme__budget_set_fuel(scheme__budget *b, size_t steps);

/** The steps left; SIZE_MAX if there is no limit. */
size_t scheme__budget_fuel(const scheme__budget *b);

/** Ends running programs at the time, or never if it is NULL. */
void scheme__budget_set_deadline(scheme__budget *b,
                                 const struct timespec *deadline);

/** Requests a stop at the next check; safe to call from any thread. */
void scheme__budget_interrupt(scheme__budget *b);

#endif
