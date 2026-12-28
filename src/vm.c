#include "vm.h"

#include "builtins.h"
#include "bytecode.h"
#include "environment.h"
#include "error_object.h"
#include "number.h"
#include "port.h"
#include "str.h"
#include "symbol.h"
#include "unicode.h"
#include "vector.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The stack holds frames. A call pushes a record of the caller's closure,
 * frame pointer and return address, then the procedure and the arguments.
 * The frame pointer fp indexes the procedure; slot n is at fp + 1 + n.
 * Below fp lies the record that a return restores.
 */

enum {
  INITIAL_STACK = 1024,
  /* Stack kept between evaluations. */
  RETAINED_STACK = 1 << 16,
  /* Room for raising the error when the stack overflows. */
  STACK_RESERVE = 4096,
  /* Entries of a trace; the calls beyond are only counted. */
  TRACE_ENTRIES = 20,
  /* The most calls a cycle in a trace takes. */
  TRACE_CYCLE = 4
};

#define DEFAULT_STACK_LIMIT ((size_t)1 << 24)

enum {
  REG_WINDERS = SCHEME__VM_WINDERS,
  REG_HANDLERS = SCHEME__VM_HANDLERS,
  REG_INPUT = SCHEME__VM_INPUT,
  REG_OUTPUT = SCHEME__VM_OUTPUT,
  REG_ERROR = SCHEME__VM_ERROR,
  REG_COMMAND_LINE = SCHEME__VM_COMMAND_LINE,
  REG_CLOSURE = SCHEME__VM_REGISTER_COUNT,
  REG_ENV,
  REG_RAISE,     /* the procedure raise */
  REG_INVOKE,    /* how continuations are called */
  REG_ABANDON,   /* how parameters are restored after an evaluation failed */
  REG_ABANDONED, /* the winders of the evaluation that failed last */
  REG_RAISED,
  REG_TRACE,       /* of the last evaluation that failed, or #f */
  REG_SYNTAX_FILE, /* keeps the file of a syntax error alive */
  REG_RESULT,
  REG_HALT, /* the closure the outermost call returns to */
  REG_TEMP,
  REG_COUNT
};

typedef enum {
  CONTROL_NONE,
  CONTROL_TAIL_CALL,
  CONTROL_RESUMED,
  CONTROL_STOP
} control;

struct scheme_vm {
  scheme_gc *gc;
  scheme__gc_root stack; /* count is the stack pointer */
  size_t stack_cap;
  size_t stack_limit;
  bool in_reserve;
  scheme_value regs[REG_COUNT];
  scheme__gc_root regs_root;

  const scheme__code *code; /* of the running closure */
  size_t fp;
  size_t pc;
  size_t insn; /* where the running instruction starts */

  size_t call_base; /* the slot of the running primitive */
  control control;
  size_t bad_argument; /* SIZE_MAX if none */
  char message[256];
  bool running;
  bool exiting; /* the stop is an exit */
  scheme__budget *budget;
};

static const scheme_lexer_position NO_POSITION = {0, 0};

#define SP (vm->stack.count)
#define STACK (vm->stack.values)

static void push(scheme_vm *vm, scheme_value v) {
  assert(SP < vm->stack_cap);
  STACK[SP++] = v;
}

static scheme_value constant(const scheme__code *code, size_t k) {
  return scheme_vector_ref(code->constants, k);
}

static size_t fixnum_index(scheme_value v) {
  return (size_t)scheme_fixnum_value(v);
}

typedef enum { ENSURE_OK, ENSURE_OVERFLOW, ENSURE_NO_MEMORY } ensure_result;

/*
 * Makes room for needed slots in all. Values outside the stack and the
 * registers must be rooted, since this may collect.
 */
static ensure_result ensure(scheme_vm *vm, size_t needed) {
  size_t limit = vm->stack_limit + (vm->in_reserve ? STACK_RESERVE : 0);
  if (needed > limit)
    return ENSURE_OVERFLOW;
  if (needed <= vm->stack_cap)
    return ENSURE_OK;
  size_t cap = vm->stack_cap;
  while (cap < needed)
    cap = cap <= limit / 2 ? cap * 2 : limit;
  /* The stack counts toward the heap, so this may collect. */
  size_t more = (cap - vm->stack_cap) * sizeof(scheme_value);
  if (!scheme__gc_charge(vm->gc, more))
    return ENSURE_NO_MEMORY;
  scheme_value *stack = realloc(STACK, cap * sizeof(*stack));
  if (stack == NULL) {
    scheme__gc_release(vm->gc, NULL, more);
    return ENSURE_NO_MEMORY;
  }
  STACK = stack;
  vm->stack_cap = cap;
  return ENSURE_OK;
}

/* The slots a frame of code at fp needs. */
static size_t frame_need(const scheme__code *code, size_t fp) {
  return fp + 1 + code->params + (code->rest ? 1 : 0) + code->locals +
         code->max_depth;
}

/* The position of the instruction at pc, and the name of its file or #f. */
static bool find_line(const scheme__code *code, size_t pc,
                      scheme_lexer_position *out, scheme_value *file) {
  size_t lo = 0, hi = code->line_count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (code->lines[mid].pc < pc) {
      lo = mid + 1;
    } else if (code->lines[mid].pc > pc) {
      hi = mid;
    } else {
      out->line = code->lines[mid].line;
      out->column = code->lines[mid].column;
      *file = code->lines[mid].file != SCHEME__NO_FILE
                  ? constant(code, code->lines[mid].file)
                  : scheme_false();
      return true;
    }
  }
  return false;
}

/*
 * The source position of the running instruction, or of the nearest call
 * up the stack that has one, with the name of its file or #f.
 */
static scheme_lexer_position current_position(const scheme_vm *vm,
                                              scheme_value *file) {
  const scheme__code *code = vm->code;
  size_t pc = vm->insn;
  size_t fp = vm->fp;
  scheme_lexer_position p;
  *file = scheme_false();
  for (;;) {
    if (find_line(code, pc, &p, file))
      return p;
    if (fp < 3)
      return NO_POSITION;
    scheme_value closure = STACK[fp - 3];
    if (scheme_is_eq(closure, vm->regs[REG_HALT]))
      return NO_POSITION;
    code = scheme__code_of(scheme__closure_of(closure)->code);
    pc = fixnum_index(STACK[fp - 1]) - 1;
    fp = fixnum_index(STACK[fp - 2]);
  }
}

/*
 * A call of a trace, repeated times in a row as recursion makes; code and
 * the symbol of its file never move.
 */
typedef struct {
  const scheme__code *code;
  size_t pc;
  scheme_lexer_position position;
  scheme_value file;
  size_t times;
  /* As scheme_vm_trace() tells; the repeats count at the head of a cycle. */
  size_t span;
  size_t repeats;
} trace_entry;

/*
 * The calls of a trace as they are walked, with room for a cycle to show
 * twice before it folds up.
 */
typedef struct {
  trace_entry items[TRACE_ENTRIES + 2 * TRACE_CYCLE];
  size_t len;
  size_t omitted;
  /* Where the entries after the last cycle start. */
  size_t open;
  /* The cycle ending the entries, if any, and how much of it came again. */
  size_t cycle;
  size_t matched;
  bool full;
  /* The call still repeating, not yet added. */
  trace_entry pending;
} trace_walk;

static bool same_call(const trace_entry *a, const trace_entry *b) {
  return a->code == b->code && a->pc == b->pc;
}

static bool same_entry(const trace_entry *a, const trace_entry *b) {
  return same_call(a, b) && a->times == b->times;
}

/* The calls an entry stands for, with those of its cycle. */
static size_t entry_calls(const trace_walk *w, size_t k) {
  const trace_entry *e = &w->items[k];
  size_t calls = 0;
  for (size_t j = 0; j < e->span; j++)
    calls += w->items[k + j].times;
  return calls * e->repeats;
}

static void add_entry(trace_walk *w, const trace_entry *e) {
  if (w->full || w->len == sizeof(w->items) / sizeof(*w->items)) {
    w->full = true;
    w->omitted += e->times;
    return;
  }
  w->items[w->len] = *e;
  w->items[w->len].span = 1;
  w->items[w->len].repeats = 1;
  w->len++;
  /* The shortest cycle that shows twice at the end folds up. */
  for (size_t k = 2; k <= TRACE_CYCLE && 2 * k <= w->len - w->open; k++) {
    size_t i = 0;
    while (i < k &&
           same_entry(&w->items[w->len - 2 * k + i], &w->items[w->len - k + i]))
      i++;
    if (i == k) {
      w->len -= k;
      w->cycle = w->len - k;
      w->items[w->cycle].repeats = 2;
      w->items[w->cycle].span = k;
      for (size_t j = 1; j < k; j++)
        w->items[w->cycle + j].span = 0;
      w->open = w->len;
      w->matched = 0;
      return;
    }
  }
}

/* Ends the cycle at the end, keeping the entries that only began it again. */
static void end_cycle(trace_walk *w) {
  size_t start = w->cycle, matched = w->matched;
  w->matched = 0;
  w->cycle = SIZE_MAX;
  for (size_t j = 0; j < matched; j++) {
    trace_entry e = w->items[start + j];
    add_entry(w, &e);
  }
}

/* Adds a call with the times it repeated in a row. */
static void add_repeated(trace_walk *w, const trace_entry *e) {
  if (w->cycle != SIZE_MAX) {
    size_t span = w->items[w->cycle].span;
    if (same_entry(&w->items[w->cycle + w->matched], e)) {
      if (++w->matched == span) {
        w->items[w->cycle].repeats++;
        w->matched = 0;
      }
      return;
    }
    end_cycle(w);
  }
  add_entry(w, e);
}

