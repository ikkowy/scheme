#include "scheme.h"

#include "bigint.h"
#include "builtins.h"
#include "environment.h"
#include "module.h"
#include "number.h"
#include "report.h"
#include "str.h"
#include "symbol.h"
#include "unicode.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

_Static_assert((int)SCHEME_ALLOW_FILES == (int)SCHEME__CAPABILITY_FILES &&
                   (int)SCHEME_ALLOW_PROCESS ==
                       (int)SCHEME__CAPABILITY_PROCESS &&
                   (int)SCHEME_ALLOW_TIME == (int)SCHEME__CAPABILITY_TIME,
               "capabilities must match");

/* Where one of the outputs goes. */
typedef struct {
  scheme_instance *instance;
  scheme_stream stream;
} sink;

/* A host procedure, named by text that outlives its primitive. */
typedef struct host {
  struct host *next;
  scheme_host_procedure *procedure;
  void *data;
  char name[];
} host;

struct scheme_instance {
  scheme_config config;
  scheme_gc *gc;
  scheme_vm *vm;
  /* The current ports. */
  scheme_value ports[3];
  scheme__gc_root ports_root; /* stays until the collector goes */
  sink sinks[2];
  size_t written; /* bytes output in this evaluation */
  bool evaluating;
  host *hosts;
  scheme__modules *modules; /* NULL until one is added */
};

struct scheme_call {
  scheme_vm *vm;
  scheme_value *args;
  size_t argc;
  scheme_value *result;
  char **strings; /* copies of arguments handed out */
  size_t string_count;
  size_t string_bytes; /* counted toward the heap */
  bool out_of_memory;
  char message[200];
};

static bool sink_write(void *state, const uint8_t *buf, size_t len) {
  sink *s = state;
  scheme_instance *instance = s->instance;
  size_t limit = instance->config.output_limit;
  if (limit != 0 &&
      (instance->written > limit || len > limit - instance->written)) {
    scheme__budget_stop(scheme__gc_budget(instance->gc),
                        SCHEME_ERROR_OUTPUT_LIMIT);
    return false;
  }
  instance->written += len;
  return instance->config.write == NULL ||
         instance->config.write(instance->config.data, s->stream,
                                (const char *)buf, len);
}

static bool source_read(void *state, uint8_t *buf, size_t cap, size_t *count) {
  scheme_instance *instance = state;
  *count = 0;
  if (instance->config.read == NULL)
    return true;
  if (!instance->config.read(instance->config.data, (char *)buf, cap, count))
    return false;
  if (*count > cap)
    *count = cap;
  return true;
}

static const scheme_port_ops SINK_OPS = {NULL, sink_write, NULL, NULL};
static const scheme_port_ops SOURCE_OPS = {source_read, NULL, NULL, NULL};

static uint64_t mix(uint64_t x) {
  x = (x ^ x >> 30) * 0xbf58476d1ce4e5b9u;
  x = (x ^ x >> 27) * 0x94d049bb133111ebu;
  return x ^ x >> 31;
}

/* The key of the hash of names, unforeseeable unless the host gives one. */
static void choose_hash_key(const scheme_instance *instance, uint64_t key[2]) {
  key[0] = instance->config.hash_key[0];
  key[1] = instance->config.hash_key[1];
  if (key[0] != 0 || key[1] != 0)
    return;
  struct timespec now = {0, 0};
  timespec_get(&now, TIME_UTC);
  uint64_t sources[] = {(uint64_t)now.tv_sec,
                        (uint64_t)now.tv_nsec,
                        (uint64_t)clock(),
                        (uint64_t)(uintptr_t)instance,
                        (uint64_t)(uintptr_t)instance->gc,
                        (uint64_t)(uintptr_t)&now};
  uint64_t x = 0;
  for (size_t k = 0; k < sizeof(sources) / sizeof(*sources); k++)
    x = mix(x + sources[k] + 0x9e3779b97f4a7c15u);
  key[0] = mix(x + 1);
  key[1] = mix(x + 2);
}

