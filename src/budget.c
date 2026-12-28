#include "budget.h"

/* Steps between checks: few enough to stop soon, many enough to be cheap. */
enum { SLICE = 1 << 14 };

void scheme__budget_init(scheme__budget *b) {
  b->ticks = SLICE;
  b->fuel = SIZE_MAX;
  b->has_deadline = false;
  atomic_init(&b->interrupt, false);
  b->stop = SCHEME_OK;
  b->work = 0;
}

static bool is_past(const struct timespec *deadline) {
  struct timespec now;
  if (timespec_get(&now, TIME_UTC) != TIME_UTC)
    return false;
  return now.tv_sec > deadline->tv_sec ||
         (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec);
}

scheme_status scheme__budget_check(scheme__budget *b) {
  if (b->stop != SCHEME_OK)
    return b->stop;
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

scheme_status scheme__budget_steps(scheme__budget *b, size_t count) {
  /* Without a limit on steps, one check stands for them all. */
  if (b->fuel == SIZE_MAX && count > b->ticks) {
    b->ticks = 0;
    return scheme__budget_check(b);
  }
  while (count > 0) {
    if (b->ticks == 0) {
      scheme_status s = scheme__budget_check(b);
      if (s != SCHEME_OK)
        return s;
      count--;
    }
    size_t n = count < b->ticks ? count : b->ticks;
    b->ticks -= n;
    count -= n;
  }
  return SCHEME_OK;
}

void scheme__budget_poll(scheme__budget *b) {
  /* The steps not taken yet go back, so that the count stays exact. */
  if (b->fuel != SIZE_MAX)
    b->fuel += b->ticks;
  b->ticks = 0;
  b->work = 0;
}

scheme_status scheme__budget_due(scheme__budget *b) {
  if (b->ticks != 0 || b->work != 0)
    return SCHEME_OK;
  /* Once until the next poll. */
  b->work = 1;
  if (b->stop != SCHEME_OK)
    return b->stop;
  if (atomic_exchange(&b->interrupt, false))
    return SCHEME_ERROR_INTERRUPTED;
  if (b->has_deadline && is_past(&b->deadline))
    return SCHEME_ERROR_TIMEOUT;
  return SCHEME_OK;
}

void scheme__budget_set_fuel(scheme__budget *b, size_t steps) {
  b->fuel = steps;
  b->ticks = 0;
}

void scheme__budget_set_deadline(scheme__budget *b,
                                 const struct timespec *deadline) {
  b->has_deadline = deadline != NULL;
  if (deadline != NULL)
    b->deadline = *deadline;
  b->ticks = 0;
}

void scheme__budget_stop(scheme__budget *b, scheme_status status) {
  b->stop = status;
  b->ticks = 0;
}

void scheme__budget_interrupt(scheme__budget *b) {
  atomic_store(&b->interrupt, true);
}