/* A call repeating the one before adds to it, so cycles take repeats. */
static void add_call(trace_walk *w, const trace_entry *e) {
  if (w->pending.times > 0 && same_call(&w->pending, e)) {
    w->pending.times++;
    return;
  }
  if (w->pending.times > 0)
    add_repeated(w, &w->pending);
  w->pending = *e;
  w->pending.times = 1;
}

/*
 * Walks the calls with a source position from the running instruction up.
 * A call that repeats the one before, as recursion makes, adds to its
 * count, and so does a cycle of calls, as mutual recursion makes.
 */
static void walk_trace(scheme_vm *vm, trace_walk *w) {
  const scheme__code *code = vm->code;
  size_t pc = vm->insn, fp = vm->fp;
  *w = (trace_walk){.cycle = SIZE_MAX};
  for (;;) {
    trace_entry e = {code, pc, NO_POSITION, scheme_false(), 1, 1, 1};
    if (find_line(code, pc, &e.position, &e.file))
      add_call(w, &e);
    if (fp < 3)
      break;
    scheme_value closure = STACK[fp - 3];
    if (scheme_is_eq(closure, vm->regs[REG_HALT]))
      break;
    code = scheme__code_of(scheme__closure_of(closure)->code);
    pc = fixnum_index(STACK[fp - 1]) - 1;
    fp = fixnum_index(STACK[fp - 2]);
  }
  if (w->pending.times > 0)
    add_repeated(w, &w->pending);
  if (w->cycle != SIZE_MAX)
    end_cycle(w);
}

/* Keeps the trace of the running instruction; none if memory is short. */
static void note_trace(scheme_vm *vm) {
  vm->regs[REG_TRACE] = scheme_false();
  trace_walk w;
  walk_trace(vm, &w);
  /* The first TRACE_ENTRIES entries, with all of a cycle they begin. */
  size_t n = 0;
  while (n < w.len && n < TRACE_ENTRIES)
    n += w.items[n].span;
  for (size_t k = n; k < w.len; k += w.items[k].span)
    w.omitted += entry_calls(&w, k);
  scheme_value trace;
  if (n == 0 || !scheme_make_vector(vm->gc, 1 + SCHEME__TRACE_SLOTS * n,
                                    scheme_false(), &trace))
    return;
  scheme_vector_set(vm->gc, trace, 0, scheme_make_fixnum((intptr_t)w.omitted));
  for (size_t k = 0; k < n; k++) {
    const trace_entry *e = &w.items[k];
    scheme_value slots[SCHEME__TRACE_SLOTS] = {
        e->code->name,
        e->file,
        scheme_make_fixnum((intptr_t)e->position.line),
        scheme_make_fixnum((intptr_t)e->position.column),
        scheme_make_fixnum((intptr_t)e->times),
        scheme_make_fixnum((intptr_t)e->span),
        scheme_make_fixnum((intptr_t)e->repeats)};
    for (size_t j = 0; j < SCHEME__TRACE_SLOTS; j++)
      scheme_vector_set(vm->gc, trace, 1 + SCHEME__TRACE_SLOTS * k + j,
                        slots[j]);
  }
  vm->regs[REG_TRACE] = trace;
}

/* Continues at the record below base with value as the result. */
static void return_to_caller(scheme_vm *vm, size_t base, scheme_value value) {
  scheme_value closure = STACK[base - 3];
  vm->fp = fixnum_index(STACK[base - 2]);
  vm->pc = fixnum_index(STACK[base - 1]);
  SP = base - 3;
  push(vm, value);
  vm->regs[REG_CLOSURE] = closure;
  vm->code = scheme__code_of(scheme__closure_of(closure)->code);
}

static scheme_status call(scheme_vm *vm, size_t base);

/* Calls raise with obj, from the running instruction. */
static scheme_status raise_object(scheme_vm *vm, scheme_value obj) {
  if (!scheme_is_procedure(vm->regs[REG_RAISE])) {
    vm->regs[REG_RAISED] = obj;
    return SCHEME_ERROR_UNCAUGHT;
  }
  SCHEME_GC_PROTECT(vm->gc, obj);
  ensure_result r = ensure(vm, SP + 5);
  if (r == ENSURE_OVERFLOW) {
    vm->in_reserve = true;
    r = ensure(vm, SP + 5);
  }
  SCHEME_GC_UNPROTECT(vm->gc, obj);
  if (r != ENSURE_OK)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  push(vm, vm->regs[REG_CLOSURE]);
  push(vm, scheme_make_fixnum((intptr_t)vm->fp));
  /* Never returned to, but marks the instruction for error positions. */
  push(vm, scheme_make_fixnum((intptr_t)vm->insn + 1));
  push(vm, vm->regs[REG_RAISE]);
  push(vm, obj);
  return call(vm, SP - 2);
}

/* Raises an error with the message and the irritants in REG_TEMP. */
static scheme_status raise_error(scheme_vm *vm, scheme_error_kind kind,
                                 const char *message) {
  /* A message cut to fit a buffer, or from the host, may end mid-character. */
  size_t len = strlen(message);
  while (len > 0 && !unicode_is_valid_utf8((const uint8_t *)message, len))
    len--;
  scheme_value text, obj, file;
  scheme_lexer_position p = current_position(vm, &file);
  /* The name of the file is a symbol of the code, which never moves. */
  if (!scheme_make_string_utf8(vm->gc, (const uint8_t *)message, len, &text) ||
      !scheme_make_error_object(vm->gc, kind, text, vm->regs[REG_TEMP], p, file,
                                &obj))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  vm->regs[REG_TEMP] = scheme_false();
  return raise_object(vm, obj);
}

/* Puts a list of count stack slots from first on into REG_TEMP. */
static bool irritants(scheme_vm *vm, size_t first, size_t count) {
  return scheme__list_from(vm->gc, &STACK[first], count, &vm->regs[REG_TEMP]);
}

static scheme_status raise_with(scheme_vm *vm, const char *message,
                                scheme_value irritant) {
  if (!scheme_make_pair(vm->gc, irritant, scheme_empty_list(),
                        &vm->regs[REG_TEMP]))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  return raise_error(vm, SCHEME_ERROR_KIND_GENERAL, message);
}

static scheme_status overflow(scheme_vm *vm, ensure_result r) {
  if (r == ENSURE_NO_MEMORY || vm->in_reserve)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  vm->regs[REG_TEMP] = scheme_empty_list();
  return raise_error(vm, SCHEME_ERROR_KIND_GENERAL, "stack overflow");
}

static scheme_status arity_error(scheme_vm *vm, size_t base, size_t argc,
                                 size_t min, size_t max) {
  char message[200];
  size_t len;
  const char *name = scheme__procedure_name(STACK[base], &len);
  if (name == NULL) {
    name = "procedure";
    len = strlen(name);
  }
  if (len > 100)
    len = 100;
  const char *plural = (max == SCHEME_ANY_ARGS ? min : max) == 1 ? "" : "s";
  if (min == max)
    snprintf(message, sizeof(message), "%.*s: expected %zu argument%s, got %zu",
             (int)len, name, min, plural, argc);
  else if (max == SCHEME_ANY_ARGS)
    snprintf(message, sizeof(message),
             "%.*s: expected at least %zu argument%s, got %zu", (int)len, name,
             min, plural, argc);
  else
    snprintf(message, sizeof(message),
             "%.*s: expected %zu to %zu arguments, got %zu", (int)len, name,
             min, max, argc);
  if (!irritants(vm, base + 1, argc))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  return raise_error(vm, SCHEME_ERROR_KIND_GENERAL, message);
}

static scheme_status enter_closure(scheme_vm *vm, size_t base, size_t argc) {
  scheme_value proc = STACK[base];
  const scheme__code *code = scheme__code_of(scheme__closure_of(proc)->code);
  if (argc < code->params || (!code->rest && argc > code->params))
    return arity_error(vm, base, argc, code->params,
                       code->rest ? SCHEME_ANY_ARGS : code->params);
  scheme_status s = scheme__budget_step(vm->budget);
  if (s != SCHEME_OK)
    return s;

  ensure_result r;
  if (code->rest) {
    /* The extra arguments become a list in the rest parameter. */
    if ((r = ensure(vm, base + 2 + code->params)) != ENSURE_OK)
      return overflow(vm, r);
    size_t first = base + 1 + code->params;
    if (!scheme__list_from(vm->gc, &STACK[first], argc - code->params,
                           &vm->regs[REG_TEMP]))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    SP = first;
    push(vm, vm->regs[REG_TEMP]);
    vm->regs[REG_TEMP] = scheme_false();
  }

  size_t need = frame_need(code, base);
  if (vm->in_reserve && need < vm->stack_limit / 2)
    vm->in_reserve = false;
  if ((r = ensure(vm, need)) != ENSURE_OK)
    return overflow(vm, r);
  for (size_t k = 0; k < code->locals; k++)
    push(vm, scheme__unassigned());
  /* The rest list may have moved the closure. */
  vm->regs[REG_CLOSURE] = STACK[base];
  vm->code = code;
  vm->fp = base;
  vm->pc = 0;
  return SCHEME_OK;
}

