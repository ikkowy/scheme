#include "vm.h"

#include "builtins.h"
#include "bytecode.h"
#include "environment.h"
#include "error_object.h"
#include "port.h"
#include "str.h"
#include "symbol.h"
#include "unicode.h"
#include "vector.h"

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
    STACK_RESERVE = 4096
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
    REG_RAISE,                  /* the procedure raise */
    REG_INVOKE,                 /* how continuations are called */
    REG_RAISED,
    REG_RESULT,
    REG_HALT,                   /* the closure the outermost call returns to */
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
    scheme__gc_root stack;      /* count is the stack pointer */
    size_t stack_cap;
    size_t stack_limit;
    bool in_reserve;
    scheme_value regs[REG_COUNT];
    scheme__gc_root regs_root;

    const scheme__code *code;   /* of the running closure */
    size_t fp;
    size_t pc;
    size_t insn;                /* where the running instruction starts */

    size_t call_base;           /* the slot of the running primitive */
    control control;
    size_t bad_argument;        /* SIZE_MAX if none */
    char message[256];
    bool running;
    bool exiting;               /* the stop is an exit */
};

static const scheme_lexer_position NO_POSITION = { 0, 0 };

#define SP (vm->stack.count)
#define STACK (vm->stack.values)

static void push(scheme_vm *vm, scheme_value v)
{
    assert(SP < vm->stack_cap);
    STACK[SP++] = v;
}

static scheme_value pop(scheme_vm *vm)
{
    assert(SP > 0);
    return STACK[--SP];
}

static scheme_value constant(const scheme__code *code, size_t k)
{
    return scheme_vector_ref(code->constants, k);
}

static size_t fixnum_index(scheme_value v)
{
    return (size_t)scheme_fixnum_value(v);
}

typedef enum { ENSURE_OK, ENSURE_OVERFLOW, ENSURE_NO_MEMORY } ensure_result;

/* Makes room for needed slots in all. */
static ensure_result ensure(scheme_vm *vm, size_t needed)
{
    size_t limit = vm->stack_limit + (vm->in_reserve ? STACK_RESERVE : 0);
    if (needed > limit)
        return ENSURE_OVERFLOW;
    if (needed <= vm->stack_cap)
        return ENSURE_OK;
    size_t cap = vm->stack_cap;
    while (cap < needed)
        cap = cap <= limit / 2 ? cap * 2 : limit;
    scheme_value *stack = realloc(STACK, cap * sizeof(*stack));
    if (stack == NULL)
        return ENSURE_NO_MEMORY;
    STACK = stack;
    vm->stack_cap = cap;
    return ENSURE_OK;
}

/* The slots a frame of code at fp needs. */
static size_t frame_need(const scheme__code *code, size_t fp)
{
    return fp + 1 + code->params + (code->rest ? 1 : 0) + code->locals
           + code->max_depth;
}

static bool find_line(const scheme__code *code, size_t pc,
                      scheme_lexer_position *out)
{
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
            return true;
        }
    }
    return false;
}

/*
 * The source position of the running instruction, or of the nearest call
 * up the stack that has one.
 */