scheme_instance *scheme_instance_new(const scheme_config *config) {
  scheme_instance *instance = calloc(1, sizeof(*instance));
  if (instance == NULL)
    return NULL;
  if (config != NULL)
    instance->config = *config;
  /* The caller's string may go away. */
  instance->config.library_path = NULL;
  instance->gc = scheme_gc_new();
  scheme_gc *gc = instance->gc;
  if (gc == NULL || !scheme__gc_set_library_path(
                        gc, config != NULL ? config->library_path : NULL)) {
    scheme_instance_free(instance);
    return NULL;
  }
  uint64_t key[2];
  choose_hash_key(instance, key);
  scheme__symbol_table_set_key(scheme__gc_symbols(gc), key);
  scheme__gc_set_capabilities(gc, instance->config.capabilities &
                                      SCHEME__CAPABILITY_ALL);
  if (instance->config.memory_limit != 0)
    scheme__gc_set_limit(gc, instance->config.memory_limit);

  for (size_t k = 0; k < 3; k++)
    instance->ports[k] = scheme_false();
  instance->ports_root = (scheme__gc_root){instance->ports, 3, NULL};
  scheme__gc_push_root(gc, &instance->ports_root);
  instance->sinks[0] = (sink){instance, SCHEME_OUTPUT};
  instance->sinks[1] = (sink){instance, SCHEME_ERROR_OUTPUT};
  scheme_status s = scheme_make_port(gc, &SOURCE_OPS, instance,
                                     SCHEME_PORT_INPUT, &instance->ports[0]);
  for (size_t k = 0; k < 2 && s == SCHEME_OK; k++)
    s = scheme_make_port(gc, &SINK_OPS, &instance->sinks[k], SCHEME_PORT_OUTPUT,
                         &instance->ports[k + 1]);
  if (s == SCHEME_OK)
    s = scheme_vm_new(gc, instance->ports[0], instance->ports[1],
                      instance->ports[2], &instance->vm);
  if (s != SCHEME_OK) {
    scheme_instance_free(instance);
    return NULL;
  }
  if (instance->config.stack_limit != 0)
    scheme__vm_set_stack_limit(instance->vm, instance->config.stack_limit);
  return instance;
}

void scheme_instance_free(scheme_instance *instance) {
  if (instance == NULL)
    return;
  /* Its roots came after the machine's. */
  scheme__modules_free(instance->modules);
  scheme_vm_free(instance->vm);
  scheme_gc_free(instance->gc);
  while (instance->hosts != NULL) {
    host *next = instance->hosts->next;
    free(instance->hosts);
    instance->hosts = next;
  }
  free(instance);
}

void scheme_instance_interrupt(scheme_instance *instance) {
  scheme__budget_interrupt(scheme__gc_budget(instance->gc));
}

size_t scheme_instance_memory(scheme_instance *instance) {
  if (!instance->evaluating)
    scheme_gc_collect(instance->gc);
  return scheme_gc_allocated_bytes(instance->gc);
}

int scheme_instance_exit_code(const scheme_instance *instance) {
  return scheme_vm_exit_code(instance->vm);
}

static scheme_result result_of(scheme_status s) {
  switch (s) {
  case SCHEME_OK:
    return SCHEME_RESULT_OK;
  case SCHEME_ERROR_OUT_OF_MEMORY:
    return SCHEME_RESULT_OUT_OF_MEMORY;
  case SCHEME_ERROR_STEP_LIMIT:
    return SCHEME_RESULT_STEP_LIMIT;
  case SCHEME_ERROR_TIMEOUT:
    return SCHEME_RESULT_TIMEOUT;
  case SCHEME_ERROR_INTERRUPTED:
    return SCHEME_RESULT_INTERRUPTED;
  case SCHEME_ERROR_OUTPUT_LIMIT:
    return SCHEME_RESULT_OUTPUT_LIMIT;
  case SCHEME_EXIT:
    return SCHEME_RESULT_EXIT;
  default:
    return SCHEME_RESULT_ERROR;
  }
}

/* A malloc'd copy of text. */
static char *copy_text(const char *text) {
  char *copy = malloc(strlen(text) + 1);
  if (copy != NULL)
    strcpy(copy, text);
  return copy;
}

/* What text_out says for an evaluation that did not end by an error. */
static const char *ending_text(scheme_status s) {
  switch (s) {
  case SCHEME_ERROR_OUT_OF_MEMORY:
    return "out of memory";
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
  default:
    return "input/output failed";
  }
}