static const char *status_text(scheme_status s) {
  switch (s) {
  case SCHEME_OK:
    return "no error";
  case SCHEME_ERROR_OUT_OF_MEMORY:
    return "out of memory";
  case SCHEME_ERROR_WRONG_TYPE:
    return "wrong type of argument";
  case SCHEME_ERROR_OUT_OF_RANGE:
    return "argument out of range";
  case SCHEME_ERROR_DIVISION_BY_ZERO:
    return "division by zero";
  case SCHEME_ERROR_RESTRICTION:
    return "implementation restriction";
  case SCHEME_ERROR_FILE:
    return "cannot open file";
  case SCHEME_ERROR_IO:
    return "input/output error";
  case SCHEME_ERROR_CLOSED_PORT:
    return "port is closed";
  case SCHEME_ERROR_READ:
    return "malformed input";
  case SCHEME_ERROR_IMMUTABLE:
    return "object is immutable";
  case SCHEME_ERROR_SYNTAX:
    return "syntax error";
  case SCHEME_ERROR_UNCAUGHT:
    return "uncaught exception";
  case SCHEME_ERROR_STEP_LIMIT:
    return "step limit reached";
  case SCHEME_ERROR_TIMEOUT:
    return "time limit reached";
  case SCHEME_ERROR_INTERRUPTED:
    return "interrupted";
  case SCHEME_ERROR_OUTPUT_LIMIT:
    return "output limit reached";
  case SCHEME_EXIT:
    return "exit";
  }
  return "unknown error";
}

/* Raises the failure of the primitive at base as an error. */
static scheme_status primitive_failed(scheme_vm *vm, size_t base, size_t argc,
                                      scheme_status status) {
  if (scheme__is_fatal(status))
    return status;
  /* A failed tail call may have dropped arguments. */
  if (argc > SP - base - 1)
    argc = SP - base - 1;
  const char *name = scheme__primitive_of(STACK[base])->name;
  const char *text = vm->message[0] != '\0' ? vm->message : status_text(status);
  char message[400];
  snprintf(message, sizeof(message), "%s: %s", name, text);

  bool ok = vm->bad_argument < argc
                ? irritants(vm, base + 1 + vm->bad_argument, 1)
                : irritants(vm, base + 1, argc);
  if (!ok)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme_error_kind kind = status == SCHEME_ERROR_READ ? SCHEME_ERROR_KIND_READ
                           : status == SCHEME_ERROR_FILE
                               ? SCHEME_ERROR_KIND_FILE
                               : SCHEME_ERROR_KIND_GENERAL;
  return raise_error(vm, kind, message);
}

/*
 * Calls the procedure at base with the arguments above it. Returns
 * SCHEME_OK to go on running, or why the machine has to stop.
 */
static scheme_status call(scheme_vm *vm, size_t base) {
  for (;;) {
    scheme_value proc = STACK[base];
    size_t argc = SP - base - 1;
    switch (scheme_type_of(proc)) {
    case SCHEME_TYPE_CLOSURE:
      return enter_closure(vm, base, argc);
    case SCHEME_TYPE_PRIMITIVE: {
      const scheme__primitive *p = scheme__primitive_of(proc);
      if (argc < p->min_args || argc > p->max_args)
        return arity_error(vm, base, argc, p->min_args, p->max_args);
      vm->call_base = base;
      vm->control = CONTROL_NONE;
      vm->bad_argument = SIZE_MAX;
      vm->message[0] = '\0';
      scheme_value result = scheme_unspecified();
      SCHEME_GC_PROTECT(vm->gc, result);
      scheme_status s = p->fn(vm, &STACK[base + 1], argc, &result);
      SCHEME_GC_UNPROTECT(vm->gc, result);
      if (s != SCHEME_OK)
        return primitive_failed(vm, base, argc, s);
      switch (vm->control) {
      case CONTROL_NONE:
        return_to_caller(vm, base, result);
        return SCHEME_OK;
      case CONTROL_TAIL_CALL:
        continue;
      case CONTROL_RESUMED:
        return SCHEME_OK;
      case CONTROL_STOP:
        return vm->exiting ? SCHEME_EXIT : SCHEME_ERROR_UNCAUGHT;
      }
      return SCHEME_OK;
    }
    case SCHEME_TYPE_CONTINUATION: {
      scheme_status s = scheme__budget_step(vm->budget);
      if (s != SCHEME_OK)
        return s;
      /* The prelude unwinds the dynamic extent before resuming. */
      if (!scheme_is_procedure(vm->regs[REG_INVOKE]))
        return raise_with(vm, "continuations are not available", proc);
      ensure_result r = ensure(vm, SP + 1);
      if (r != ENSURE_OK)
        return overflow(vm, r);
      proc = STACK[base];
      memmove(&STACK[base + 2], &STACK[base + 1], argc * sizeof(scheme_value));
      STACK[base + 1] = proc;
      STACK[base] = vm->regs[REG_INVOKE];
      SP++;
      continue;
    }
    default:
      return raise_with(vm, "not a procedure", proc);
    }
  }
}

static scheme_status unassigned_error(scheme_vm *vm, scheme_value name) {
  return raise_with(vm, "variable used before its definition", name);
}

/* The standard procedures that instructions do inline. */
static const struct {
  const char *name;
  scheme__opcode op;
} INLINE_OPS[] = {
    {"+", SCHEME__OP_ADD},
    {"-", SCHEME__OP_SUBTRACT},
    {"*", SCHEME__OP_MULTIPLY},
    {"=", SCHEME__OP_NUMBER_EQ},
    {"<", SCHEME__OP_LESS},
    {">", SCHEME__OP_GREATER},
    {"<=", SCHEME__OP_LESS_EQ},
    {">=", SCHEME__OP_GREATER_EQ},
    {"zero?", SCHEME__OP_ZERO_P},
    {"car", SCHEME__OP_CAR},
    {"cdr", SCHEME__OP_CDR},
    {"cons", SCHEME__OP_CONS},
    {"null?", SCHEME__OP_NULL_P},
    {"pair?", SCHEME__OP_PAIR_P},
    {"not", SCHEME__OP_NOT},
    {"eq?", SCHEME__OP_EQ_P},
    {"vector-ref", SCHEME__OP_VECTOR_REF},
    {"vector-set!", SCHEME__OP_VECTOR_SET},
    {"/", SCHEME__OP_DIVIDE},
    {"caar", SCHEME__OP_CAAR},
    {"cadr", SCHEME__OP_CADR},
    {"cdar", SCHEME__OP_CDAR},
    {"cddr", SCHEME__OP_CDDR},
    {"set-car!", SCHEME__OP_SET_CAR},
    {"set-cdr!", SCHEME__OP_SET_CDR},
    {"eqv?", SCHEME__OP_EQV_P},
    {"symbol?", SCHEME__OP_SYMBOL_P},
    {"string?", SCHEME__OP_STRING_P},
    {"vector?", SCHEME__OP_VECTOR_P},
    {"char?", SCHEME__OP_CHAR_P},
    {"number?", SCHEME__OP_NUMBER_P},
    {"procedure?", SCHEME__OP_PROCEDURE_P},
    {"vector-length", SCHEME__OP_VECTOR_LENGTH},
    {"string-length", SCHEME__OP_STRING_LENGTH},
    {"string-ref", SCHEME__OP_STRING_REF},
    {"char=?", SCHEME__OP_CHAR_EQ},
};

/*
 * Calls the global variable in cell a with the argc arguments on top, for
 * an inline instruction that leaves the work to it.
 */
static scheme_status call_global(scheme_vm *vm, size_t a, size_t argc) {
  scheme__cell *cell = scheme__cell_of(constant(vm->code, a));
  if (scheme__is_unassigned(cell->value))
    return raise_with(vm, "unbound variable", cell->name);
  size_t base = SP - argc;
  /* The compiler leaves room for this in the frame. */
  assert(SP + SCHEME__INLINE_EXTRA <= vm->stack_cap);
  memmove(&STACK[base + SCHEME__INLINE_EXTRA], &STACK[base],
          argc * sizeof(scheme_value));
  STACK[base] = vm->regs[REG_CLOSURE];
  STACK[base + 1] = scheme_make_fixnum((intptr_t)vm->fp);
  STACK[base + 2] = scheme_make_fixnum((intptr_t)vm->pc);
  STACK[base + 3] = cell->value;
  SP += SCHEME__INLINE_EXTRA;
  return call(vm, base + 3);
}

/* Replaces the n arguments on top by the result. */
static void give(scheme_vm *vm, size_t n, scheme_value result) {
  SP -= n - 1;
  STACK[SP - 1] = result;
}

/* Products of fixnums up to this size fit in intptr_t. */
#define HALF_WIDTH ((intptr_t)1 << (sizeof(intptr_t) * CHAR_BIT / 2 - 1))

static bool is_small(intptr_t n) { return n >= -HALF_WIDTH && n <= HALF_WIDTH; }

static bool is_real_double(scheme_value v, double *out) {
  if (scheme_is_flonum(v))
    *out = scheme_flonum_value(v);
  else if (scheme_is_fixnum(v))
    *out = (double)scheme_fixnum_value(v);
  else
    return false;
  return true;
}

/*
 * Inline instructions out of line, for a variable that still holds the
 * procedure, with the registers saved.
 */

