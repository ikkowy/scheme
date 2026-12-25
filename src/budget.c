#include "budget.h"

/* Steps between checks: few enough to stop soon, many enough to be cheap. */
enum { SLICE = 1 << 14 };

void scheme__budget_init(scheme__budget *b) {
  b->ticks = SLICE;
  b->fuel = SIZE_MAX;
  b->has_deadline = false;
  atomic_init(&b->interrupt, false);
}

static bool is_past(const struct timespec *deadline) {
  struct timespec now;
  if (timespec_get(&now, TIME_UTC) != TIME_UTC)
    return false;
  return now.tv_sec > deadline->tv_sec ||
         (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec);
}

scheme_status scheme__budget_check(scheme__budget *b) {
  if (atomic_exchange(&b->interrupt, false))
    return SCHEME_ERROR_INTERRUPTED;
  if (b->has_deadline && is_past(&b->deadline))
    return SCHEME_ERROR_TIMEOUT;
  size_t slice = SLICE;
  if (b->fuel != SIZE_MAX) {
    if (b->fuel == 0)
      return SCHEME_ERROR_STEP_LIMIT;
    if (slice > b->fuel)
      slice = b->fuel;
    b->fuel -= slice;
  }
  /* This step takes one of them. */
  b->ticks = slice - 1;
  return SCHEME_OK;
}

void scheme__budget_set_fuel(scheme__budget *b, size_t steps) {
  b->fuel = steps;
  b->ticks = 0;
}

size_t scheme__budget_fuel(const scheme__budget *b) {
  return b->fuel == SIZE_MAX ? SIZE_MAX : b->fuel + b->ticks;
}

void scheme__budget_set_deadline(scheme__budget *b,
                                 const struct timespec *deadline) {
  b->has_deadline = deadline != NULL;
  if (deadline != NULL)
    b->deadline = *deadline;
  b->ticks = 0;
}

void scheme__budget_interrupt(scheme__budget *b) {
  atomic_store(&b->interrupt, true);
}