/* Takes the output collected by a string port as malloc'd UTF-8. */
static char *collected(scheme_gc *gc, scheme_value port) {
  scheme_value string;
  if (scheme_get_output_string(gc, port, &string) != SCHEME_OK)
    return NULL;
  size_t len = scheme_string_utf8_length(string);
  char *text = malloc(len + 1);
  if (text != NULL) {
    scheme_string_to_utf8(string, (uint8_t *)text);
    text[len] = '\0';
  }
  return text;
}

/* The values of an evaluation, rooted together. */
enum { V_INPUT, V_RESULT, V_FORM, V_FILE, V_REPORT, V_COUNT };

/*
 * Reads and evaluates the forms of the port in vals[V_INPUT], leaving in
 * vals[V_RESULT] the last result and in vals[V_FORM] the faulty form of a
 * syntax error. vals[V_FORM] also holds each form while it is compiled.
 */
static scheme_status eval_all(scheme_instance *instance, scheme_value *vals,
                              scheme_read_error *read_error,
                              scheme_syntax_error *syntax_error) {
  scheme_gc *gc = instance->gc;
  scheme_source_map *map = scheme_source_map_new(gc);
  if (map == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme_status s;
  for (;;) {
    /* The reader and the compiler cannot collect, so make room first. */
    scheme__gc_collect_if_due(gc);
    s = scheme_read(gc, vals[V_INPUT], map, &vals[V_FORM], read_error);
    if (s != SCHEME_OK || scheme_is_eof(vals[V_FORM]))
      break;
    scheme__gc_collect_if_due(gc);
    scheme_value result;
    s = scheme_vm_eval(instance->vm, vals[V_FORM], map, &result, syntax_error);
    vals[V_FORM] =
        s == SCHEME_ERROR_SYNTAX ? syntax_error->form : scheme_false();
    vals[V_FILE] =
        s == SCHEME_ERROR_SYNTAX ? syntax_error->file : scheme_false();
    if (s != SCHEME_OK)
      break;
    vals[V_RESULT] = result;
  }
  scheme_source_map_free(map);
  return s;
}

/* Writes the report of an evaluation to the string port vals[V_REPORT]. */
static scheme_status report(scheme_instance *instance, scheme_status s,
                            scheme_value *vals,
                            const scheme_read_error *read_error,
                            scheme_syntax_error *syntax_error) {
  scheme_gc *gc = instance->gc;
  scheme_value port = vals[V_REPORT];
  switch (s) {
  case SCHEME_OK:
    return scheme__report_result(gc, port, vals[V_RESULT]);
  case SCHEME_ERROR_READ: {
    scheme_status r = scheme__report_position(gc, port, read_error->position);
    return r == SCHEME_OK ? scheme__report_text(
                                gc, port, scheme_read_error_message(read_error))
                          : r;
  }
  case SCHEME_ERROR_SYNTAX:
    syntax_error->form = vals[V_FORM];
    syntax_error->file = vals[V_FILE];
    return scheme__report_syntax_error(gc, port, syntax_error, NULL);
  case SCHEME_ERROR_UNCAUGHT: {
    scheme_status r =
        scheme__report_raised(gc, port, scheme_vm_raised(instance->vm), NULL);
    return r == SCHEME_OK ? scheme__report_trace(
                                gc, port, scheme_vm_trace(instance->vm), NULL)
                          : r;
  }
  case SCHEME_ERROR_STEP_LIMIT:
  case SCHEME_ERROR_TIMEOUT:
  case SCHEME_ERROR_INTERRUPTED: {
    scheme_status r = scheme__report_text(gc, port, ending_text(s));
    return r == SCHEME_OK ? scheme__report_trace(
                                gc, port, scheme_vm_trace(instance->vm), NULL)
                          : r;
  }
  default:
    return scheme__report_text(gc, port, ending_text(s));
  }
}

/* The bits an exact integer may take, as scheme_config tells. */
static size_t number_bits(const scheme_config *config) {
  enum { SAFE_BITS = 65536, MIN_BITS = 4096 };
  size_t bits = config->number_bits;
  if (bits == 0)
    bits = config->memory_limit != 0 || config->step_limit != 0 ||
                   config->time_limit > 0 || config->stack_limit != 0 ||
                   config->output_limit != 0
               ? SAFE_BITS
               : SIZE_MAX;
  /* Conversions of flonums need room beyond their 1100 bits of range. */
  return bits < MIN_BITS ? MIN_BITS : bits;
}

/*
 * Makes the instance's ports current again, renewing those the program
 * closed, since a program may have set others and failed before restoring.
 */
static void reset_ports(scheme_instance *instance) {
  scheme_gc *gc = instance->gc;
  for (size_t k = 0; k < 3; k++) {
    scheme_value *port = &instance->ports[k];
    bool open = k == 0 ? scheme_is_input_port_open(*port)
                       : scheme_is_output_port_open(*port);
    /* A port that cannot be renewed stays closed, which output reports. */
    if (!open && k == 0)
      scheme_make_port(gc, &SOURCE_OPS, instance, SCHEME_PORT_INPUT, port);
    else if (!open)
      scheme_make_port(gc, &SINK_OPS, &instance->sinks[k - 1],
                       SCHEME_PORT_OUTPUT, port);
  }
  scheme__vm_set(instance->vm, SCHEME__VM_INPUT, instance->ports[0]);
  scheme__vm_set(instance->vm, SCHEME__VM_OUTPUT, instance->ports[1]);
  scheme__vm_set(instance->vm, SCHEME__VM_ERROR, instance->ports[2]);
}

scheme_result scheme_instance_eval(scheme_instance *instance, const char *text,
                                   size_t len, char **text_out) {
  if (text_out != NULL)
    *text_out = NULL;
  if (instance->evaluating) {
    if (text_out != NULL)
      *text_out = copy_text("evaluation already running");
    return SCHEME_RESULT_ERROR;
  }
  instance->evaluating = true;
  instance->written = 0;
  scheme_gc *gc = instance->gc;
  scheme__budget *budget = scheme__gc_budget(gc);
  const scheme_config *config = &instance->config;
  scheme__budget_set_fuel(budget, config->step_limit != 0 ? config->step_limit
                                                          : SIZE_MAX);
  scheme__budget_stop(budget, SCHEME_OK);
  /* Beyond a billion seconds, a time limit makes no difference. */
  double limit = config->time_limit;
  if (limit > 0 && limit < 1e9) {
    struct timespec deadline = {0, 0};
    /* Without a clock, the deadline is past at once. */
    if (timespec_get(&deadline, TIME_UTC) == TIME_UTC) {
      double seconds = floor(limit);
      deadline.tv_sec += (time_t)seconds;
      deadline.tv_nsec += (long)((limit - seconds) * 1e9);
      if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
      }
    }
    scheme__budget_set_deadline(budget, &deadline);
  }
  reset_ports(instance);
  size_t old_bits = bigint_set_max_bits(number_bits(config));

  /* The source, the last result, a faulty form, its file and the report. */
  scheme_value vals[V_COUNT] = {scheme_false(), scheme_unspecified(),
                                scheme_false(), scheme_false(), scheme_false()};
  scheme__gc_root root = {vals, V_COUNT, NULL};
  scheme__gc_push_root(gc, &root);
  scheme_read_error read_error;
  scheme_syntax_error syntax_error;
  scheme_status s =
      scheme_open_input_utf8(gc, (const uint8_t *)text, len, &vals[V_INPUT]);
  if (s == SCHEME_OK)
    s = eval_all(instance, vals, &read_error, &syntax_error);
  for (size_t k = 1; k < 3; k++) {
    scheme_status flushed = scheme_flush_output_port(gc, instance->ports[k]);
    /* The program may have closed the port, which is renewed next time. */
    if (s == SCHEME_OK && flushed != SCHEME_ERROR_CLOSED_PORT)
      s = flushed;
  }
  /* Output beyond the limit may have failed only at the flush. */
  if (budget->stop == SCHEME_ERROR_OUTPUT_LIMIT)
    s = SCHEME_ERROR_OUTPUT_LIMIT;
  scheme__budget_stop(budget, SCHEME_OK);
  /* The report takes no steps, but may need memory and numbers. */
  scheme__budget_set_fuel(budget, SIZE_MAX);
  scheme__budget_set_deadline(budget, NULL);
  bigint_set_max_bits(SIZE_MAX);
  if (text_out != NULL) {
    if (scheme_open_output_string(gc, &vals[V_REPORT]) == SCHEME_OK &&
        report(instance, s, vals, &read_error, &syntax_error) == SCHEME_OK)
      *text_out = collected(gc, vals[V_REPORT]);
    /* Without its report, the evaluation ran out of memory after all. */
    if (*text_out == NULL) {
      s = SCHEME_ERROR_OUT_OF_MEMORY;
      *text_out = copy_text(ending_text(s));
    }
  }
  scheme__gc_pop_root(gc, &root);
  bigint_set_max_bits(old_bits);
  instance->evaluating = false;
  return result_of(s);
}