/* + - * of two fixnums, or of flonums and fixnums. */
static scheme_status inline_arith(scheme_vm *vm, size_t a, scheme__opcode op) {
  scheme_value x = STACK[SP - 2], y = STACK[SP - 1];
  if (scheme_is_fixnum(x) && scheme_is_fixnum(y)) {
    intptr_t i = scheme_fixnum_value(x), j = scheme_fixnum_value(y);
    intptr_t r = 0;
    bool fits = true;
    if (op == SCHEME__OP_ADD)
      r = i + j;
    else if (op == SCHEME__OP_SUBTRACT)
      r = i - j;
    else if ((fits = is_small(i) && is_small(j)))
      r = i * j;
    if (fits && scheme_is_in_fixnum_range(r)) {
      give(vm, 2, scheme_make_fixnum(r));
      return SCHEME_OK;
    }
    return call_global(vm, a, 2);
  }
  double dx, dy;
  if (!(scheme_is_flonum(x) || scheme_is_flonum(y)) ||
      !is_real_double(x, &dx) || !is_real_double(y, &dy))
    return call_global(vm, a, 2);
  double r = op == SCHEME__OP_ADD        ? dx + dy
             : op == SCHEME__OP_SUBTRACT ? dx - dy
                                         : dx * dy;
  scheme_value result;
  if (!scheme_make_flonum(vm->gc, r, &result))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  give(vm, 2, result);
  return SCHEME_OK;
}

/*
 * = < > <= >= of two flonums on the heap; run() does fixnums and flonums
 * in the value.
 */
static scheme_status inline_compare(scheme_vm *vm, size_t a,
                                    scheme__opcode op) {
  scheme_value x = STACK[SP - 2], y = STACK[SP - 1];
  if (!scheme_is_flonum(x) || !scheme_is_flonum(y))
    return call_global(vm, a, 2);
  double dx = scheme_flonum_value(x), dy = scheme_flonum_value(y);
  int order = dx < dy ? -1 : dx > dy ? 1 : dx == dy ? 0 : 2; /* 2: unordered */
  bool r;
  switch (op) {
  case SCHEME__OP_NUMBER_EQ:
    r = order == 0;
    break;
  case SCHEME__OP_LESS:
    r = order == -1;
    break;
  case SCHEME__OP_GREATER:
    r = order == 1;
    break;
  case SCHEME__OP_LESS_EQ:
    r = order == -1 || order == 0;
    break;
  default:
    r = order == 1 || order == 0;
    break;
  }
  give(vm, 2, scheme_make_boolean(r));
  return SCHEME_OK;
}

/* The index on top for a vector below it, if it is in range. */
static bool is_vector_index(scheme_value v, scheme_value k, size_t *out) {
  if (!scheme_is_vector(v) || !scheme_is_fixnum(k) ||
      scheme_fixnum_value(k) < 0)
    return false;
  *out = (size_t)scheme_fixnum_value(k);
  return *out < scheme_vector_length(v);
}

/* The other inline instructions. */
static scheme_status inline_other(scheme_vm *vm, size_t a, scheme__opcode op) {
  size_t argc = scheme__inline_argc(op);
  scheme_value *args = &STACK[SP - argc];
  scheme_value x = args[0], result;
  size_t k;
  switch (op) {
  case SCHEME__OP_ZERO_P:
    if (scheme_is_fixnum(x))
      result = scheme_make_boolean(scheme_fixnum_value(x) == 0);
    else if (scheme_is_flonum(x))
      result = scheme_make_boolean(scheme_flonum_value(x) == 0.0);
    else
      return call_global(vm, a, argc);
    break;
  case SCHEME__OP_CAR:
  case SCHEME__OP_CDR:
    if (!scheme_is_pair(x))
      return call_global(vm, a, argc);
    result = op == SCHEME__OP_CAR ? scheme_car(x) : scheme_cdr(x);
    break;
  case SCHEME__OP_CONS:
    if (!scheme_make_pair(vm->gc, x, args[1], &result))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    break;
  case SCHEME__OP_NULL_P:
    result = scheme_make_boolean(scheme_is_empty_list(x));
    break;
  case SCHEME__OP_PAIR_P:
    result = scheme_make_boolean(scheme_is_pair(x));
    break;
  case SCHEME__OP_NOT:
    result = scheme_make_boolean(scheme_is_false(x));
    break;
  case SCHEME__OP_EQ_P:
    result = scheme_make_boolean(scheme_is_eq(x, args[1]));
    break;
  case SCHEME__OP_VECTOR_REF:
    if (!is_vector_index(x, args[1], &k))
      return call_global(vm, a, argc);
    result = scheme_vector_ref(x, k);
    break;
  case SCHEME__OP_VECTOR_SET:
    if (!is_vector_index(x, args[1], &k) || scheme_is_immutable(x))
      return call_global(vm, a, argc);
    scheme_vector_set(vm->gc, x, k, args[2]);
    result = scheme_unspecified();
    break;
  default:
    return call_global(vm, a, argc);
  }
  give(vm, argc, result);
  return SCHEME_OK;
}

/*
 * The code of a closure at base that takes the argc arguments above it as
 * they are, in a frame that fits the stack; NULL if entering it takes more.
 */
static const scheme__code *simple_entry(const scheme_vm *vm, size_t base,
                                        size_t argc) {
  scheme_value proc = STACK[base];
  if (!scheme__is_object(proc) ||
      scheme__object_of(proc)->type != SCHEME_TYPE_CLOSURE)
    return NULL;
  const scheme__code *code = scheme__code_of(scheme__closure_of(proc)->code);
  size_t need = frame_need(code, base);
  /* After an overflow, enter_closure() tells when the reserve is free. */
  return argc == code->params && !code->rest && need <= vm->stack_cap &&
                 need <= vm->stack_limit && !vm->in_reserve
             ? code
             : NULL;
}

/*
 * The registers of the running frame live in local variables of run().
 * SAVE() writes them back before anything that may look at them, such as
 * calls, errors and allocation, whose collection scans the stack up to its
 * pointer; LOAD() reads them again afterwards.
 */
#define SAVE()                                                                 \
  (vm->code = code, vm->pc = pc, vm->insn = insn, vm->fp = fp, SP = sp)
#define LOAD()                                                                 \
  (code = vm->code, consts = scheme__vector_of(code->constants)->elements,     \
   pc = vm->pc, fp = vm->fp, stack = STACK, sp = SP)
#define PUSH(v) (assert(sp < vm->stack_cap), stack[sp++] = (v))
/* Whether an inline instruction may do the work, and steps over B. */
#define HOLDS()                                                                \
  scheme_is_eq(scheme__cell_of(consts[a])->value, consts[code->code[pc]])
/*
 * Replaces n arguments by a truth value, or if a conditional jump comes
 * next, does that jump at once.
 */
#define GIVE_TRUTH(r, n)                                                       \
  do {                                                                         \
    bool truth = (r);                                                          \
    uint32_t next = code->code[pc];                                            \
    if (scheme__opcode_of(next) == SCHEME__OP_JUMP_IF_FALSE) {                 \
      sp -= (n);                                                               \
      pc = truth ? pc + 1 : scheme__operand_of(next);                          \
    } else {                                                                   \
      sp -= (n) - 1;                                                           \
      stack[sp - 1] = scheme_make_boolean(truth);                              \
    }                                                                          \
  } while (0)
/* Goes on in the frame of a closure that simple_entry() gave. */
#define ENTER(callee, base)                                                    \
  do {                                                                         \
    code = (callee);                                                           \
    consts = scheme__vector_of(code->constants)->elements;                     \
    fp = (base);                                                               \
    sp = fp + 1 + code->params;                                                \
    for (size_t k = 0; k < code->locals; k++)                                  \
      stack[sp++] = scheme__unassigned();                                      \
    vm->regs[REG_CLOSURE] = stack[fp];                                         \
    pc = 0;                                                                    \
  } while (0)
/* Like scheme__budget_step(), with the registers saved around a check. */
#define STEP()                                                                 \
  do {                                                                         \
    if (budget->ticks != 0)                                                    \
      budget->ticks--;                                                         \
    else                                                                       \
      OUTCALL(scheme__budget_check(budget));                                   \
  } while (0)
/* Calls out with the registers saved, and goes on in the frame left. */
#define OUTCALL(expr)                                                          \
  do {                                                                         \
    SAVE();                                                                    \
    s = (expr);                                                                \
    if (s != SCHEME_OK)                                                        \
      return s;                                                                \
    LOAD();                                                                    \
  } while (0)

static void set_cell(scheme_vm *vm, scheme__cell *cell, scheme_value v) {
  cell->value = v;
  scheme__gc_write_barrier(vm->gc, &cell->header, v);
}

