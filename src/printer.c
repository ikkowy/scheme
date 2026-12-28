#include "printer.h"

#include "bytevector.h"
#include "foreign.h"
#include "idmap.h"
#include "number_text.h"
#include "port.h"
#include "procedure.h"
#include "record.h"
#include "str.h"
#include "symbol.h"
#include "syntax.h"
#include "vector.h"

#include <stdlib.h>
#include <string.h>

/* Output collected in small pieces and passed on to the port in chunks. */
typedef struct {
  scheme_gc *gc;
  scheme_value port;
  uint8_t buf[512];
  size_t len;
  scheme_status status;
  /* Walks the way of writing without writing, counting what it would. */
  bool measuring;
  /* Whether the walk takes atoms too, to size a port held in memory. */
  bool sizing;
  size_t measured;
} output;

static void flush_output(output *o) {
  if (o->status == SCHEME_OK && o->len > 0)
    o->status = scheme_write_utf8(o->gc, o->port, o->buf, o->len);
  o->len = 0;
}

/* Each piece is complete UTF-8, so the buffer never splits a character. */
static void emit(output *o, const char *s, size_t n) {
  if (o->measuring) {
    o->measured += n;
    return;
  }
  if (o->status != SCHEME_OK)
    return;
  if (n > sizeof(o->buf) - o->len)
    flush_output(o);
  if (n > sizeof(o->buf)) {
    if (o->status == SCHEME_OK)
      o->status = scheme_write_utf8(o->gc, o->port, (const uint8_t *)s, n);
    return;
  }
  memcpy(o->buf + o->len, s, n);
  o->len += n;
}

static void emit_string(output *o, const char *s) { emit(o, s, strlen(s)); }

static void emit_codepoint(output *o, unicode_codepoint cp) {
  char buf[4];
  int n = unicode_encode_utf8(cp, (uint8_t *)buf);
  emit(o, buf, (size_t)n);
}

static void emit_hex_escape(output *o, unicode_codepoint cp) {
  char buf[16];
  snprintf(buf, sizeof(buf), "\\x%x;", (unsigned)cp);
  emit_string(o, buf);
}

/* Characters that are written as escapes or by name. */
static bool is_control(unicode_codepoint cp) {
  return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F);
}

static void write_number(output *o, scheme_value z) {
  char *text;
  size_t len;
  if (o->status != SCHEME_OK)
    return;
  o->status = scheme_number_to_ascii(o->gc, z, 10, &text, &len);
  if (o->status == SCHEME_OK) {
    emit(o, text, len);
    free(text);
  }
}

static void write_string(output *o, scheme_value s, bool display) {
  size_t n = scheme_string_length(s);
  if (!display)
    emit_string(o, "\"");
  for (size_t i = 0; i < n; i++) {
    unicode_codepoint cp = scheme_string_ref(s, i);
    const char *escape = NULL;
    if (!display) {
      switch (cp) {
      case '"':
        escape = "\\\"";
        break;
      case '\\':
        escape = "\\\\";
        break;
      case '\n':
        escape = "\\n";
        break;
      case '\t':
        escape = "\\t";
        break;
      case '\r':
        escape = "\\r";
        break;
      case 0x07:
        escape = "\\a";
        break;
      case 0x08:
        escape = "\\b";
        break;
      default:
        break;
      }
    }
    if (escape != NULL)
      emit_string(o, escape);
    else if (!display && is_control(cp))
      emit_hex_escape(o, cp);
    else
      emit_codepoint(o, cp);
  }
  if (!display)
    emit_string(o, "\"");
}