scheme_result scheme_instance_add_module(scheme_instance *instance,
                                         const struct scheme_module *module,
                                         char **text_out) {
  if (text_out != NULL)
    *text_out = NULL;
  if (instance->evaluating) {
    if (text_out != NULL)
      *text_out = copy_text("evaluation already running");
    return SCHEME_RESULT_ERROR;
  }
  if (instance->modules == NULL) {
    instance->modules = scheme__modules_new(instance->vm);
    if (instance->modules == NULL) {
      if (text_out != NULL)
        *text_out = copy_text(ending_text(SCHEME_ERROR_OUT_OF_MEMORY));
      return SCHEME_RESULT_OUT_OF_MEMORY;
    }
  }
  instance->evaluating = true;
  instance->written = 0;
  scheme_gc *gc = instance->gc;
  scheme__budget *budget = scheme__gc_budget(gc);
  scheme__budget_set_fuel(budget, SIZE_MAX);
  scheme__budget_set_deadline(budget, NULL);
  scheme__budget_stop(budget, SCHEME_OK);
  reset_ports(instance);
  size_t old_bits = bigint_set_max_bits(number_bits(&instance->config));
  char *message;
  scheme_status s = scheme__modules_add(instance->modules, module, &message);
  for (size_t k = 1; k < 3; k++) {
    scheme_status flushed = scheme_flush_output_port(gc, instance->ports[k]);
    if (s == SCHEME_OK && flushed != SCHEME_ERROR_CLOSED_PORT)
      s = flushed;
  }
  if (budget->stop == SCHEME_ERROR_OUTPUT_LIMIT)
    s = SCHEME_ERROR_OUTPUT_LIMIT;
  scheme__budget_stop(budget, SCHEME_OK);
  bigint_set_max_bits(old_bits);
  instance->evaluating = false;
  if (s == SCHEME_ERROR_UNCAUGHT) {
    scheme_result r =
        message != NULL ? SCHEME_RESULT_ERROR : SCHEME_RESULT_OUT_OF_MEMORY;
    if (message == NULL)
      message = copy_text(ending_text(SCHEME_ERROR_OUT_OF_MEMORY));
    if (text_out != NULL)
      *text_out = message;
    else
      free(message);
    return r;
  }
  free(message);
  if (s != SCHEME_OK && text_out != NULL)
    *text_out = copy_text(ending_text(s));
  return result_of(s);
}