static scheme_status run(scheme_vm *vm, scheme_value *result) {
  const scheme__code *code;
  const scheme_value *consts;
  scheme_value *stack;
  size_t pc, fp, sp, insn = vm->insn;
  scheme__budget *budget = vm->budget;
  LOAD();
  for (;;) {
    uint32_t word = code->code[pc];
    insn = pc++;
    size_t a = scheme__operand_of(word);
    scheme__opcode op = scheme__opcode_of(word);
    scheme_status s;
    if (op >= SCHEME__OP_ADD) {
      /* Inline instructions: B follows, and pc goes past it. */
      bool held = HOLDS();
      pc++;
      if (op >= SCHEME__OP_ADD_K) {
        /* The constant operand goes where the others are. */
        PUSH(consts[code->code[pc++]]);
        op = op - SCHEME__OP_ADD_K + SCHEME__OP_ADD;
      }
      if (!held) {
        OUTCALL(call_global(vm, a, scheme__inline_argc(op)));
        continue;
      }
    }
    switch (op) {
    case SCHEME__OP_CONST:
      PUSH(consts[a]);
      break;
    case SCHEME__OP_LOCAL:
      PUSH(stack[fp + 1 + a]);
      break;
    case SCHEME__OP_LOCAL_CHECKED: {
      scheme_value v = stack[fp + 1 + a];
      size_t name = code->code[pc++];
      if (scheme__is_unassigned(v))
        OUTCALL(unassigned_error(vm, consts[name]));
      else
        PUSH(v);
      break;
    }
    case SCHEME__OP_SET_LOCAL:
      stack[fp + 1 + a] = stack[--sp];
      break;
    case SCHEME__OP_ITERATE:
    case SCHEME__OP_LOOP:
      STEP();
      if (op == SCHEME__OP_LOOP)
        pc = a;
      break;
    case SCHEME__OP_CLEAR_LOCAL:
      stack[fp + 1 + a] = scheme__unassigned();
      break;
    case SCHEME__OP_FREE:
      PUSH(scheme__closure_of(vm->regs[REG_CLOSURE])->free[a]);
      break;
    case SCHEME__OP_SELF:
      PUSH(vm->regs[REG_CLOSURE]);
      break;
    case SCHEME__OP_BOX_LOCAL:
    case SCHEME__OP_NEW_BOX: {
      scheme_value init =
          op == SCHEME__OP_NEW_BOX ? scheme__unassigned() : stack[fp + 1 + a];
      scheme_value box;
      SAVE();
      if (!scheme__make_box(vm->gc, init, &box))
        return SCHEME_ERROR_OUT_OF_MEMORY;
      stack[fp + 1 + a] = box;
      break;
    }
    case SCHEME__OP_UNBOX: {
      scheme_value v = scheme__box_of(stack[sp - 1])->value;
      if (scheme__is_unassigned(v))
        OUTCALL(unassigned_error(vm, consts[a]));
      else
        stack[sp - 1] = v;
      break;
    }
    case SCHEME__OP_SET_BOX:
      scheme__box_of(stack[sp - 2])->value = stack[sp - 1];
      scheme__gc_write_barrier(vm->gc, scheme__object_of(stack[sp - 2]),
                               stack[sp - 1]);
      sp -= 2;
      break;
    case SCHEME__OP_GLOBAL: {
      scheme__cell *cell = scheme__cell_of(consts[a]);
      if (scheme__is_unassigned(cell->value))
        OUTCALL(raise_with(vm, "unbound variable", cell->name));
      else
        PUSH(cell->value);
      break;
    }
    case SCHEME__OP_SET_GLOBAL: {
      scheme__cell *cell = scheme__cell_of(consts[a]);
      if (scheme__is_unassigned(cell->value))
        OUTCALL(raise_with(vm, "unbound variable", cell->name));
      else
        set_cell(vm, cell, stack[--sp]);
      break;
    }
    case SCHEME__OP_DEFINE_GLOBAL:
      set_cell(vm, scheme__cell_of(consts[a]), stack[--sp]);
      break;
    case SCHEME__OP_POP:
      sp--;
      break;
    case SCHEME__OP_JUMP:
      pc = a;
      break;
    case SCHEME__OP_JUMP_IF_FALSE:
      if (scheme_is_false(stack[--sp]))
        pc = a;
      break;
    case SCHEME__OP_MAKE_CLOSURE: {
      size_t count = code->code[pc++];
      scheme_value closure;
      SAVE();
      if (!scheme__make_closure(vm->gc, consts[a], count, &closure))
        return SCHEME_ERROR_OUT_OF_MEMORY;
      scheme__closure *c = scheme__closure_of(closure);
      sp -= count;
      for (size_t k = 0; k < count; k++)
        c->free[k] = stack[sp + k];
      PUSH(closure);
      break;
    }
    case SCHEME__OP_FRAME:
      PUSH(vm->regs[REG_CLOSURE]);
      PUSH(scheme_make_fixnum((intptr_t)fp));
      PUSH(scheme_make_fixnum(0));
      break;
    case SCHEME__OP_CALL: {
      size_t base = sp - a - 1;
      stack[base - 1] = scheme_make_fixnum((intptr_t)pc);
      const scheme__code *callee = simple_entry(vm, base, a);
      if (callee != NULL) {
        STEP();
        ENTER(callee, base);
      } else {
        OUTCALL(call(vm, base));
      }
      break;
    }
    case SCHEME__OP_TAIL_CALL: {
      /* A procedure calling itself goes on in the same frame. */
      if (scheme_is_eq(stack[sp - a - 1], vm->regs[REG_CLOSURE]) &&
          a == code->params && !code->rest) {
        STEP();
        for (size_t k = 0; k < a; k++)
          stack[fp + 1 + k] = stack[sp - a + k];
        sp = fp + 1 + a;
        for (size_t k = 0; k < code->locals; k++)
          stack[sp++] = scheme__unassigned();
        pc = 0;
        break;
      }
      for (size_t k = 0; k <= a; k++)
        stack[fp + k] = stack[sp - a - 1 + k];
      sp = fp + a + 1;
      const scheme__code *callee = simple_entry(vm, fp, a);
      if (callee != NULL) {
        STEP();
        ENTER(callee, fp);
      } else {
        OUTCALL(call(vm, fp));
      }
      break;
    }
    case SCHEME__OP_RETURN: {
      scheme_value v = stack[--sp];
      scheme_value closure = stack[fp - 3];
      size_t base = fp;
      fp = fixnum_index(stack[base - 2]);
      pc = fixnum_index(stack[base - 1]);
      sp = base - 3;
      PUSH(v);
      vm->regs[REG_CLOSURE] = closure;
      code = scheme__code_of(scheme__closure_of(closure)->code);
      consts = scheme__vector_of(code->constants)->elements;
      break;
    }
    case SCHEME__OP_HALT:
      *result = stack[--sp];
      SAVE();
      return SCHEME_OK;
    case SCHEME__OP_ADD:
    case SCHEME__OP_SUBTRACT: {
      scheme_value x = stack[sp - 2], y = stack[sp - 1];
      if (scheme_is_fixnum(x) && scheme_is_fixnum(y)) {
        intptr_t i = scheme_fixnum_value(x);
        intptr_t j = scheme_fixnum_value(y);
        intptr_t r = op == SCHEME__OP_ADD ? i + j : i - j;
        if (scheme_is_in_fixnum_range(r)) {
          stack[--sp - 1] = scheme_make_fixnum(r);
          break;
        }
      } else if (scheme__is_immediate_flonum(x) &&
                 scheme__is_immediate_flonum(y)) {
        double dx = scheme__decode_flonum(x);
        double dy = scheme__decode_flonum(y);
        if (scheme__encode_flonum(op == SCHEME__OP_ADD ? dx + dy : dx - dy,
                                  &stack[sp - 2])) {
          sp--;
          break;
        }
      }
      OUTCALL(inline_arith(vm, a, op));
      break;
    }
    case SCHEME__OP_MULTIPLY: {
      scheme_value x = stack[sp - 2], y = stack[sp - 1];
      if (scheme_is_fixnum(x) && scheme_is_fixnum(y)) {
        intptr_t i = scheme_fixnum_value(x);
        intptr_t j = scheme_fixnum_value(y);
        if (is_small(i) && is_small(j) && scheme_is_in_fixnum_range(i * j)) {
          stack[--sp - 1] = scheme_make_fixnum(i * j);
          break;
        }
      }
      if (scheme__is_immediate_flonum(x) && scheme__is_immediate_flonum(y) &&
          scheme__encode_flonum(scheme__decode_flonum(x) *
                                    scheme__decode_flonum(y),
                                &stack[sp - 2])) {
        sp--;
        break;
      }
      OUTCALL(inline_arith(vm, a, op));
      break;
    }
    case SCHEME__OP_NUMBER_EQ:
    case SCHEME__OP_LESS:
    case SCHEME__OP_GREATER:
    case SCHEME__OP_LESS_EQ:
    case SCHEME__OP_GREATER_EQ: {
      scheme_value x = stack[sp - 2], y = stack[sp - 1];
      if (scheme_is_fixnum(x) && scheme_is_fixnum(y)) {
        intptr_t i = scheme_fixnum_value(x);
        intptr_t j = scheme_fixnum_value(y);
        bool r = op == SCHEME__OP_NUMBER_EQ ? i == j
                 : op == SCHEME__OP_LESS    ? i < j
                 : op == SCHEME__OP_GREATER ? i > j
                 : op == SCHEME__OP_LESS_EQ ? i <= j
                                            : i >= j;
        GIVE_TRUTH(r, 2);
        break;
      }
      if (scheme__is_immediate_flonum(x) && scheme__is_immediate_flonum(y)) {
        double dx = scheme__decode_flonum(x);
        double dy = scheme__decode_flonum(y);
        bool r = op == SCHEME__OP_NUMBER_EQ ? dx == dy
                 : op == SCHEME__OP_LESS    ? dx < dy
                 : op == SCHEME__OP_GREATER ? dx > dy
                 : op == SCHEME__OP_LESS_EQ ? dx <= dy
                                            : dx >= dy;
        GIVE_TRUTH(r, 2);
        break;
      }
      OUTCALL(inline_compare(vm, a, op));
      break;
    }
    case SCHEME__OP_CAR:
    case SCHEME__OP_CDR: {
      scheme_value x = stack[sp - 1];
      if (scheme_is_pair(x)) {
        stack[sp - 1] = op == SCHEME__OP_CAR ? scheme_car(x) : scheme_cdr(x);
        break;
      }
      OUTCALL(inline_other(vm, a, op));
      break;
    }
    case SCHEME__OP_NULL_P:
    case SCHEME__OP_PAIR_P:
    case SCHEME__OP_NOT: {
      scheme_value x = stack[sp - 1];
      GIVE_TRUTH(op == SCHEME__OP_NULL_P   ? scheme_is_empty_list(x)
                 : op == SCHEME__OP_PAIR_P ? scheme_is_pair(x)
                                           : scheme_is_false(x),
                 1);
      break;
    }
    case SCHEME__OP_EQ_P:
      GIVE_TRUTH(scheme_is_eq(stack[sp - 2], stack[sp - 1]), 2);
      break;
    case SCHEME__OP_VECTOR_REF: {
      size_t k;
      if (is_vector_index(stack[sp - 2], stack[sp - 1], &k)) {
        stack[sp - 2] = scheme_vector_ref(stack[sp - 2], k);
        sp--;
        break;
      }
      OUTCALL(inline_other(vm, a, op));
      break;
    }
    case SCHEME__OP_VECTOR_SET: {
      size_t k;
      scheme_value v = stack[sp - 3];
      if (is_vector_index(v, stack[sp - 2], &k) && !scheme_is_immutable(v)) {
        scheme_vector_set(vm->gc, v, k, stack[sp - 1]);
        sp -= 2;
        stack[sp - 1] = scheme_unspecified();
        break;
      }
      OUTCALL(inline_other(vm, a, op));
      break;
    }
    case SCHEME__OP_CONS: {
      scheme__pair *p = (scheme__pair *)scheme__gc_bump(
          vm->gc, SCHEME_TYPE_PAIR, sizeof(scheme__pair));
      if (p != NULL) {
        p->car = stack[sp - 2];
        p->cdr = stack[sp - 1];
        stack[--sp - 1] = scheme__value_of(&p->header);
        break;
      }
      OUTCALL(inline_other(vm, a, op));
      break;
    }
    case SCHEME__OP_ZERO_P:
      OUTCALL(inline_other(vm, a, op));
      break;
    case SCHEME__OP_DIVIDE: {
      scheme_value x = stack[sp - 2], y = stack[sp - 1];
      if (scheme__is_immediate_flonum(x) && scheme__is_immediate_flonum(y) &&
          scheme__encode_flonum(scheme__decode_flonum(x) /
                                    scheme__decode_flonum(y),
                                &stack[sp - 2])) {
        sp--;
        break;
      }
      OUTCALL(call_global(vm, a, 2));
      break;
    }
    case SCHEME__OP_CAAR:
    case SCHEME__OP_CADR:
    case SCHEME__OP_CDAR:
    case SCHEME__OP_CDDR: {
      /* The second letter picks the first step. */
      scheme_value x = stack[sp - 1];
      bool first_car = op == SCHEME__OP_CAAR || op == SCHEME__OP_CDAR;
      if (scheme_is_pair(x)) {
        x = first_car ? scheme_car(x) : scheme_cdr(x);
        if (scheme_is_pair(x)) {
          bool car = op == SCHEME__OP_CAAR || op == SCHEME__OP_CADR;
          stack[sp - 1] = car ? scheme_car(x) : scheme_cdr(x);
          break;
        }
      }
      OUTCALL(call_global(vm, a, 1));
      break;
    }
    case SCHEME__OP_SET_CAR:
    case SCHEME__OP_SET_CDR: {
      scheme_value p = stack[sp - 2];
      if (scheme_is_pair(p) && !scheme_is_immutable(p)) {
        if (op == SCHEME__OP_SET_CAR)
          scheme_set_car(vm->gc, p, stack[sp - 1]);
        else
          scheme_set_cdr(vm->gc, p, stack[sp - 1]);
        stack[--sp - 1] = scheme_unspecified();
        break;
      }
      OUTCALL(call_global(vm, a, 2));
      break;
    }
    case SCHEME__OP_EQV_P:
      GIVE_TRUTH(scheme__is_eqv(stack[sp - 2], stack[sp - 1]), 2);
      break;
    case SCHEME__OP_SYMBOL_P:
      GIVE_TRUTH(scheme_is_symbol(stack[sp - 1]), 1);
      break;
    case SCHEME__OP_STRING_P:
      GIVE_TRUTH(scheme_is_string(stack[sp - 1]), 1);
      break;
    case SCHEME__OP_VECTOR_P:
      GIVE_TRUTH(scheme_is_vector(stack[sp - 1]), 1);
      break;
    case SCHEME__OP_CHAR_P:
      GIVE_TRUTH(scheme_is_char(stack[sp - 1]), 1);
      break;
    case SCHEME__OP_NUMBER_P:
      GIVE_TRUTH(scheme_is_number(stack[sp - 1]), 1);
      break;
    case SCHEME__OP_PROCEDURE_P:
      GIVE_TRUTH(scheme_is_procedure(stack[sp - 1]), 1);
      break;
    case SCHEME__OP_VECTOR_LENGTH: {
      scheme_value v = stack[sp - 1];
      if (scheme_is_vector(v)) {
        stack[sp - 1] = scheme_make_fixnum((intptr_t)scheme_vector_length(v));
        break;
      }
      OUTCALL(call_global(vm, a, 1));
      break;
    }
    case SCHEME__OP_STRING_LENGTH: {
      scheme_value v = stack[sp - 1];
      if (scheme_is_string(v)) {
        stack[sp - 1] = scheme_make_fixnum((intptr_t)scheme_string_length(v));
        break;
      }
      OUTCALL(call_global(vm, a, 1));
      break;
    }
    case SCHEME__OP_STRING_REF: {
      scheme_value v = stack[sp - 2], k = stack[sp - 1];
      if (scheme_is_string(v) && scheme_is_fixnum(k) &&
          scheme_fixnum_value(k) >= 0 &&
          (size_t)scheme_fixnum_value(k) < scheme_string_length(v)) {
        stack[--sp - 1] = scheme_make_char(
            scheme_string_ref(v, (size_t)scheme_fixnum_value(k)));
        break;
      }
      OUTCALL(call_global(vm, a, 2));
      break;
    }
    case SCHEME__OP_CHAR_EQ: {
      scheme_value x = stack[sp - 2], y = stack[sp - 1];
      if (scheme_is_char(x) && scheme_is_char(y)) {
        GIVE_TRUTH(scheme_is_eq(x, y), 2);
        break;
      }
      OUTCALL(call_global(vm, a, 2));
      break;
    }
    case SCHEME__OP_ADD_K:
    case SCHEME__OP_SUBTRACT_K:
    case SCHEME__OP_MULTIPLY_K:
    case SCHEME__OP_NUMBER_EQ_K:
    case SCHEME__OP_LESS_K:
    case SCHEME__OP_GREATER_K:
    case SCHEME__OP_LESS_EQ_K:
    case SCHEME__OP_GREATER_EQ_K:
      /* Turned into ADD to GREATER_EQ above. */
      break;
    }
  }
}