static void write_char(output *o, unicode_codepoint cp, bool display) {
  static const struct {
    unicode_codepoint cp;
    const char *name;
  } names[] = {
      {0x00, "null"},   {0x07, "alarm"},   {0x08, "backspace"},
      {0x09, "tab"},    {0x0A, "newline"}, {0x0D, "return"},
      {0x1B, "escape"}, {0x20, "space"},   {0x7F, "delete"},
  };
  if (display) {
    emit_codepoint(o, cp);
    return;
  }
  emit_string(o, "#\\");
  for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
    if (names[i].cp == cp) {
      emit_string(o, names[i].name);
      return;
    }
  }
  if (is_control(cp)) {
    char buf[16];
    snprintf(buf, sizeof(buf), "x%x", (unsigned)cp);
    emit_string(o, buf);
  } else {
    emit_codepoint(o, cp);
  }
}

static void write_symbol(output *o, scheme_value symbol, bool display) {
  size_t len;
  const uint8_t *name = scheme_symbol_name_utf8(symbol, &len);
  if (display || scheme_lexer_is_identifier_utf8(name, len)) {
    emit(o, (const char *)name, len);
    return;
  }
  emit_string(o, "|");
  size_t i = 0;
  while (i < len) {
    unicode_codepoint cp;
    int n = unicode_decode_utf8(name + i, len - i, &cp);
    assert(n > 0);
    i += (size_t)n;
    if (cp == '|')
      emit_string(o, "\\|");
    else if (cp == '\\')
      emit_string(o, "\\\\");
    else if (is_control(cp))
      emit_hex_escape(o, cp);
    else
      emit_codepoint(o, cp);
  }
  emit_string(o, "|");
}

static void write_bytevector(output *o, scheme_value bv) {
  size_t n = scheme_bytevector_length(bv);
  emit_string(o, "#u8(");
  for (size_t i = 0; i < n; i++) {
    char buf[8];
    snprintf(buf, sizeof(buf), i == 0 ? "%u" : " %u",
             (unsigned)scheme_bytevector_u8_ref(bv, i));
    emit_string(o, buf);
  }
  emit_string(o, ")");
}

static void write_atom(output *o, scheme_value v, bool display) {
  switch (scheme_type_of(v)) {
  case SCHEME_TYPE_FIXNUM:
  case SCHEME_TYPE_BIGNUM:
  case SCHEME_TYPE_RATNUM:
  case SCHEME_TYPE_FLONUM:
  case SCHEME_TYPE_COMPNUM:
    write_number(o, v);
    break;
  case SCHEME_TYPE_CHAR:
    write_char(o, scheme_char_value(v), display);
    break;
  case SCHEME_TYPE_BOOLEAN:
    emit_string(o, scheme_is_false(v) ? "#f" : "#t");
    break;
  case SCHEME_TYPE_EMPTY_LIST:
    emit_string(o, "()");
    break;
  case SCHEME_TYPE_EOF:
    emit_string(o, "#<eof>");
    break;
  case SCHEME_TYPE_UNSPECIFIED:
    emit_string(o, "#<unspecified>");
    break;
  case SCHEME_TYPE_STRING:
    write_string(o, v, display);
    break;
  case SCHEME_TYPE_SYMBOL:
    write_symbol(o, v, display);
    break;
  case SCHEME_TYPE_BYTEVECTOR:
    write_bytevector(o, v);
    break;
  case SCHEME_TYPE_PORT:
    emit_string(o, "#<port>");
    break;
  case SCHEME_TYPE_CLOSURE:
  case SCHEME_TYPE_PRIMITIVE: {
    size_t len;
    const char *name = scheme__procedure_name(v, &len);
    emit_string(o, "#<procedure");
    if (name != NULL) {
      emit_string(o, " ");
      emit(o, name, len);
    }
    emit_string(o, ">");
    break;
  }
  case SCHEME_TYPE_CONTINUATION:
    emit_string(o, "#<continuation>");
    break;
  case SCHEME_TYPE_VALUES:
    emit_string(o, "#<values>");
    break;
  case SCHEME_TYPE_ERROR_OBJECT:
    emit_string(o, "#<error-object>");
    break;
  case SCHEME_TYPE_ENVIRONMENT:
    emit_string(o, "#<environment>");
    break;
  case SCHEME_TYPE_UNASSIGNED:
    emit_string(o, "#<unassigned>");
    break;
  case SCHEME_TYPE_CODE:
    emit_string(o, "#<code>");
    break;
  case SCHEME_TYPE_BOX:
    emit_string(o, "#<box>");
    break;
  case SCHEME_TYPE_CELL:
    emit_string(o, "#<cell>");
    break;
  case SCHEME_TYPE_RECORD_TYPE:
    emit_string(o, "#<record-type>");
    break;
  case SCHEME_TYPE_RECORD: {
    scheme_value type = scheme__record_of(v)->type;
    size_t len;
    const uint8_t *name =
        scheme_symbol_name_utf8(scheme__record_type_of(type)->name, &len);
    /* A type named <point> makes records written as #<point>. */
    if (len > 2 && name[0] == '<' && name[len - 1] == '>') {
      name++;
      len -= 2;
    }
    emit_string(o, "#<");
    emit(o, (const char *)name, len);
    emit_string(o, ">");
    break;
  }
  case SCHEME_TYPE_FOREIGN: {
    const char *name = scheme__foreign_of(v)->type->name;
    emit_string(o, "#<");
    emit(o, name, strlen(name));
    emit_string(o, ">");
    break;
  }
  case SCHEME_TYPE_IDENTIFIER: {
    size_t len;
    const uint8_t *name =
        scheme_symbol_name_utf8(scheme__identifier_symbol(v), &len);
    emit_string(o, "#<identifier ");
    emit(o, (const char *)name, len);
    emit_string(o, ">");
    break;
  }
  case SCHEME_TYPE_MACRO:
    emit_string(o, "#<macro>");
    break;
  case SCHEME_TYPE_PAIR:
  case SCHEME_TYPE_VECTOR:
    assert(!"compound data are written by write_datum");
    break;
  }
}