static scheme_status call_host(scheme_vm *vm, scheme_value *args, size_t argc,
                               scheme_value *result) {
  const host *h = scheme__vm_primitive_data(vm);
  scheme_call call = {vm, args, argc, result, NULL, 0, 0, false, ""};
  bool ok = h->procedure(&call, h->data);
  for (size_t k = 0; k < call.string_count; k++)
    free(call.strings[k]);
  free(call.strings);
  scheme__gc_release(scheme__vm_gc(vm), NULL, call.string_bytes);
  /* Exhausted memory ends the evaluation, whatever the host made of it. */
  if (call.out_of_memory)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  if (ok)
    return SCHEME_OK;
  return scheme__vm_fail(vm, SCHEME_ERROR_OUT_OF_RANGE, "%s",
                         call.message[0] != '\0' ? call.message
                                                 : "host procedure failed");
}

bool scheme_instance_define(scheme_instance *instance, const char *name,
                            size_t min_args, size_t max_args,
                            scheme_host_procedure *procedure, void *data) {
  size_t len = strlen(name);
  if (min_args > max_args || !unicode_is_valid_utf8((const uint8_t *)name, len))
    return false;
  host *h = malloc(sizeof(*h) + len + 1);
  if (h == NULL)
    return false;
  memcpy(h->name, name, len + 1);
  h->procedure = procedure;
  h->data = data;
  scheme_gc *gc = instance->gc;
  scheme_value prim, symbol = scheme_false();
  if (!scheme_make_primitive(gc, call_host, h->name, min_args, max_args,
                             &prim)) {
    free(h);
    return false;
  }
  scheme__primitive_of(prim)->data = h;
  SCHEME_GC_PROTECT(gc, prim);
  bool ok = scheme_intern_utf8(gc, (const uint8_t *)name, len, &symbol) &&
            scheme_environment_define(gc, scheme_vm_environment(instance->vm),
                                      symbol, prim);
  SCHEME_GC_UNPROTECT(gc, prim);
  /* The primitive may live on, so the name stays until the instance goes. */
  h->next = instance->hosts;
  instance->hosts = h;
  return ok;
}