#undef GIVE_TRUTH
#undef HOLDS
#undef OUTCALL
#undef ENTER
#undef PUSH
#undef LOAD
#undef SAVE

static scheme_status execute(scheme_vm *vm, scheme_value proc,
                             scheme_value args, scheme_value *result) {
  assert(!vm->running);
  size_t argc;
  if (!scheme__list_length(args, &argc))
    return SCHEME_ERROR_WRONG_TYPE;
  vm->in_reserve = false;
  /* Nothing of an evaluation before stays alive or shows. */
  vm->regs[REG_RAISED] = scheme_false();
  vm->regs[REG_TRACE] = scheme_false();
  SP = 0;
  if (vm->stack_cap > RETAINED_STACK) {
    /* Gives back what a deep recursion left behind. */
    scheme_value *stack = realloc(STACK, RETAINED_STACK * sizeof(*stack));
    if (stack != NULL) {
      scheme__gc_release(vm->gc, NULL,
                         (vm->stack_cap - RETAINED_STACK) * sizeof(*stack));
      STACK = stack;
      vm->stack_cap = RETAINED_STACK;
    }
  }
  SCHEME_GC_PROTECT(vm->gc, proc);
  SCHEME_GC_PROTECT(vm->gc, args);
  ensure_result r = ensure(vm, 4 + argc);
  SCHEME_GC_UNPROTECT(vm->gc, args);
  SCHEME_GC_UNPROTECT(vm->gc, proc);
  if (r != ENSURE_OK)
    return SCHEME_ERROR_OUT_OF_MEMORY;

  vm->running = true;
  scheme_value halt = vm->regs[REG_HALT];
  push(vm, halt);
  push(vm, scheme_make_fixnum(0));
  push(vm, scheme_make_fixnum(0));
  push(vm, proc);
  for (; scheme_is_pair(args); args = scheme_cdr(args))
    push(vm, scheme_car(args));
  vm->regs[REG_CLOSURE] = halt;
  vm->code = scheme__code_of(scheme__closure_of(halt)->code);
  vm->fp = 0;
  vm->pc = 0;
  vm->insn = 0;

  scheme_value value = scheme_unspecified();
  scheme_status s = call(vm, 3);
  if (s == SCHEME_OK)
    s = run(vm, &value);
  if (s == SCHEME_OK) {
    vm->regs[REG_RESULT] = value;
    *result = value;
  } else {
    if (s == SCHEME_ERROR_STEP_LIMIT || s == SCHEME_ERROR_TIMEOUT ||
        s == SCHEME_ERROR_INTERRUPTED)
      note_trace(vm);
    vm->regs[REG_ABANDONED] = vm->regs[REG_WINDERS];
    vm->regs[REG_WINDERS] = scheme_empty_list();
    vm->regs[REG_HANDLERS] = scheme_empty_list();
  }
  SP = 0;
  vm->regs[REG_CLOSURE] = vm->regs[REG_HALT];
  vm->regs[REG_TEMP] = scheme_false();
  vm->running = false;
  return s;
}

