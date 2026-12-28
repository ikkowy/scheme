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
  scheme_status stop; /* ends the run at the next step unless SCHEME_OK */
  size_t work;        /* done within single steps since the last check */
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

/** Takes count steps, like scheme__budget_step() as often. */
scheme_status scheme__budget_steps(scheme__budget *b, size_t count);

/** Makes the next step check the limits, without counting more steps. */
void scheme__budget_poll(scheme__budget *b);

/**
 * Notes work that a single step did, such as filling a large vector, so
 * that much of it makes the next step check the time and interrupts.
 */
static inline void scheme__budget_work(scheme__budget *b, size_t amount) {
  enum { WORK_SLICE = 1 << 20 };
  if (amount >= WORK_SLICE - b->work)
    scheme__budget_poll(b);
  else
    b->work += amount;
}

/**
 * Checks the stop, interrupts and the time once work has asked for a check,
 * without taking a step, for work whose steps must not be counted.
 */
scheme_status scheme__budget_due(scheme__budget *b);

/** Allows steps more steps; SIZE_MAX means no limit. */
void scheme__budget_set_fuel(scheme__budget *b, size_t steps);

/** Ends running programs at the time, or never if it is NULL. */
void scheme__budget_set_deadline(scheme__budget *b,
                                 const struct timespec *deadline);

/**
 * Ends running programs at the next step with status, a failure that
 * scheme__is_fatal() accepts, or lets them run again with SCHEME_OK.
 */
void scheme__budget_stop(scheme__budget *b, scheme_status status);

/** Requests a stop at the next check; safe to call from any thread. */
void scheme__budget_interrupt(scheme__budget *b);

#endif