size_t scheme_call_arg_count(const scheme_call *call) { return call->argc; }

scheme_kind scheme_call_arg_kind(const scheme_call *call, size_t k) {
  if (k >= call->argc)
    return SCHEME_KIND_OTHER;
  scheme_value v = call->args[k];
  if (scheme_is_boolean(v))
    return SCHEME_KIND_BOOLEAN;
  if (scheme_is_exact_integer(v))
    return SCHEME_KIND_INTEGER;
  if (scheme_is_real(v))
    return SCHEME_KIND_REAL;
  if (scheme_is_string(v))
    return SCHEME_KIND_STRING;
  return SCHEME_KIND_OTHER;
}

bool scheme_call_arg_boolean(const scheme_call *call, size_t k, bool *out) {
  if (scheme_call_arg_kind(call, k) != SCHEME_KIND_BOOLEAN)
    return false;
  *out = !scheme_is_false(call->args[k]);
  return true;
}

bool scheme_call_arg_integer(const scheme_call *call, size_t k, int64_t *out) {
  if (scheme_call_arg_kind(call, k) != SCHEME_KIND_INTEGER)
    return false;
  scheme_value v = call->args[k];
  if (scheme_is_fixnum(v)) {
    *out = scheme_fixnum_value(v);
    return true;
  }
  if (!bigint_is_int(scheme_bignum_value(v)))
    return false;
  *out = bigint_get_int(scheme_bignum_value(v));
  return true;
}

bool scheme_call_arg_real(const scheme_call *call, size_t k, double *out) {
  if (k >= call->argc || !scheme_is_real(call->args[k]))
    return false;
  return scheme_real_to_double(call->args[k], out);
}

const char *scheme_call_arg_string(scheme_call *call, size_t k, size_t *len) {
  if (scheme_call_arg_kind(call, k) != SCHEME_KIND_STRING)
    return NULL;
  scheme_value v = call->args[k];
  size_t n = scheme_string_utf8_length(v);
  /* The text counts toward the heap while it lives. */
  call->out_of_memory = true;
  if (!scheme__gc_charge(scheme__vm_gc(call->vm), n + 1))
    return NULL;
  call->string_bytes += n + 1;
  char **strings =
      realloc(call->strings, (call->string_count + 1) * sizeof(*strings));
  if (strings == NULL)
    return NULL;
  call->strings = strings;
  char *text = malloc(n + 1);
  if (text == NULL)
    return NULL;
  call->out_of_memory = false;
  /* Taken again, since charging may have collected. */
  scheme_string_to_utf8(call->args[k], (uint8_t *)text);
  text[n] = '\0';
  call->strings[call->string_count++] = text;
  if (len != NULL)
    *len = n;
  return text;
}

void scheme_call_return_boolean(scheme_call *call, bool value) {
  *call->result = scheme_make_boolean(value);
}

/* Notes whether memory ran out, which ends the evaluation. */
static bool allocated(scheme_call *call, bool ok) {
  if (!ok)
    call->out_of_memory = true;
  return ok;
}

bool scheme_call_return_integer(scheme_call *call, int64_t value) {
  return allocated(
      call, scheme_make_integer(scheme__vm_gc(call->vm), value, call->result));
}

bool scheme_call_return_real(scheme_call *call, double value) {
  return allocated(
      call, scheme_make_flonum(scheme__vm_gc(call->vm), value, call->result));
}

bool scheme_call_return_string(scheme_call *call, const char *text,
                               size_t len) {
  if (!unicode_is_valid_utf8((const uint8_t *)text, len))
    return false;
  return allocated(call, scheme_make_string_utf8(scheme__vm_gc(call->vm),
                                                 (const uint8_t *)text, len,
                                                 call->result));
}

void scheme_call_fail(scheme_call *call, const char *message) {
  snprintf(call->message, sizeof(call->message), "%s", message);
}