/*
 * Gives the parameters that an evaluation which failed inside parameterize
 * left set their values from before, as the evaluation could not, within
 * the limits of the evaluation to come.
 */
static void settle(scheme_vm *vm) {
  scheme_value args, ignored;
  if (scheme_is_pair(vm->regs[REG_ABANDONED]) &&
      scheme_is_procedure(vm->regs[REG_ABANDON]) &&
      scheme_make_pair(vm->gc, vm->regs[REG_ABANDONED], scheme_empty_list(),
                       &args)) {
    vm->regs[REG_ABANDONED] = scheme_empty_list();
    execute(vm, vm->regs[REG_ABANDON], args, &ignored);
  }
  /* What failed here, as running out of memory, is tried no more. */
  vm->regs[REG_ABANDONED] = scheme_empty_list();
}

scheme_status scheme_vm_apply(scheme_vm *vm, scheme_value procedure,
                              scheme_value args, scheme_value *result) {
  SCHEME_GC_PROTECT(vm->gc, procedure);
  SCHEME_GC_PROTECT(vm->gc, args);
  settle(vm);
  SCHEME_GC_UNPROTECT(vm->gc, args);
  SCHEME_GC_UNPROTECT(vm->gc, procedure);
  vm->regs[REG_RESULT] = scheme_false();
  return execute(vm, procedure, args, result);
}

scheme_status scheme_vm_eval(scheme_vm *vm, scheme_value form,
                             const scheme_source_map *map, scheme_value *result,
                             scheme_syntax_error *error) {
  return scheme__vm_eval_in(vm, vm->regs[REG_ENV], form, map, result, error);
}

scheme_status scheme__vm_eval_in(scheme_vm *vm, scheme_value env,
                                 scheme_value form,
                                 const scheme_source_map *map,
                                 scheme_value *result,
                                 scheme_syntax_error *error) {
  SCHEME_GC_PROTECT(vm->gc, env);
  SCHEME_GC_PROTECT(vm->gc, form);
  settle(vm);
  SCHEME_GC_UNPROTECT(vm->gc, form);
  SCHEME_GC_UNPROTECT(vm->gc, env);
  vm->regs[REG_RESULT] = scheme_false();
  vm->regs[REG_RAISED] = scheme_false();
  vm->regs[REG_TRACE] = scheme_false();
  vm->regs[REG_SYNTAX_FILE] = scheme_false();
  scheme_value thunk;
  scheme_status s = scheme_compile(vm->gc, env, form, map, &thunk, error);
  if (s == SCHEME_ERROR_SYNTAX && error != NULL) {
    vm->regs[REG_RESULT] = error->form;
    vm->regs[REG_SYNTAX_FILE] = error->file;
  }
  if (s != SCHEME_OK)
    return s;
  return execute(vm, thunk, scheme_empty_list(), result);
}

scheme_value scheme_vm_raised(const scheme_vm *vm) {
  return vm->regs[REG_RAISED];
}

scheme_value scheme_vm_trace(const scheme_vm *vm) {
  return vm->regs[REG_TRACE];
}

scheme_value scheme_vm_environment(const scheme_vm *vm) {
  return vm->regs[REG_ENV];
}

size_t scheme_vm_value_count(scheme_value result) {
  return scheme__is_values(result) ? scheme__values_of(result)->count : 1;
}

scheme_value scheme_vm_value(scheme_value result, size_t k) {
  if (!scheme__is_values(result)) {
    assert(k == 0);
    return result;
  }
  assert(k < scheme__values_of(result)->count);
  return scheme__values_of(result)->values[k];
}

void scheme__vm_set_stack_limit(scheme_vm *vm, size_t slots) {
  /* Room for the reserve, and for doubling without overflow. */
  size_t most = (SIZE_MAX / sizeof(scheme_value) - STACK_RESERVE) / 2;
  vm->stack_limit = slots < most ? slots : most;
}

void scheme__vm_set_fuel(scheme_vm *vm, size_t steps) {
  scheme__budget_set_fuel(vm->budget, steps);
}

/* The closure that the outermost frame returns to. */
static scheme_status make_halt(scheme_vm *vm) {
  uint32_t code = scheme__instruction(SCHEME__OP_HALT, 0);
  scheme__code_template t = {&code,          1, NULL,  0, NULL, 0,
                             scheme_false(), 0, false, 0, 1};
  if (!scheme__make_code(vm->gc, &t, &vm->regs[REG_TEMP]) ||
      !scheme__make_closure(vm->gc, vm->regs[REG_TEMP], 0, &vm->regs[REG_HALT]))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  vm->regs[REG_TEMP] = scheme_false();
  return SCHEME_OK;
}