static bool is_compound(scheme_value v) {
  return scheme_is_pair(v) ||
         (scheme_is_vector(v) && scheme_vector_length(v) > 0);
}

/* The i-th child of a pair or vector, if there is one. */
static bool child(scheme_value v, size_t i, scheme_value *out) {
  if (scheme_is_pair(v)) {
    if (i > 1)
      return false;
    *out = i == 0 ? scheme_car(v) : scheme_cdr(v);
    return true;
  }
  if (i >= scheme_vector_length(v))
    return false;
  *out = scheme_vector_ref(v, i);
  return true;
}

typedef struct {
  scheme_value value;
  size_t next;
} visit;

enum { IN_PROGRESS = 1, DONE = 2 };

/*
 * Finds the pairs and vectors that need labels: those reached again while
 * they are being traversed, which close cycles, or with shared set, all
 * that are reached more than once. Each gets the value zero in labels.
 */
static scheme_status find_labels(scheme_gc *gc, scheme_value datum, bool shared,
                                 idmap *labels) {
  if (!is_compound(datum))
    return SCHEME_OK;
  idmap *marks = idmap_new_counted(scheme__gc_counter(gc));
  /* The printer puts off collections, so nothing moves. */
  visit *stack = scheme__gc_temp_try_realloc(gc, NULL, 64 * sizeof(*stack));
  size_t depth = 0, cap = 64;
  bool ok =
      marks != NULL && stack != NULL && idmap_put(marks, datum, IN_PROGRESS);
  if (ok)
    stack[depth++] = (visit){datum, 0};
  while (ok && depth > 0) {
    visit *top = &stack[depth - 1];
    scheme_value c;
    if (!child(top->value, top->next++, &c)) {
      ok = idmap_put(marks, top->value, DONE);
      depth--;
      continue;
    }
    if (!is_compound(c))
      continue;
    uintptr_t mark;
    if (idmap_get(marks, c, &mark)) {
      if (shared || mark == IN_PROGRESS)
        ok = idmap_put(labels, c, 0);
      continue;
    }
    if (depth == cap) {
      visit *bigger =
          cap <= SIZE_MAX / 2 / sizeof(*stack)
              ? scheme__gc_temp_try_realloc(gc, stack, cap * 2 * sizeof(*stack))
              : NULL;
      if (bigger == NULL) {
        ok = false;
        break;
      }
      stack = bigger;
      cap *= 2;
    }
    ok = idmap_put(marks, c, IN_PROGRESS);
    stack[depth++] = (visit){c, 0};
  }
  scheme__gc_temp_free(stack);
  idmap_free(marks);
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

typedef enum { TASK_VALUE, TASK_REST, TASK_VECTOR, TASK_CLOSE } task_kind;

typedef struct {
  task_kind kind;
  scheme_value value;
  size_t index;
} task;

typedef struct {
  scheme_gc *gc;
  task *items;
  size_t depth;
  size_t cap;
} tasks;

static bool push_task(tasks *t, task_kind kind, scheme_value value,
                      size_t index) {
  if (t->depth == t->cap) {
    size_t n = t->cap != 0 ? t->cap * 2 : 64;
    task *items =
        n <= SIZE_MAX / sizeof(*items)
            ? scheme__gc_temp_try_realloc(t->gc, t->items, n * sizeof(*items))
            : NULL;
    if (items == NULL)
      return false;
    t->items = items;
    t->cap = n;
  }
  t->items[t->depth++] = (task){kind, value, index};
  return true;
}

static bool has_label(const idmap *labels, scheme_value v) {
  uintptr_t n;
  return labels != NULL && is_compound(v) && idmap_get(labels, v, &n);
}

/*
 * Writes the label of v if it has one. Returns true if v was written
 * before, so that only a reference was needed.
 */
static bool write_label(output *o, idmap *labels, scheme_value v,
                        size_t *count) {
  uintptr_t n;
  if (!has_label(labels, v))
    return false;
  idmap_get(labels, v, &n);
  char buf[32];
  if (n != 0) {
    snprintf(buf, sizeof(buf), "#%zu#", (size_t)(n - 1));
    emit_string(o, buf);
    return true;
  }
  snprintf(buf, sizeof(buf), "#%zu=", *count);
  emit_string(o, buf);
  if (!idmap_put(labels, v, ++*count))
    o->status = SCHEME_ERROR_OUT_OF_MEMORY;
  return false;
}

/* Writes datum with the stack in t, which it grows as it needs to. */
static void write_datum(output *o, scheme_value datum, idmap *labels,
                        bool display, tasks *t) {
  /* An atom alone needs no stack. */
  if (!is_compound(datum)) {
    if (scheme_is_vector(datum))
      emit_string(o, "#()");
    else if (!o->measuring || o->sizing)
      write_atom(o, datum, display);
    return;
  }
  size_t count = 0;
  t->depth = 0;
  if (!push_task(t, TASK_VALUE, datum, 0))
    o->status = SCHEME_ERROR_OUT_OF_MEMORY;
  while (o->status == SCHEME_OK && t->depth > 0) {
    task k = t->items[--t->depth];
    bool ok = true;
    switch (k.kind) {
    case TASK_VALUE:
      if (write_label(o, labels, k.value, &count))
        break;
      if (scheme_is_pair(k.value)) {
        emit_string(o, "(");
        ok = push_task(t, TASK_REST, scheme_cdr(k.value), 0) &&
             push_task(t, TASK_VALUE, scheme_car(k.value), 0);
      } else if (scheme_is_vector(k.value)) {
        if (scheme_vector_length(k.value) == 0) {
          emit_string(o, "#()");
        } else {
          emit_string(o, "#(");
          ok = push_task(t, TASK_VECTOR, k.value, 0);
        }
      } else if (!o->measuring || o->sizing) {
        write_atom(o, k.value, display);
      }
      break;
    case TASK_REST:
      if (scheme_is_empty_list(k.value)) {
        emit_string(o, ")");
      } else if (scheme_is_pair(k.value) && !has_label(labels, k.value)) {
        emit_string(o, " ");
        ok = push_task(t, TASK_REST, scheme_cdr(k.value), 0) &&
             push_task(t, TASK_VALUE, scheme_car(k.value), 0);
      } else {
        emit_string(o, " . ");
        ok = push_task(t, TASK_CLOSE, k.value, 0) &&
             push_task(t, TASK_VALUE, k.value, 0);
      }
      break;
    case TASK_VECTOR:
      if (k.index > 0)
        emit_string(o, " ");
      ok = (k.index + 1 < scheme_vector_length(k.value)
                ? push_task(t, TASK_VECTOR, k.value, k.index + 1)
                : push_task(t, TASK_CLOSE, k.value, 0)) &&
           push_task(t, TASK_VALUE, scheme_vector_ref(k.value, k.index), 0);
      break;
    case TASK_CLOSE:
      emit_string(o, ")");
      break;
    }
    if (!ok)
      o->status = SCHEME_ERROR_OUT_OF_MEMORY;
  }
}

/*
 * Finds the labels, grows the stack as far as writing will take it and
 * makes room in a port held in memory for all that is written, so that
 * writing allocates no more than its atoms need.
 */
static scheme_status prepare(output *o, scheme_value datum,
                             scheme_write_style style, idmap **labels,
                             tasks *t) {
  *labels = idmap_new_counted(scheme__gc_counter(o->gc));
  if (*labels == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme_status s =
      find_labels(o->gc, datum, style == SCHEME_WRITE_SHARED, *labels);
  if (s != SCHEME_OK)
    return s;
  o->measuring = true;
  o->measured = 0;
  write_datum(o, datum, *labels, style == SCHEME_DISPLAY, t);
  o->measuring = false;
  s = o->status;
  o->status = SCHEME_OK;
  if (s == SCHEME_OK && !scheme__port_try_reserve(o->gc, o->port, o->measured))
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  /* Back to labels not written yet, which changes no entry. */
  size_t index = 0;
  uintptr_t key, value;
  while (idmap_next(*labels, &index, &key, &value))
    idmap_put(*labels, key, 0);
  return s;
}

scheme_status scheme_write(scheme_gc *gc, scheme_value datum, scheme_value port,
                           scheme_write_style style) {
  if (!scheme_is_textual_port(port) || !scheme_is_output_port(port))
    return SCHEME_ERROR_WRONG_TYPE;
  if (!scheme_is_output_port_open(port))
    return SCHEME_ERROR_CLOSED_PORT;

  scheme_value args[2] = {datum, port};
  SCHEME_GC_PROTECT_ARRAY(gc, args);
  /* The datum is walked with pointers into it. */
  scheme__gc_inhibit(gc);
  output o = {.gc = gc,
              .port = port,
              .len = 0,
              .status = SCHEME_OK,
              .sizing = scheme__port_in_memory(port)};
  tasks t = {gc, NULL, 0, 0};
  idmap *labels = NULL;
  /*
   * Nothing is written before all is prepared, so a collection may still
   * make room for a second try, which moves the datum.
   */
  o.status = prepare(&o, args[0], style, &labels, &t);
  if (o.status == SCHEME_ERROR_OUT_OF_MEMORY) {
    idmap_free(labels);
    scheme__gc_temp_free(t.items);
    t = (tasks){gc, NULL, 0, 0};
    o.status = SCHEME_OK;
    scheme__gc_allow(gc);
    scheme_gc_collect(gc);
    scheme__gc_inhibit(gc);
    o.status = prepare(&o, args[0], style, &labels, &t);
  }
  if (o.status == SCHEME_OK)
    write_datum(&o, args[0], labels, style == SCHEME_DISPLAY, &t);
  flush_output(&o);
  scheme__gc_temp_free(t.items);
  idmap_free(labels);
  scheme__gc_allow(gc);
  SCHEME_GC_UNPROTECT(gc, args);
  return o.status;
}