static scheme_lexer_position current_position(const scheme_vm *vm)
{
    const scheme__code *code = vm->code;
    size_t pc = vm->insn;
    size_t fp = vm->fp;
    scheme_lexer_position p;
    for (;;) {
        if (find_line(code, pc, &p))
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

/* Continues at the record below base with value as the result. */
static void return_to_caller(scheme_vm *vm, size_t base, scheme_value value)
{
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
static scheme_status raise_object(scheme_vm *vm, scheme_value obj)
{
    if (!scheme_is_procedure(vm->regs[REG_RAISE])) {
        vm->regs[REG_RAISED] = obj;
        return SCHEME_ERROR_UNCAUGHT;
    }
    ensure_result r = ensure(vm, SP + 5);
    if (r == ENSURE_OVERFLOW) {
        vm->in_reserve = true;
        r = ensure(vm, SP + 5);
    }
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
                                 const char *message)
{
    scheme_value text, obj;
    if (!scheme_make_string_utf8(vm->gc, (const uint8_t *)message,
                                 strlen(message), &text)
        || !scheme_make_error_object(vm->gc, kind, text, vm->regs[REG_TEMP],
                                     current_position(vm), &obj))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    vm->regs[REG_TEMP] = scheme_false();
    return raise_object(vm, obj);
}

/* Puts a list of count stack slots from first on into REG_TEMP. */
static bool irritants(scheme_vm *vm, size_t first, size_t count)
{
    return scheme__list_from(vm->gc, &STACK[first], count,
                             &vm->regs[REG_TEMP]);
}

static scheme_status raise_with(scheme_vm *vm, const char *message,
                                scheme_value irritant)
{
    if (!scheme_make_pair(vm->gc, irritant, scheme_empty_list(),
                          &vm->regs[REG_TEMP]))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return raise_error(vm, SCHEME_ERROR_KIND_GENERAL, message);
}

static scheme_status overflow(scheme_vm *vm, ensure_result r)
{
    if (r == ENSURE_NO_MEMORY || vm->in_reserve)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    vm->regs[REG_TEMP] = scheme_empty_list();
    return raise_error(vm, SCHEME_ERROR_KIND_GENERAL, "stack overflow");
}

static scheme_status arity_error(scheme_vm *vm, size_t base, size_t argc,
                                 size_t min, size_t max)
{
    char message[200];
    size_t len;
    const char *name = scheme__procedure_name(STACK[base], &len);
    if (name == NULL) {
        name = "procedure";
        len = strlen(name);
    }
    if (len > 100)
        len = 100;
    const char *plural = (max == SCHEME_ANY_ARGS ? min : max) == 1 ? ""
                                                                    : "s";
    if (min == max)
        snprintf(message, sizeof(message),
                 "%.*s: expected %zu argument%s, got %zu", (int)len, name,
                 min, plural, argc);
    else if (max == SCHEME_ANY_ARGS)
        snprintf(message, sizeof(message),
                 "%.*s: expected at least %zu argument%s, got %zu",
                 (int)len, name, min, plural, argc);
    else
        snprintf(message, sizeof(message),
                 "%.*s: expected %zu to %zu arguments, got %zu", (int)len,
                 name, min, max, argc);
    if (!irritants(vm, base + 1, argc))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return raise_error(vm, SCHEME_ERROR_KIND_GENERAL, message);
}

static scheme_status enter_closure(scheme_vm *vm, size_t base, size_t argc)
{
    scheme_value proc = STACK[base];
    const scheme__code *code =
        scheme__code_of(scheme__closure_of(proc)->code);
    if (argc < code->params || (!code->rest && argc > code->params))
        return arity_error(vm, base, argc, code->params,
                           code->rest ? SCHEME_ANY_ARGS : code->params);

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
    vm->regs[REG_CLOSURE] = proc;
    vm->code = code;
    vm->fp = base;
    vm->pc = 0;
    return SCHEME_OK;
}

static const char *status_text(scheme_status s)
{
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
    case SCHEME_EXIT:
        return "exit";
    }
    return "unknown error";
}

/* Raises the failure of the primitive at base as an error. */
static scheme_status primitive_failed(scheme_vm *vm, size_t base,
                                      size_t argc, scheme_status status)
{
    if (status == SCHEME_ERROR_OUT_OF_MEMORY)
        return status;
    const char *name = scheme__primitive_of(STACK[base])->name;
    const char *text = vm->message[0] != '\0' ? vm->message
                                              : status_text(status);
    char message[400];
    snprintf(message, sizeof(message), "%s: %s", name, text);

    bool ok = vm->bad_argument < argc
                  ? irritants(vm, base + 1 + vm->bad_argument, 1)
                  : irritants(vm, base + 1, argc);
    if (!ok)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_error_kind kind = status == SCHEME_ERROR_READ
                                 ? SCHEME_ERROR_KIND_READ
                             : status == SCHEME_ERROR_FILE
                                 ? SCHEME_ERROR_KIND_FILE
                                 : SCHEME_ERROR_KIND_GENERAL;
    return raise_error(vm, kind, message);
}

/*
 * Calls the procedure at base with the arguments above it. Returns
 * SCHEME_OK to go on running, or why the machine has to stop.
 */
static scheme_status call(scheme_vm *vm, size_t base)
{
    for (;;) {
        scheme_value proc = STACK[base];
        size_t argc = SP - base - 1;
        switch (scheme_type_of(proc)) {
        case SCHEME_TYPE_CLOSURE:
            return enter_closure(vm, base, argc);
        case SCHEME_TYPE_PRIMITIVE: {
            const scheme__primitive *p = scheme__primitive_of(proc);
            if (argc < p->min_args || argc > p->max_args)
                return arity_error(vm, base, argc, p->min_args,
                                   p->max_args);
            vm->call_base = base;
            vm->control = CONTROL_NONE;
            vm->bad_argument = SIZE_MAX;
            vm->message[0] = '\0';
            scheme_value result = scheme_unspecified();
            scheme_status s = p->fn(vm, &STACK[base + 1], argc, &result);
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
            /* The prelude unwinds the dynamic extent before resuming. */
            if (!scheme_is_procedure(vm->regs[REG_INVOKE]))
                return raise_with(vm, "continuations are not available",
                                  proc);
            ensure_result r = ensure(vm, SP + 1);
            if (r != ENSURE_OK)
                return overflow(vm, r);
            memmove(&STACK[base + 2], &STACK[base + 1],
                    argc * sizeof(scheme_value));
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

static scheme_status unassigned_error(scheme_vm *vm, scheme_value name)
{
    return raise_with(vm, "variable used before its definition", name);
}

static scheme_status run(scheme_vm *vm, scheme_value *result)
{
    for (;;) {
        const scheme__code *code = vm->code;
        uint32_t word = code->code[vm->pc];
        vm->insn = vm->pc++;
        size_t a = scheme__operand_of(word);
        scheme_status s = SCHEME_OK;
        switch (scheme__opcode_of(word)) {
        case SCHEME__OP_CONST:
            push(vm, constant(code, a));
            break;
        case SCHEME__OP_LOCAL:
            push(vm, STACK[vm->fp + 1 + a]);
            break;
        case SCHEME__OP_LOCAL_CHECKED: {
            scheme_value v = STACK[vm->fp + 1 + a];
            size_t name = code->code[vm->pc++];
            if (scheme__is_unassigned(v))
                s = unassigned_error(vm, constant(code, name));
            else
                push(vm, v);
            break;
        }
        case SCHEME__OP_SET_LOCAL:
            STACK[vm->fp + 1 + a] = pop(vm);
            break;
        case SCHEME__OP_FREE:
            push(vm, scheme__closure_of(vm->regs[REG_CLOSURE])->free[a]);
            break;
        case SCHEME__OP_BOX_LOCAL:
        case SCHEME__OP_NEW_BOX: {
            scheme_value *slot = &STACK[vm->fp + 1 + a];
            scheme_value init = scheme__opcode_of(word) == SCHEME__OP_NEW_BOX
                                    ? scheme__unassigned()
                                    : *slot;
            scheme_value box;
            if (!scheme__make_box(vm->gc, init, &box))
                return SCHEME_ERROR_OUT_OF_MEMORY;
            STACK[vm->fp + 1 + a] = box;
            break;
        }
        case SCHEME__OP_UNBOX: {
            scheme_value v = scheme__box_of(STACK[SP - 1])->value;
            if (scheme__is_unassigned(v))
                s = unassigned_error(vm, constant(code, a));
            else
                STACK[SP - 1] = v;
            break;
        }
        case SCHEME__OP_SET_BOX: {
            scheme_value v = pop(vm);
            scheme__box_of(pop(vm))->value = v;
            break;
        }
        case SCHEME__OP_GLOBAL: {
            scheme__cell *cell = scheme__cell_of(constant(code, a));
            if (scheme__is_unassigned(cell->value))
                s = raise_with(vm, "unbound variable", cell->name);
            else
                push(vm, cell->value);
            break;
        }
        case SCHEME__OP_SET_GLOBAL: {
            scheme__cell *cell = scheme__cell_of(constant(code, a));
            if (scheme__is_unassigned(cell->value))
                s = raise_with(vm, "unbound variable", cell->name);
            else
                cell->value = pop(vm);
            break;
        }
        case SCHEME__OP_DEFINE_GLOBAL:
            scheme__cell_of(constant(code, a))->value = pop(vm);
            break;
        case SCHEME__OP_POP:
            pop(vm);
            break;
        case SCHEME__OP_JUMP:
            vm->pc = a;
            break;
        case SCHEME__OP_JUMP_IF_FALSE:
            if (scheme_is_false(pop(vm)))
                vm->pc = a;
            break;
        case SCHEME__OP_MAKE_CLOSURE: {
            size_t count = code->code[vm->pc++];
            scheme_value closure;
            if (!scheme__make_closure(vm->gc, constant(code, a), count,
                                      &closure))
                return SCHEME_ERROR_OUT_OF_MEMORY;
            scheme__closure *c = scheme__closure_of(closure);
            SP -= count;
            for (size_t k = 0; k < count; k++)
                c->free[k] = STACK[SP + k];
            push(vm, closure);
            break;
        }
        case SCHEME__OP_FRAME:
            push(vm, vm->regs[REG_CLOSURE]);
            push(vm, scheme_make_fixnum((intptr_t)vm->fp));
            push(vm, scheme_make_fixnum(0));
            break;
        case SCHEME__OP_CALL: {
            size_t base = SP - a - 1;
            STACK[base - 1] = scheme_make_fixnum((intptr_t)vm->pc);
            s = call(vm, base);
            break;
        }
        case SCHEME__OP_TAIL_CALL:
            memmove(&STACK[vm->fp], &STACK[SP - a - 1],
                    (a + 1) * sizeof(scheme_value));
            SP = vm->fp + a + 1;
            s = call(vm, vm->fp);
            break;
        case SCHEME__OP_RETURN: {
            scheme_value v = pop(vm);
            return_to_caller(vm, vm->fp, v);
            break;
        }
        case SCHEME__OP_HALT:
            *result = pop(vm);
            return SCHEME_OK;
        }
        if (s != SCHEME_OK)
            return s;
    }
}

static scheme_status execute(scheme_vm *vm, scheme_value proc,
                             scheme_value args, scheme_value *result)
{
    assert(!vm->running);
    size_t argc;
    if (!scheme__list_length(args, &argc))
        return SCHEME_ERROR_WRONG_TYPE;
    vm->in_reserve = false;
    SP = 0;
    if (vm->stack_cap > RETAINED_STACK) {
        /* Gives back what a deep recursion left behind. */
        scheme_value *stack = realloc(STACK,
                                      RETAINED_STACK * sizeof(*stack));
        if (stack != NULL) {
            STACK = stack;
            vm->stack_cap = RETAINED_STACK;
        }
    }
    if (ensure(vm, 4 + argc) != ENSURE_OK)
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
        vm->regs[REG_WINDERS] = scheme_empty_list();
        vm->regs[REG_HANDLERS] = scheme_empty_list();
    }
    SP = 0;
    vm->regs[REG_CLOSURE] = halt;
    vm->regs[REG_TEMP] = scheme_false();
    vm->running = false;
    return s;
}

scheme_status scheme_vm_apply(scheme_vm *vm, scheme_value procedure,
                              scheme_value args, scheme_value *result)
{
    vm->regs[REG_RESULT] = scheme_false();
    return execute(vm, procedure, args, result);
}

scheme_status scheme_vm_eval(scheme_vm *vm, scheme_value form,
                             const scheme_source_map *map,
                             scheme_value *result,
                             scheme_syntax_error *error)
{
    vm->regs[REG_RESULT] = scheme_false();
    scheme_value thunk;
    scheme_status s = scheme_compile(vm->gc, vm->regs[REG_ENV], form, map,
                                     &thunk, error);
    if (s == SCHEME_ERROR_SYNTAX && error != NULL)
        vm->regs[REG_RESULT] = error->form;
    if (s != SCHEME_OK)
        return s;
    return execute(vm, thunk, scheme_empty_list(), result);
}

scheme_value scheme_vm_raised(const scheme_vm *vm)
{
    return vm->regs[REG_RAISED];
}

scheme_value scheme_vm_environment(const scheme_vm *vm)
{
    return vm->regs[REG_ENV];
}

size_t scheme_vm_value_count(scheme_value result)
{
    return scheme__is_values(result) ? scheme__values_of(result)->count : 1;
}

scheme_value scheme_vm_value(scheme_value result, size_t k)
{
    if (!scheme__is_values(result)) {
        assert(k == 0);
        return result;
    }
    assert(k < scheme__values_of(result)->count);
    return scheme__values_of(result)->values[k];
}

void scheme__vm_set_stack_limit(scheme_vm *vm, size_t slots)
{
    vm->stack_limit = slots;
}

/* The closure that the outermost frame returns to. */
static scheme_status make_halt(scheme_vm *vm)
{
    uint32_t code = scheme__instruction(SCHEME__OP_HALT, 0);
    scheme__code_template t = {
        &code, 1, NULL, 0, NULL, 0, scheme_false(), 0, false, 0, 1
    };
    if (!scheme__make_code(vm->gc, &t, &vm->regs[REG_TEMP])
        || !scheme__make_closure(vm->gc, vm->regs[REG_TEMP], 0,
                                 &vm->regs[REG_HALT]))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    vm->regs[REG_TEMP] = scheme_false();
    return SCHEME_OK;
}

static scheme_status define_builtins(scheme_vm *vm,
                                     const scheme__builtin *table,
                                     size_t count)
{
    for (size_t k = 0; k < count; k++) {
        const scheme__builtin *b = &table[k];
        scheme_value *temp = &vm->regs[REG_TEMP];
        if (!scheme_make_primitive(vm->gc, b->fn, b->name, b->min_args,
                                   b->max_args, temp))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        scheme_value name;
        if (!scheme_intern_utf8(vm->gc, (const uint8_t *)b->name,
                                strlen(b->name), &name)
            || !scheme_environment_define(vm->gc, vm->regs[REG_ENV], name,
                                          *temp))
            return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    vm->regs[REG_TEMP] = scheme_false();
    return SCHEME_OK;
}

static scheme_status lookup(scheme_vm *vm, const char *name,
                            scheme_value *out)
{
    scheme_value symbol;
    if (!scheme_intern_utf8(vm->gc, (const uint8_t *)name, strlen(name),
                            &symbol))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    if (!scheme_environment_lookup(vm->regs[REG_ENV], symbol, out))
        return SCHEME_ERROR_SYNTAX;
    return SCHEME_OK;
}

static scheme_status load_prelude(scheme_vm *vm)
{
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
    return s;
}

scheme_status scheme_vm_new(scheme_gc *gc, scheme_value input,
                            scheme_value output, scheme_value error,
                            scheme_vm **out)
{
    scheme_vm *vm = calloc(1, sizeof(*vm));
    if (vm == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    vm->gc = gc;
    vm->stack_limit = DEFAULT_STACK_LIMIT;
    for (size_t k = 0; k < REG_COUNT; k++)
        vm->regs[k] = scheme_false();
    vm->regs[REG_WINDERS] = scheme_empty_list();
    vm->regs[REG_HANDLERS] = scheme_empty_list();
    vm->regs[REG_INPUT] = input;
    vm->regs[REG_OUTPUT] = output;
    vm->regs[REG_ERROR] = error;
    vm->regs[REG_COMMAND_LINE] = scheme_empty_list();
    vm->stack = (scheme__gc_root){ NULL, 0, NULL };
    vm->regs_root = (scheme__gc_root){ vm->regs, REG_COUNT, NULL };
    scheme__gc_push_root(gc, &vm->stack);
    scheme__gc_push_root(gc, &vm->regs_root);

    STACK = malloc(INITIAL_STACK * sizeof(scheme_value));
    if (STACK == NULL) {
        scheme_vm_free(vm);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    vm->stack_cap = INITIAL_STACK;

    static const struct {
        const scheme__builtin *table;
        const size_t *count;
    } tables[] = {
        { scheme__base_builtins, &scheme__base_builtin_count },
        { scheme__number_builtins, &scheme__number_builtin_count },
        { scheme__text_builtins, &scheme__text_builtin_count },
        { scheme__vector_builtins, &scheme__vector_builtin_count },
        { scheme__port_builtins, &scheme__port_builtin_count },
        { scheme__control_builtins, &scheme__control_builtin_count },
        { scheme__record_builtins, &scheme__record_builtin_count },
        { scheme__system_builtins, &scheme__system_builtin_count },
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
         * not change the standard procedures that use it.
         */
        vm->regs[REG_TEMP] = vm->regs[REG_ENV];
        if (!scheme_make_environment(gc, &vm->regs[REG_ENV])
            || !scheme__environment_import(gc, vm->regs[REG_ENV],
                                           vm->regs[REG_TEMP]))
            s = SCHEME_ERROR_OUT_OF_MEMORY;
        else
            scheme__environment_of(vm->regs[REG_ENV])->system =
                vm->regs[REG_TEMP];
        vm->regs[REG_TEMP] = scheme_false();
    }
    if (s != SCHEME_OK) {
        scheme_vm_free(vm);
        return s;
    }
    *out = vm;
    return SCHEME_OK;
}

void scheme_vm_free(scheme_vm *vm)
{
    if (vm == NULL)
        return;
    scheme__gc_pop_root(vm->gc, &vm->regs_root);
    scheme__gc_pop_root(vm->gc, &vm->stack);
    free(STACK);
    free(vm);
}

/* The interface for the standard procedures. */

scheme_gc *scheme__vm_gc(scheme_vm *vm)
{
    return vm->gc;
}

scheme_value scheme__vm_get(const scheme_vm *vm, scheme__vm_register r)
{
    return vm->regs[r];
}

void scheme__vm_set(scheme_vm *vm, scheme__vm_register r, scheme_value v)
{
    vm->regs[r] = v;
}

scheme_status scheme__vm_bad_argument(scheme_vm *vm, size_t index,
                                      scheme_status status)
{
    vm->bad_argument = index;
    return status;
}

scheme_status scheme__vm_fail(scheme_vm *vm, scheme_status status,
                              const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(vm->message, sizeof(vm->message), format, ap);
    va_end(ap);
    return status;
}

scheme_status scheme__vm_tail_call(scheme_vm *vm, scheme_value proc,
                                   size_t first, size_t count,
                                   scheme_value list)
{
    size_t n;
    if (!scheme__list_length(list, &n))
        return scheme__vm_fail(vm, SCHEME_ERROR_WRONG_TYPE,
                               "arguments are not a list");
    size_t base = vm->call_base;
    if (n > SIZE_MAX / 2 - base - count)
        return SCHEME_ERROR_RESTRICTION;
    if (count > 0)
        memmove(&STACK[base + 1], &STACK[base + 1 + first],
                count * sizeof(scheme_value));
    SP = base + 1 + count;
    switch (ensure(vm, base + 2 + count + n)) {
    case ENSURE_OK:
        break;
    case ENSURE_OVERFLOW:
        return scheme__vm_fail(vm, SCHEME_ERROR_RESTRICTION,
                               "too many arguments");
    case ENSURE_NO_MEMORY:
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    STACK[base] = proc;
    for (; scheme_is_pair(list); list = scheme_cdr(list))
        push(vm, scheme_car(list));
    vm->control = CONTROL_TAIL_CALL;
    return SCHEME_OK;
}

scheme_status scheme__vm_capture(scheme_vm *vm, scheme_value *out)
{
    bool ok = scheme__make_continuation(vm->gc, STACK, vm->call_base,
                                        vm->regs[REG_WINDERS], out);
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

scheme_status scheme__vm_resume(scheme_vm *vm, scheme_value k,
                                scheme_value value)
{
    const scheme__continuation *c = scheme__continuation_of(k);
    if (ensure(vm, c->length + 1) != ENSURE_OK)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    memcpy(STACK, c->stack, c->length * sizeof(scheme_value));
    SP = c->length;
    return_to_caller(vm, c->length, value);
    if (ensure(vm, frame_need(vm->code, vm->fp)) != ENSURE_OK)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    vm->control = CONTROL_RESUMED;
    return SCHEME_OK;
}

scheme_status scheme__vm_raise(scheme_vm *vm, scheme_value obj)
{
    if (!scheme_is_procedure(vm->regs[REG_RAISE])) {
        scheme__vm_stop(vm, obj);
        return SCHEME_OK;
    }
    scheme_value list;
    if (!scheme_make_pair(vm->gc, obj, scheme_empty_list(), &list))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return scheme__vm_tail_call(vm, vm->regs[REG_RAISE], 0, 0, list);
}

void scheme__vm_stop(scheme_vm *vm, scheme_value obj)
{
    vm->regs[REG_RAISED] = obj;
    vm->exiting = false;
    vm->control = CONTROL_STOP;
}

void scheme__vm_exit(scheme_vm *vm, scheme_value obj)
{
    scheme__vm_stop(vm, obj);
    vm->exiting = true;
}

int scheme_vm_exit_code(const scheme_vm *vm)
{
    scheme_value obj = vm->regs[REG_RAISED];
    if (scheme_is_false(obj))
        return EXIT_FAILURE;
    if (scheme_is_fixnum(obj))
        return (int)(scheme_fixnum_value(obj) & 0xff);
    return EXIT_SUCCESS;
}

scheme_status scheme_vm_set_command_line(scheme_vm *vm, int argc,
                                         char *const argv[])
{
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
            while (step <= 4 && i + step <= len
                   && !unicode_is_valid_utf8((const uint8_t *)argv[k] + i,
                                             step))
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
        bool ok = scheme_make_string_utf8(vm->gc, text, n, &arg)
                  && scheme_make_pair(vm->gc, arg, *line, line);
        free(text);
        if (!ok)
            return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return SCHEME_OK;
}

scheme_lexer_position scheme__vm_position(const scheme_vm *vm)
{
    return current_position(vm);
}