static scheme_status
define_builtins(scheme_vm *vm, const scheme__builtin *table, size_t count) {
  for (size_t k = 0; k < count; k++) {
    const scheme__builtin *b = &table[k];
    scheme_value *temp = &vm->regs[REG_TEMP];
    if (!scheme_make_primitive(vm->gc, b->fn, b->name, b->min_args, b->max_args,
                               temp))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    for (size_t i = 0; i < sizeof(INLINE_OPS) / sizeof(*INLINE_OPS); i++) {
      if (strcmp(INLINE_OPS[i].name, b->name) == 0)
        scheme__primitive_of(*temp)->op = (int)INLINE_OPS[i].op;
    }
    scheme_value name;
    if (!scheme_intern_utf8(vm->gc, (const uint8_t *)b->name, strlen(b->name),
                            &name) ||
        !scheme_environment_define(vm->gc, vm->regs[REG_ENV], name, *temp))
      return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  vm->regs[REG_TEMP] = scheme_false();
  return SCHEME_OK;
}

static scheme_status lookup(scheme_vm *vm, const char *name,
                            scheme_value *out) {
  scheme_value symbol;
  if (!scheme_intern_utf8(vm->gc, (const uint8_t *)name, strlen(name), &symbol))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  if (!scheme_environment_lookup(vm->regs[REG_ENV], symbol, out))
    return SCHEME_ERROR_SYNTAX;
  return SCHEME_OK;
}

static scheme_status load_prelude(scheme_vm *vm) {
  scheme_value port;
  scheme_status s = scheme_open_input_utf8(vm->gc, scheme__prelude,
                                           scheme__prelude_size, &port);
  if (s != SCHEME_OK)
    return s;
  SCHEME_GC_PROTECT(vm->gc, port);
  for (;;) {
    scheme_value form, result;
    s = scheme_read(vm->gc, port, NULL, &form, NULL);
    if (s != SCHEME_OK || scheme_is_eof(form))
      break;
    s = scheme_vm_eval(vm, form, NULL, &result, NULL);
    if (s != SCHEME_OK)
      break;
  }
  SCHEME_GC_UNPROTECT(vm->gc, port);
  if (s == SCHEME_OK)
    s = lookup(vm, "raise", &vm->regs[REG_RAISE]);
  if (s == SCHEME_OK)
    s = lookup(vm, "%invoke-continuation", &vm->regs[REG_INVOKE]);
  if (s == SCHEME_OK)
    s = lookup(vm, "%abandon-winders", &vm->regs[REG_ABANDON]);
  return s;
}

scheme_status scheme_vm_new(scheme_gc *gc, scheme_value input,
                            scheme_value output, scheme_value error,
                            scheme_vm **out) {
  scheme_vm *vm = calloc(1, sizeof(*vm));
  if (vm == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  vm->gc = gc;
  vm->stack_limit = DEFAULT_STACK_LIMIT;
  vm->budget = scheme__gc_budget(gc);
  for (size_t k = 0; k < REG_COUNT; k++)
    vm->regs[k] = scheme_false();
  vm->regs[REG_WINDERS] = scheme_empty_list();
  vm->regs[REG_HANDLERS] = scheme_empty_list();
  vm->regs[REG_INPUT] = input;
  vm->regs[REG_OUTPUT] = output;
  vm->regs[REG_ERROR] = error;
  vm->regs[REG_COMMAND_LINE] = scheme_empty_list();
  vm->stack = (scheme__gc_root){NULL, 0, NULL};
  vm->regs_root = (scheme__gc_root){vm->regs, REG_COUNT, NULL};
  scheme__gc_push_root(gc, &vm->stack);
  scheme__gc_push_root(gc, &vm->regs_root);

  if (scheme__gc_try_account(gc, INITIAL_STACK * sizeof(scheme_value))) {
    STACK = malloc(INITIAL_STACK * sizeof(scheme_value));
    /* Released with the machine. */
    vm->stack_cap = INITIAL_STACK;
  }
  if (STACK == NULL) {
    scheme_vm_free(vm);
    return SCHEME_ERROR_OUT_OF_MEMORY;
  }

  static const struct {
    const scheme__builtin *table;
    const size_t *count;
  } tables[] = {
      {scheme__base_builtins, &scheme__base_builtin_count},
      {scheme__number_builtins, &scheme__number_builtin_count},
      {scheme__text_builtins, &scheme__text_builtin_count},
      {scheme__vector_builtins, &scheme__vector_builtin_count},
      {scheme__port_builtins, &scheme__port_builtin_count},
      {scheme__control_builtins, &scheme__control_builtin_count},
      {scheme__record_builtins, &scheme__record_builtin_count},
      {scheme__system_builtins, &scheme__system_builtin_count},
  };
  scheme_status s = SCHEME_OK;
  if (!scheme_make_environment(gc, &vm->regs[REG_ENV]))
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  if (s == SCHEME_OK)
    s = make_halt(vm);
  for (size_t k = 0; k < sizeof(tables) / sizeof(*tables); k++) {
    if (s == SCHEME_OK)
      s = define_builtins(vm, tables[k].table, *tables[k].count);
  }
  if (s == SCHEME_OK)
    s = load_prelude(vm);
  if (s == SCHEME_OK) {
    /*
     * Programs get copies of the variables, so that redefining one does
     * not change the standard procedures that use it, and none of the
     * implementation's own, such as the records of the libraries, which
     * the compiler trusts.
     */
    vm->regs[REG_TEMP] = vm->regs[REG_ENV];
    if (!scheme_make_environment(gc, &vm->regs[REG_ENV]) ||
        !scheme__environment_import(gc, vm->regs[REG_ENV], vm->regs[REG_TEMP]))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
    else
      scheme__environment_of(vm->regs[REG_ENV])->system = vm->regs[REG_TEMP];
    vm->regs[REG_TEMP] = scheme_false();
  }
  if (s != SCHEME_OK) {
    scheme_vm_free(vm);
    return s;
  }
  *out = vm;
  return SCHEME_OK;
}

void scheme_vm_free(scheme_vm *vm) {
  if (vm == NULL)
    return;
  scheme__gc_pop_root(vm->gc, &vm->regs_root);
  scheme__gc_pop_root(vm->gc, &vm->stack);
  scheme__gc_release(vm->gc, STACK, vm->stack_cap * sizeof(scheme_value));
  free(vm);
}

/* The interface for the standard procedures. */

scheme_gc *scheme__vm_gc(scheme_vm *vm) { return vm->gc; }

void *scheme__vm_primitive_data(scheme_vm *vm) {
  return scheme__primitive_of(STACK[vm->call_base])->data;
}

scheme_value scheme__vm_primitive(const scheme_vm *vm) {
  return STACK[vm->call_base];
}

scheme_value scheme__vm_get(const scheme_vm *vm, scheme__vm_register r) {
  return vm->regs[r];
}

void scheme__vm_set(scheme_vm *vm, scheme__vm_register r, scheme_value v) {
  vm->regs[r] = v;
}

scheme_status scheme__vm_bad_argument(scheme_vm *vm, size_t index,
                                      scheme_status status) {
  vm->bad_argument = index;
  return status;
}

scheme_status scheme__vm_fail(scheme_vm *vm, scheme_status status,
                              const char *format, ...) {
  va_list ap;
  va_start(ap, format);
  vsnprintf(vm->message, sizeof(vm->message), format, ap);
  va_end(ap);
  return status;
}

scheme_status scheme__vm_tail_call(scheme_vm *vm, scheme_value proc,
                                   size_t first, size_t count,
                                   scheme_value list) {
  size_t n;
  if (!scheme__list_length(list, &n))
    return scheme__vm_fail(vm, SCHEME_ERROR_WRONG_TYPE,
                           "arguments are not a list");
  size_t base = vm->call_base;
  if (n > SIZE_MAX / 2 - base - count)
    return SCHEME_ERROR_RESTRICTION;
  scheme__budget_work(vm->budget, n);
  /* Before the arguments move, so that a failure still finds them. */
  SCHEME_GC_PROTECT(vm->gc, proc);
  SCHEME_GC_PROTECT(vm->gc, list);
  ensure_result r = ensure(vm, base + 2 + count + n);
  SCHEME_GC_UNPROTECT(vm->gc, list);
  SCHEME_GC_UNPROTECT(vm->gc, proc);
  switch (r) {
  case ENSURE_OK:
    break;
  case ENSURE_OVERFLOW:
    return scheme__vm_fail(vm, SCHEME_ERROR_RESTRICTION, "too many arguments");
  case ENSURE_NO_MEMORY:
    return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  if (count > 0)
    memmove(&STACK[base + 1], &STACK[base + 1 + first],
            count * sizeof(scheme_value));
  SP = base + 1 + count;
  STACK[base] = proc;
  for (; scheme_is_pair(list); list = scheme_cdr(list))
    push(vm, scheme_car(list));
  vm->control = CONTROL_TAIL_CALL;
  return SCHEME_OK;
}

scheme_status scheme__vm_capture(scheme_vm *vm, scheme_value *out) {
  bool ok = scheme__make_continuation(vm->gc, STACK, vm->call_base,
                                      vm->regs[REG_WINDERS], out);
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

scheme_status scheme__vm_resume(scheme_vm *vm, scheme_value k,
                                scheme_value value) {
  SCHEME_GC_PROTECT(vm->gc, k);
  SCHEME_GC_PROTECT(vm->gc, value);
  ensure_result r = ensure(vm, scheme__continuation_of(k)->length + 1);
  SCHEME_GC_UNPROTECT(vm->gc, value);
  SCHEME_GC_UNPROTECT(vm->gc, k);
  if (r != ENSURE_OK)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  const scheme__continuation *c = scheme__continuation_of(k);
  memcpy(STACK, c->stack, c->length * sizeof(scheme_value));
  SP = c->length;
  return_to_caller(vm, c->length, value);
  if (ensure(vm, frame_need(vm->code, vm->fp)) != ENSURE_OK)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  vm->control = CONTROL_RESUMED;
  return SCHEME_OK;
}

scheme_status scheme__vm_raise(scheme_vm *vm, scheme_value obj) {
  if (!scheme_is_procedure(vm->regs[REG_RAISE])) {
    scheme__vm_stop(vm, obj);
    return SCHEME_OK;
  }
  scheme_value list;
  if (!scheme_make_pair(vm->gc, obj, scheme_empty_list(), &list))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  return scheme__vm_tail_call(vm, vm->regs[REG_RAISE], 0, 0, list);
}

scheme_status scheme__vm_raise_error(scheme_vm *vm, scheme_value tag,
                                     const uint8_t *message, size_t len,
                                     scheme_value irritants) {
  scheme_value file, text = scheme_false(), obj;
  scheme_lexer_position p = current_position(vm, &file);
  SCHEME_GC_PROTECT(vm->gc, tag);
  SCHEME_GC_PROTECT(vm->gc, irritants);
  bool ok = scheme_make_string_utf8(vm->gc, message, len, &text) &&
            scheme_make_error_object(vm->gc, SCHEME_ERROR_KIND_GENERAL, text,
                                     irritants, p, file, &obj);
  SCHEME_GC_UNPROTECT(vm->gc, irritants);
  SCHEME_GC_UNPROTECT(vm->gc, tag);
  if (!ok)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme__error_object_of(obj)->tag = tag;
  scheme__gc_write_barrier(vm->gc, scheme__object_of(obj), tag);
  return scheme__vm_raise(vm, obj);
}

void scheme__vm_uncaught(scheme_vm *vm, scheme_value *obj) {
  note_trace(vm);
  scheme__vm_stop(vm, *obj);
}

void scheme__vm_stop(scheme_vm *vm, scheme_value obj) {
  vm->regs[REG_RAISED] = obj;
  vm->exiting = false;
  vm->control = CONTROL_STOP;
}

void scheme__vm_exit(scheme_vm *vm, scheme_value obj) {
  scheme__vm_stop(vm, obj);
  vm->exiting = true;
}

int scheme_vm_exit_code(const scheme_vm *vm) {
  scheme_value obj = vm->regs[REG_RAISED];
  if (scheme_is_false(obj))
    return EXIT_FAILURE;
  if (scheme_is_fixnum(obj))
    return (int)(scheme_fixnum_value(obj) & 0xff);
  return EXIT_SUCCESS;
}

scheme_status scheme_vm_set_command_line(scheme_vm *vm, int argc,
                                         char *const argv[]) {
  scheme_value *line = &vm->regs[REG_COMMAND_LINE];
  *line = scheme_empty_list();
  for (int k = argc; k-- > 0;) {
    /* Bytes that are not UTF-8 become replacement characters. */
    size_t len = strlen(argv[k]);
    uint8_t *text = malloc(3 * len + 1);
    if (text == NULL)
      return SCHEME_ERROR_OUT_OF_MEMORY;
    size_t n = 0;
    for (size_t i = 0; i < len;) {
      size_t step = 1;
      while (step <= 4 && i + step <= len &&
             !unicode_is_valid_utf8((const uint8_t *)argv[k] + i, step))
        step++;
      if (step <= 4 && i + step <= len) {
        memcpy(text + n, argv[k] + i, step);
        n += step;
        i += step;
      } else {
        memcpy(text + n, "\xEF\xBF\xBD", 3);
        n += 3;
        i++;
      }
    }
    scheme_value arg;
    bool ok = scheme_make_string_utf8(vm->gc, text, n, &arg) &&
              scheme_make_pair(vm->gc, arg, *line, line);
    free(text);
    if (!ok)
      return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  return SCHEME_OK;
}

scheme_lexer_position scheme__vm_position(const scheme_vm *vm,
                                          scheme_value *file) {
  return current_position(vm, file);
}
