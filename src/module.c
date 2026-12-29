#include "module.h"

#include "bigint.h"
#include "builtins.h"
#include "bytevector.h"
#include "environment.h"
#include "error_object.h"
#include "number_text.h"
#include "port.h"
#include "reader.h"
#include "report.h"
#include "str.h"
#include "symbol.h"
#include "unicode.h"
#include "vector.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  /* Handles kept allocated once no call runs. */
  RETAINED_HANDLES = 256,
  /* Parts of a value that hash_equal() looks at. */
  HASH_PARTS = 32,
  /* The slots of a library record, as the compiler knows them. */
  LIB_NAME = 0,
  LIB_ENV,
  LIB_EXPORTS,
  LIB_LOADED,
  LIB_SIZE
};

/* What a native procedure asked for when it returns. */
typedef enum {
  REQUEST_NONE,
  REQUEST_GIVE,     /* return a */
  REQUEST_RAISE,    /* raise a */
  REQUEST_FAIL,     /* raise an error of the text, irritants b and kind a */
  REQUEST_ARGUMENT, /* fail for an argument */
  REQUEST_CALL      /* call a with the list b */
} request_kind;

typedef struct module_rec module_rec;

/*
 * A native procedure, shared by the procedures made of the same function,
 * data and name, or a function that resumes one.
 */
typedef struct entry {
  struct entry *next;
  module_rec *module;
  scheme_native_fn *fn;
  void *data;
  const char *name;
  size_t resume; /* the kept primitive that resumes with it, or SIZE_MAX */
} entry;

struct module_rec {
  module_rec *next;
  scheme__modules *system;
  const scheme_module *module;
  /* Indices of kept values. */
  size_t env;     /* the environment of its Scheme code */
  size_t state;   /* unassigned until set */
  size_t library; /* the record of (native) */
};

struct scheme__modules {
  scheme_vm *vm;
  scheme_gc *gc;
  scheme__gc_root handles; /* of the calls running, innermost last */
  size_t handle_cap;
  scheme__gc_root kept; /* values kept while the machine exists */
  size_t kept_cap;
  size_t call_native; /* the kept procedure that call() calls */
  module_rec *modules;
  entry *entries;
};

/* A buffer handed out until the call ends, followed by its bytes. */
typedef struct text_node {
  struct text_node *next;
} text_node;

struct scheme_context {
  scheme__modules *m;
  module_rec *module;
  const entry *entry;  /* the running native procedure; NULL in init */
  size_t base;         /* the index of handle 1 */
  scheme_status stop;  /* why the evaluation must end, or SCHEME_OK */
  scheme_status error; /* a limit that programs may handle, or SCHEME_OK */
  char mistake[200];   /* the first mistake, or empty */
  request_kind request;
  scheme_handle a, b;
  size_t argument;
  const char *text; /* the message of REQUEST_FAIL */
  size_t text_len;
  const char *failure; /* why evaluate() failed, or NULL */
  text_node *texts;
};

static void mistake(scheme_context *cx, const char *fn, const char *what) {
  if (cx->mistake[0] == '\0')
    snprintf(cx->mistake, sizeof(cx->mistake), "%s: %s", fn, what);
}

static void out_of_memory(scheme_context *cx) {
  if (cx->stop == SCHEME_OK)
    cx->stop = SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Notes a failure of the core: one that ends the evaluation, or a limit. */
static void failed(scheme_context *cx, scheme_status s) {
  if (!scheme__is_fatal(s)) {
    if (cx->error == SCHEME_OK)
      cx->error = s;
  } else if (cx->stop == SCHEME_OK) {
    cx->stop = s;
  }
}

static bool is_utf8(const char *text, size_t len) {
  return text != NULL && unicode_is_valid_utf8((const uint8_t *)text, len);
}

/* Grows an array of roots to hold need values; may collect. */
static bool grow(scheme_gc *gc, scheme__gc_root *root, size_t *cap,
                 size_t need) {
  if (need <= *cap)
    return true;
  size_t c = *cap > 0 ? *cap : 16;
  while (c < need) {
    if (c > SIZE_MAX / 2 / sizeof(scheme_value))
      return false;
    c *= 2;
  }
  scheme_value *p = scheme__gc_temp_realloc(gc, root->values, c * sizeof(*p));
  if (p == NULL)
    return false;
  root->values = p;
  *cap = c;
  return true;
}

static bool keep(scheme__modules *m, scheme_value v, size_t *index) {
  SCHEME_GC_PROTECT(m->gc, v);
  bool ok = grow(m->gc, &m->kept, &m->kept_cap, m->kept.count + 1);
  SCHEME_GC_UNPROTECT(m->gc, v);
  if (!ok)
    return false;
  *index = m->kept.count;
  m->kept.values[m->kept.count++] = v;
  return true;
}

static scheme_value kept(const scheme__modules *m, size_t index) {
  return m->kept.values[index];
}

/* Handles. */

static scheme_value *at(scheme_context *cx, scheme_handle h) {
  return &cx->m->handles.values[cx->base + h - 1];
}

static bool get(scheme_context *cx, scheme_handle h, const char *fn,
                scheme_value *out) {
  if (h == 0 || h > cx->m->handles.count - cx->base) {
    mistake(cx, fn, "not a valid handle");
    return false;
  }
  *out = *at(cx, h);
  return true;
}

/* A new handle to v, or 0; may collect, so v must not be an object. */
static scheme_handle new_handle(scheme_context *cx, const char *fn,
                                scheme_value v) {
  scheme__modules *m = cx->m;
  size_t n = m->handles.count - cx->base;
  if (n >= UINT32_MAX) {
    mistake(cx, fn, "too many handles");
    return 0;
  }
  if (!grow(m->gc, &m->handles, &m->handle_cap, m->handles.count + 1)) {
    out_of_memory(cx);
    return 0;
  }
  m->handles.values[m->handles.count++] = v;
  return (scheme_handle)(n + 1);
}

/* The handle h made last, if ok; otherwise drops it for lack of memory. */
static scheme_handle made(scheme_context *cx, scheme_handle h, bool ok) {
  if (ok)
    return h;
  cx->m->handles.count--;
  out_of_memory(cx);
  return 0;
}

/* Drops the handle h made last, for a mistake. */
static scheme_handle drop(scheme_context *cx, scheme_handle h) {
  (void)h;
  cx->m->handles.count--;
  return 0;
}

/* A handle to a value that is rooted elsewhere, such as a kept one. */
static scheme_handle handle_of_kept(scheme_context *cx, const char *fn,
                                    size_t index) {
  scheme_handle h = new_handle(cx, fn, scheme_false());
  if (h != 0)
    *at(cx, h) = kept(cx->m, index);
  return h;
}

static char *new_text(scheme_context *cx, size_t size) {
  text_node *n = size <= SIZE_MAX - sizeof(*n)
                     ? scheme__gc_temp_malloc(cx->m->gc, sizeof(*n) + size)
                     : NULL;
  if (n == NULL) {
    out_of_memory(cx);
    return NULL;
  }
  n->next = cx->texts;
  cx->texts = n;
  return (char *)(n + 1);
}

static void begin(scheme_context *cx, scheme__modules *m, module_rec *module,
                  const entry *e) {
  memset(cx, 0, sizeof(*cx));
  cx->m = m;
  cx->module = module;
  cx->entry = e;
  cx->base = m->handles.count;
  cx->stop = SCHEME_OK;
  cx->error = SCHEME_OK;
  cx->request = REQUEST_NONE;
}

static void end(scheme_context *cx) {
  while (cx->texts != NULL) {
    text_node *n = cx->texts;
    cx->texts = n->next;
    scheme__gc_temp_free(n);
  }
  scheme__modules *m = cx->m;
  m->handles.count = cx->base;
  if (cx->base == 0 && m->handle_cap > RETAINED_HANDLES) {
    scheme_value *p = scheme__gc_temp_try_realloc(
        m->gc, m->handles.values, RETAINED_HANDLES * sizeof(*p));
    if (p != NULL) {
      m->handles.values = p;
      m->handle_cap = RETAINED_HANDLES;
    }
  }
}

static bool in_native(scheme_context *cx, const char *fn) {
  if (cx->entry == NULL)
    mistake(cx, fn, "only for native procedures");
  return cx->entry != NULL;
}

static bool in_init(scheme_context *cx, const char *fn) {
  if (cx->entry != NULL)
    mistake(cx, fn, "only for init");
  return cx->entry == NULL;
}

static size_t api_mark(scheme_context *cx) {
  return cx->m->handles.count - cx->base;
}

static void api_release(scheme_context *cx, size_t mark) {
  if (mark > cx->m->handles.count - cx->base)
    mistake(cx, "release", "not a mark of this call");
  else
    cx->m->handles.count = cx->base + mark;
}

static void api_assign(scheme_context *cx, scheme_handle h, scheme_handle v) {
  scheme_value x;
  if (get(cx, h, "assign", &x) && get(cx, v, "assign", &x))
    *at(cx, h) = x;
}

static scheme_handle api_copy(scheme_context *cx, scheme_handle h) {
  scheme_value v;
  scheme_handle c = new_handle(cx, "copy", scheme_false());
  if (c == 0 || !get(cx, h, "copy", &v))
    return c != 0 ? drop(cx, c) : 0;
  *at(cx, c) = v;
  return c;
}

/* A handle to a list of the values of count handles, or 0. */
static scheme_handle list_of(scheme_context *cx, const char *fn, size_t count,
                             const scheme_handle *hs) {
  if (count > 0 && hs == NULL) {
    mistake(cx, fn, "no handles");
    return 0;
  }
  scheme_handle l = new_handle(cx, fn, scheme_empty_list());
  if (l == 0)
    return 0;
  for (size_t k = count; k-- > 0;) {
    scheme_value v;
    if (!get(cx, hs[k], fn, &v))
      return drop(cx, l);
    if (!scheme_make_pair(cx->m->gc, v, *at(cx, l), at(cx, l)))
      return made(cx, l, false);
  }
  return l;
}

/* Results. */

static scheme_native_result api_give(scheme_context *cx, scheme_handle h) {
  scheme_value v;
  if (!in_native(cx, "give") || !get(cx, h, "give", &v))
    return SCHEME_NATIVE_STOP;
  cx->request = REQUEST_GIVE;
  cx->a = h;
  cx->b = 0;
  return SCHEME_NATIVE_RETURN;
}

static scheme_native_result api_give_values(scheme_context *cx, size_t count,
                                            const scheme_handle *values) {
  if (!in_native(cx, "give_values"))
    return SCHEME_NATIVE_STOP;
  if (count > 0 && values == NULL) {
    mistake(cx, "give_values", "no handles");
    return SCHEME_NATIVE_STOP;
  }
  if (count == 1)
    return api_give(cx, values[0]);
  scheme_handle h = new_handle(cx, "give_values", scheme_false());
  if (h == 0)
    return SCHEME_NATIVE_STOP;
  /* The values in a row of handles, which collections update in place. */
  size_t mark = api_mark(cx);
  for (size_t k = 0; k < count; k++) {
    scheme_value v;
    scheme_handle c = new_handle(cx, "give_values", scheme_false());
    if (c == 0 || !get(cx, values[k], "give_values", &v))
      return SCHEME_NATIVE_STOP;
    *at(cx, c) = v;
  }
  bool ok = scheme__make_values(cx->m->gc, at(cx, (scheme_handle)(mark + 1)),
                                count, at(cx, h));
  api_release(cx, mark);
  if (!ok) {
    out_of_memory(cx);
    return SCHEME_NATIVE_STOP;
  }
  cx->request = REQUEST_GIVE;
  cx->a = h;
  cx->b = 0;
  return SCHEME_NATIVE_RETURN;
}

static scheme_native_result api_raise(scheme_context *cx, scheme_handle obj) {
  scheme_value v;
  if (!in_native(cx, "raise") || !get(cx, obj, "raise", &v))
    return SCHEME_NATIVE_STOP;
  cx->request = REQUEST_RAISE;
  cx->a = obj;
  cx->b = 0;
  return SCHEME_NATIVE_RAISE;
}

static scheme_native_result fail_with(scheme_context *cx, const char *fn,
                                      scheme_handle kind, const char *message,
                                      size_t count,
                                      const scheme_handle *irritants) {
  scheme_value v;
  if (kind != 0 && !get(cx, kind, fn, &v))
    return SCHEME_NATIVE_STOP;
  size_t len = message != NULL ? strlen(message) : 0;
  if (!is_utf8(message, len)) {
    mistake(cx, fn, "message not UTF-8");
    return SCHEME_NATIVE_STOP;
  }
  scheme_handle list = list_of(cx, fn, count, irritants);
  char *text = list != 0 ? new_text(cx, len + 1) : NULL;
  if (text == NULL)
    return SCHEME_NATIVE_STOP;
  memcpy(text, message, len + 1);
  cx->request = REQUEST_FAIL;
  cx->a = kind;
  cx->b = list;
  cx->text = text;
  cx->text_len = len;
  return SCHEME_NATIVE_RAISE;
}

static scheme_native_result api_fail(scheme_context *cx, const char *message,
                                     size_t count,
                                     const scheme_handle *irritants) {
  return fail_with(cx, "fail", 0, message, count, irritants);
}

static scheme_native_result api_fail_kind(scheme_context *cx,
                                          scheme_handle kind,
                                          const char *message, size_t count,
                                          const scheme_handle *irritants) {
  if (!in_native(cx, "fail_kind"))
    return SCHEME_NATIVE_STOP;
  if (kind == 0) {
    mistake(cx, "fail_kind", "no kind");
    return SCHEME_NATIVE_STOP;
  }
  return fail_with(cx, "fail_kind", kind, message, count, irritants);
}

static scheme_handle api_error_kind(scheme_context *cx, scheme_handle obj) {
  scheme_value v;
  if (!get(cx, obj, "error_kind", &v) || !scheme_is_error_object(v) ||
      scheme_is_false(scheme_error_object_tag(v)))
    return 0;
  scheme_handle h = new_handle(cx, "error_kind", scheme_false());
  if (h != 0)
    *at(cx, h) = scheme_error_object_tag(*at(cx, obj));
  return h;
}

static scheme_native_result api_fail_argument(scheme_context *cx, size_t k) {
  if (!in_native(cx, "fail_argument"))
    return SCHEME_NATIVE_STOP;
  if (k == 0) {
    mistake(cx, "fail_argument", "arguments count from 1");
    return SCHEME_NATIVE_STOP;
  }
  cx->request = REQUEST_ARGUMENT;
  cx->a = 0;
  cx->b = 0;
  cx->argument = k;
  return SCHEME_NATIVE_RAISE;
}

static scheme_native_result api_tail_call(scheme_context *cx,
                                          scheme_handle proc, size_t count,
                                          const scheme_handle *args) {
  scheme_value v;
  if (!in_native(cx, "tail_call") || !get(cx, proc, "tail_call", &v))
    return SCHEME_NATIVE_STOP;
  scheme_handle list = list_of(cx, "tail_call", count, args);
  if (list == 0)
    return SCHEME_NATIVE_STOP;
  cx->request = REQUEST_CALL;
  cx->a = proc;
  cx->b = list;
  return SCHEME_NATIVE_CALL;
}

static scheme_status call_native(scheme_vm *vm, scheme_value *args, size_t argc,
                                 scheme_value *result);

static entry *find_entry(scheme_context *cx, scheme_native_fn *fn, void *data,
                         const char *name) {
  scheme__modules *m = cx->m;
  for (entry *e = m->entries; e != NULL; e = e->next) {
    if (e->module == cx->module && e->fn == fn && e->data == data &&
        e->name == name)
      return e;
  }
  entry *e = scheme__gc_malloc(m->gc, sizeof(*e));
  if (e == NULL) {
    out_of_memory(cx);
    return NULL;
  }
  *e = (entry){m->entries, cx->module, fn, data, name, SIZE_MAX};
  m->entries = e;
  return e;
}

static scheme_native_result api_call(scheme_context *cx, scheme_handle proc,
                                     size_t count, const scheme_handle *args,
                                     scheme_native_fn *resume, void *data,
                                     scheme_handle state) {
  const char *fn = "call";
  scheme_value v;
  if (!in_native(cx, fn) || !get(cx, proc, fn, &v) ||
      (state != 0 && !get(cx, state, fn, &v)))
    return SCHEME_NATIVE_STOP;
  if (resume == NULL) {
    mistake(cx, fn, "no function to resume with");
    return SCHEME_NATIVE_STOP;
  }
  entry *e = find_entry(cx, resume, data, cx->entry->name);
  if (e == NULL)
    return SCHEME_NATIVE_STOP;
  scheme__modules *m = cx->m;
  if (e->resume == SIZE_MAX) {
    scheme_value k;
    if (!scheme_make_primitive(m->gc, call_native, e->name, 1, SCHEME_ANY_ARGS,
                               &k)) {
      out_of_memory(cx);
      return SCHEME_NATIVE_STOP;
    }
    scheme__primitive_of(k)->data = e;
    if (!keep(m, k, &e->resume)) {
      out_of_memory(cx);
      return SCHEME_NATIVE_STOP;
    }
  }
  /* (%call-native proc args k state) */
  scheme_handle list = list_of(cx, fn, count, args);
  scheme_handle all = list != 0 ? new_handle(cx, fn, scheme_empty_list()) : 0;
  if (all == 0)
    return SCHEME_NATIVE_STOP;
  scheme_value *l = at(cx, all);
  bool ok = scheme_make_pair(
                m->gc, state != 0 ? *at(cx, state) : scheme_false(), *l, l) &&
            scheme_make_pair(m->gc, kept(m, e->resume), *l, l) &&
            scheme_make_pair(m->gc, *at(cx, list), *l, l) &&
            scheme_make_pair(m->gc, *at(cx, proc), *l, l);
  scheme_handle callee = ok ? handle_of_kept(cx, fn, m->call_native) : 0;
  if (callee == 0) {
    out_of_memory(cx);
    return SCHEME_NATIVE_STOP;
  }
  cx->request = REQUEST_CALL;
  cx->a = callee;
  cx->b = all;
  return SCHEME_NATIVE_CALL;
}

/* Limits. */

static bool api_work(scheme_context *cx, size_t amount) {
  if (cx->stop != SCHEME_OK)
    return false;
  scheme_status s = scheme__budget_steps(scheme__gc_budget(cx->m->gc), amount);
  if (s != SCHEME_OK)
    cx->stop = s;
  return s == SCHEME_OK;
}

static bool api_allowed(scheme_context *cx, unsigned capabilities) {
  return (scheme__gc_capabilities(cx->m->gc) & capabilities) == capabilities;
}

/* Values. */

static scheme_value_kind api_kind(scheme_context *cx, scheme_handle h) {
  scheme_value v;
  if (!get(cx, h, "kind", &v))
    return SCHEME_VALUE_OTHER;
  switch (scheme_type_of(v)) {
  case SCHEME_TYPE_BOOLEAN:
    return SCHEME_VALUE_BOOLEAN;
  case SCHEME_TYPE_EMPTY_LIST:
    return SCHEME_VALUE_NULL;
  case SCHEME_TYPE_PAIR:
    return SCHEME_VALUE_PAIR;
  case SCHEME_TYPE_SYMBOL:
    return SCHEME_VALUE_SYMBOL;
  case SCHEME_TYPE_STRING:
    return SCHEME_VALUE_STRING;
  case SCHEME_TYPE_CHAR:
    return SCHEME_VALUE_CHAR;
  case SCHEME_TYPE_FIXNUM:
  case SCHEME_TYPE_BIGNUM:
    return SCHEME_VALUE_EXACT_INTEGER;
  case SCHEME_TYPE_RATNUM:
  case SCHEME_TYPE_FLONUM:
  case SCHEME_TYPE_COMPNUM:
    return SCHEME_VALUE_NUMBER;
  case SCHEME_TYPE_VECTOR:
    return SCHEME_VALUE_VECTOR;
  case SCHEME_TYPE_BYTEVECTOR:
    return SCHEME_VALUE_BYTEVECTOR;
  case SCHEME_TYPE_CLOSURE:
  case SCHEME_TYPE_PRIMITIVE:
  case SCHEME_TYPE_CONTINUATION:
    return SCHEME_VALUE_PROCEDURE;
  case SCHEME_TYPE_PORT:
    return SCHEME_VALUE_PORT;
  case SCHEME_TYPE_EOF:
    return SCHEME_VALUE_EOF;
  case SCHEME_TYPE_UNSPECIFIED:
    return SCHEME_VALUE_UNSPECIFIED;
  case SCHEME_TYPE_FOREIGN:
    return SCHEME_VALUE_OBJECT;
  default:
    return SCHEME_VALUE_OTHER;
  }
}

static scheme_handle api_constant(scheme_context *cx, scheme_constant c) {
  scheme_value v;
  switch (c) {
  case SCHEME_CONSTANT_FALSE:
    v = scheme_false();
    break;
  case SCHEME_CONSTANT_TRUE:
    v = scheme_true();
    break;
  case SCHEME_CONSTANT_NULL:
    v = scheme_empty_list();
    break;
  case SCHEME_CONSTANT_EOF:
    v = scheme_eof();
    break;
  case SCHEME_CONSTANT_UNSPECIFIED:
    v = scheme_unspecified();
    break;
  default:
    mistake(cx, "constant", "no such constant");
    return 0;
  }
  return new_handle(cx, "constant", v);
}

static bool api_is_true(scheme_context *cx, scheme_handle h) {
  scheme_value v;
  return get(cx, h, "is_true", &v) && !scheme_is_false(v);
}

static scheme_handle api_make_integer(scheme_context *cx, int64_t n) {
  scheme_handle h = new_handle(cx, "make_integer", scheme_false());
  return h != 0 ? made(cx, h,
                       scheme_make_integer(cx->m->gc, (intmax_t)n, at(cx, h)))
                : 0;
}

static scheme_handle api_make_real(scheme_context *cx, double x) {
  scheme_handle h = new_handle(cx, "make_real", scheme_false());
  return h != 0 ? made(cx, h, scheme_make_flonum(cx->m->gc, x, at(cx, h))) : 0;
}

static bool is_radix(int radix) {
  return radix == 2 || radix == 8 || radix == 10 || radix == 16;
}

static scheme_handle api_parse_number(scheme_context *cx, const char *text,
                                      size_t len, int radix) {
  const char *fn = "parse_number";
  if (!is_utf8(text, len)) {
    mistake(cx, fn, "text not UTF-8");
    return 0;
  }
  if (!is_radix(radix)) {
    mistake(cx, fn, "no such radix");
    return 0;
  }
  scheme_handle h = new_handle(cx, fn, scheme_false());
  if (h == 0)
    return 0;
  scheme_status s = scheme_number_from_utf8(cx->m->gc, (const uint8_t *)text,
                                            len, radix, at(cx, h));
  if (s == SCHEME_OK)
    return h;
  failed(cx, s);
  return drop(cx, h);
}

static bool api_integer_value(scheme_context *cx, scheme_handle h,
                              int64_t *out) {
  scheme_value v;
  if (!get(cx, h, "integer_value", &v))
    return false;
  if (scheme_is_fixnum(v)) {
    *out = scheme_fixnum_value(v);
    return true;
  }
  if (!scheme_is_bignum(v) || !bigint_is_int(scheme_bignum_value(v)))
    return false;
  intmax_t n = bigint_get_int(scheme_bignum_value(v));
  if (n < INT64_MIN || n > INT64_MAX)
    return false;
  *out = (int64_t)n;
  return true;
}

static bool api_real_value(scheme_context *cx, scheme_handle h, double *out) {
  scheme_value v;
  return get(cx, h, "real_value", &v) && scheme_is_real(v) &&
         scheme_real_to_double(v, out);
}

static const char *api_number_text(scheme_context *cx, scheme_handle h,
                                   int radix, size_t *len) {
  const char *fn = "number_text";
  scheme_value v;
  if (!get(cx, h, fn, &v) || !scheme_is_number(v))
    return NULL;
  if (!is_radix(radix) || (radix != 10 && !scheme_is_exact(v))) {
    mistake(cx, fn, "no such radix for the number");
    return NULL;
  }
  char *digits;
  size_t n;
  scheme_status s = scheme_number_to_ascii(cx->m->gc, v, radix, &digits, &n);
  if (s != SCHEME_OK) {
    failed(cx, s);
    return NULL;
  }
  char *text = new_text(cx, n + 1);
  if (text != NULL) {
    memcpy(text, digits, n + 1);
    if (len != NULL)
      *len = n;
  }
  free(digits);
  return text;
}

static scheme_handle api_make_char(scheme_context *cx, uint32_t code_point) {
  if (!unicode_is_scalar(code_point)) {
    mistake(cx, "make_char", "not a Unicode scalar value");
    return 0;
  }
  return new_handle(cx, "make_char", scheme_make_char(code_point));
}

static bool api_char_value(scheme_context *cx, scheme_handle h, uint32_t *out) {
  scheme_value v;
  if (!get(cx, h, "char_value", &v) || !scheme_is_char(v))
    return false;
  *out = scheme_char_value(v);
  return true;
}

static scheme_handle api_make_string(scheme_context *cx, const char *utf8,
                                     size_t len) {
  if (!is_utf8(utf8, len)) {
    mistake(cx, "make_string", "text not UTF-8");
    return 0;
  }
  scheme_handle h = new_handle(cx, "make_string", scheme_false());
  return h != 0 ? made(cx, h,
                       scheme_make_string_utf8(cx->m->gc, (const uint8_t *)utf8,
                                               len, at(cx, h)))
                : 0;
}

static const char *api_string_text(scheme_context *cx, scheme_handle h,
                                   size_t *len) {
  scheme_value v;
  if (!get(cx, h, "string_text", &v) || !scheme_is_string(v))
    return NULL;
  size_t n = scheme_string_utf8_length(v);
  char *text = n < SIZE_MAX ? new_text(cx, n + 1) : NULL;
  if (text == NULL)
    return NULL;
  /* Taken again, since the buffer may have collected. */
  scheme_string_to_utf8(*at(cx, h), (uint8_t *)text);
  text[n] = '\0';
  if (len != NULL)
    *len = n;
  return text;
}

static size_t api_string_length(scheme_context *cx, scheme_handle h) {
  scheme_value v;
  return get(cx, h, "string_length", &v) && scheme_is_string(v)
             ? scheme_string_length(v)
             : 0;
}

static bool api_string_ref(scheme_context *cx, scheme_handle h, size_t k,
                           uint32_t *out) {
  scheme_value v;
  if (!get(cx, h, "string_ref", &v) || !scheme_is_string(v) ||
      k >= scheme_string_length(v))
    return false;
  *out = scheme_string_ref(v, k);
  return true;
}

static scheme_handle api_intern(scheme_context *cx, const char *utf8,
                                size_t len) {
  if (!is_utf8(utf8, len)) {
    mistake(cx, "intern", "name not UTF-8");
    return 0;
  }
  scheme_handle h = new_handle(cx, "intern", scheme_false());
  return h != 0 ? made(cx, h,
                       scheme_intern_utf8(cx->m->gc, (const uint8_t *)utf8, len,
                                          at(cx, h)))
                : 0;
}

static const char *api_symbol_name(scheme_context *cx, scheme_handle h,
                                   size_t *len) {
  scheme_value v;
  if (!get(cx, h, "symbol_name", &v) || !scheme_is_symbol(v))
    return NULL;
  size_t n;
  scheme_symbol_name_utf8(v, &n);
  char *text = new_text(cx, n + 1);
  if (text == NULL)
    return NULL;
  /* Symbols never move, but the allocation may have freed nothing else. */
  const uint8_t *name = scheme_symbol_name_utf8(*at(cx, h), &n);
  memcpy(text, name, n);
  text[n] = '\0';
  if (len != NULL)
    *len = n;
  return text;
}

static scheme_handle api_cons(scheme_context *cx, scheme_handle car,
                              scheme_handle cdr) {
  scheme_value a, d;
  scheme_handle h = new_handle(cx, "cons", scheme_false());
  if (h == 0 || !get(cx, car, "cons", &a) || !get(cx, cdr, "cons", &d))
    return h != 0 ? drop(cx, h) : 0;
  return made(cx, h, scheme_make_pair(cx->m->gc, a, d, at(cx, h)));
}

static scheme_handle part(scheme_context *cx, scheme_handle pair, bool first) {
  const char *fn = first ? "car" : "cdr";
  scheme_value v;
  if (!get(cx, pair, fn, &v) || !scheme_is_pair(v))
    return 0;
  scheme_handle h = new_handle(cx, fn, scheme_false());
  if (h != 0) {
    v = *at(cx, pair);
    *at(cx, h) = first ? scheme_car(v) : scheme_cdr(v);
  }
  return h;
}

static scheme_handle api_car(scheme_context *cx, scheme_handle pair) {
  return part(cx, pair, true);
}

static scheme_handle api_cdr(scheme_context *cx, scheme_handle pair) {
  return part(cx, pair, false);
}

static bool set_part(scheme_context *cx, scheme_handle pair, scheme_handle h,
                     bool first) {
  const char *fn = first ? "set_car" : "set_cdr";
  scheme_value p, v;
  if (!get(cx, pair, fn, &p) || !get(cx, h, fn, &v) || !scheme_is_pair(p) ||
      scheme_is_immutable(p))
    return false;
  if (first)
    scheme_set_car(cx->m->gc, p, v);
  else
    scheme_set_cdr(cx->m->gc, p, v);
  return true;
}

static bool api_set_car(scheme_context *cx, scheme_handle pair,
                        scheme_handle v) {
  return set_part(cx, pair, v, true);
}

static bool api_set_cdr(scheme_context *cx, scheme_handle pair,
                        scheme_handle v) {
  return set_part(cx, pair, v, false);
}

static scheme_handle api_make_vector(scheme_context *cx, size_t length,
                                     scheme_handle fill) {
  scheme_value v = scheme_false();
  scheme_handle h = new_handle(cx, "make_vector", scheme_false());
  if (h == 0 || (fill != 0 && !get(cx, fill, "make_vector", &v)))
    return h != 0 ? drop(cx, h) : 0;
  return made(cx, h, scheme_make_vector(cx->m->gc, length, v, at(cx, h)));
}

static size_t api_vector_length(scheme_context *cx, scheme_handle h) {
  scheme_value v;
  return get(cx, h, "vector_length", &v) && scheme_is_vector(v)
             ? scheme_vector_length(v)
             : 0;
}

static scheme_handle api_vector_ref(scheme_context *cx, scheme_handle h,
                                    size_t k) {
  scheme_value v;
  if (!get(cx, h, "vector_ref", &v) || !scheme_is_vector(v) ||
      k >= scheme_vector_length(v))
    return 0;
  scheme_handle e = new_handle(cx, "vector_ref", scheme_false());
  if (e != 0)
    *at(cx, e) = scheme_vector_ref(*at(cx, h), k);
  return e;
}

static bool api_vector_set(scheme_context *cx, scheme_handle h, size_t k,
                           scheme_handle value) {
  scheme_value v, e;
  if (!get(cx, h, "vector_set", &v) || !get(cx, value, "vector_set", &e) ||
      !scheme_is_vector(v) || scheme_is_immutable(v) ||
      k >= scheme_vector_length(v))
    return false;
  scheme_vector_set(cx->m->gc, v, k, e);
  return true;
}

static scheme_handle api_make_bytevector(scheme_context *cx,
                                         const uint8_t *bytes, size_t len) {
  if (len > 0 && bytes == NULL) {
    mistake(cx, "make_bytevector", "no bytes");
    return 0;
  }
  scheme_handle h = new_handle(cx, "make_bytevector", scheme_false());
  if (h == 0)
    return 0;
  if (!scheme_make_bytevector(cx->m->gc, len, 0, at(cx, h)))
    return made(cx, h, false);
  if (len > 0)
    memcpy(scheme__bytevector_of(*at(cx, h))->bytes, bytes, len);
  return h;
}

static size_t api_bytevector_length(scheme_context *cx, scheme_handle h) {
  scheme_value v;
  return get(cx, h, "bytevector_length", &v) && scheme_is_bytevector(v)
             ? scheme_bytevector_length(v)
             : 0;
}

static bool api_bytevector_copy(scheme_context *cx, scheme_handle h,
                                size_t start, size_t len, uint8_t *out) {
  scheme_value v;
  if (!get(cx, h, "bytevector_copy", &v) || !scheme_is_bytevector(v) ||
      start > scheme_bytevector_length(v) ||
      len > scheme_bytevector_length(v) - start)
    return false;
  if (len > 0)
    memcpy(out, scheme__bytevector_of(v)->bytes + start, len);
  return true;
}

/* Comparing and hashing. */

static bool api_eq(scheme_context *cx, scheme_handle a, scheme_handle b) {
  scheme_value x, y;
  return get(cx, a, "eq", &x) && get(cx, b, "eq", &y) && scheme_is_eq(x, y);
}

static bool api_eqv(scheme_context *cx, scheme_handle a, scheme_handle b) {
  scheme_value x, y;
  return get(cx, a, "eqv", &x) && get(cx, b, "eqv", &y) && scheme__is_eqv(x, y);
}

static bool api_equal(scheme_context *cx, scheme_handle a, scheme_handle b,
                      bool *failure) {
  scheme_value x, y;
  *failure = false;
  if (!get(cx, a, "equal", &x) || !get(cx, b, "equal", &y))
    return false;
  scheme_gc *gc = cx->m->gc;
  bool equal = false;
  size_t work = 0;
  scheme_status s = scheme__is_equal(gc, x, y, &equal, &work);
  if (s == SCHEME_ERROR_OUT_OF_MEMORY) {
    /* Room above garbage may suffice once that is gone. */
    scheme_gc_collect(gc);
    s = scheme__is_equal(gc, *at(cx, a), *at(cx, b), &equal, &work);
  }
  if (s != SCHEME_OK) {
    failed(cx, s);
    *failure = true;
    return false;
  }
  if (!api_work(cx, work)) {
    *failure = true;
    return false;
  }
  return equal;
}

/* SipHash-1-3 over words, keyed like the hash of symbol names. */
typedef struct {
  uint64_t v[4];
  uint64_t count;
} hasher;

static uint64_t rotate(uint64_t x, int b) { return x << b | x >> (64 - b); }

static void sip_round(uint64_t v[4]) {
  v[0] += v[1];
  v[1] = rotate(v[1], 13) ^ v[0];
  v[0] = rotate(v[0], 32);
  v[2] += v[3];
  v[3] = rotate(v[3], 16) ^ v[2];
  v[0] += v[3];
  v[3] = rotate(v[3], 21) ^ v[0];
  v[2] += v[1];
  v[1] = rotate(v[1], 17) ^ v[2];
  v[2] = rotate(v[2], 32);
}

static hasher new_hasher(scheme_context *cx) {
  const uint64_t *key = scheme__gc_symbols(cx->m->gc)->key;
  return (hasher){{key[0] ^ 0x736f6d6570736575u, key[1] ^ 0x646f72616e646f6du,
                   key[0] ^ 0x6c7967656e657261u, key[1] ^ 0x7465646279746573u},
                  0};
}

static void absorb(hasher *h, uint64_t m) {
  h->v[3] ^= m;
  sip_round(h->v);
  h->v[0] ^= m;
  h->count++;
}

static uint64_t digest(hasher *h) {
  absorb(h, h->count);
  h->v[2] ^= 0xff;
  for (int k = 0; k < 3; k++)
    sip_round(h->v);
  return h->v[0] ^ h->v[1] ^ h->v[2] ^ h->v[3];
}

/* Tags of the parts of a hash, telling apart values of the same bits. */
enum {
  TAG_VALUE = 1,
  TAG_FLONUM,
  TAG_BIGNUM,
  TAG_RATNUM,
  TAG_COMPNUM,
  TAG_PAIR,
  TAG_VECTOR,
  TAG_STRING,
  TAG_BYTEVECTOR,
  TAG_TYPE
};

/* A real number, as eqv? tells them apart. */
static void absorb_real(hasher *h, scheme_value v) {
  if (scheme_is_flonum(v)) {
    double d = scheme_flonum_value(v);
    uint64_t bits;
    memcpy(&bits, &d, sizeof(bits));
    absorb(h, TAG_FLONUM);
    absorb(h, bits);
  } else if (scheme_is_bignum(v)) {
    const bigint *b = scheme_bignum_value(v);
    absorb(h, TAG_BIGNUM);
    absorb(h, (uint64_t)bigint_sign(b));
    uint64_t word;
    for (size_t k = 0; bigint_word(b, k, &word); k++)
      absorb(h, word);
  } else if (scheme_is_ratnum(v)) {
    absorb(h, TAG_RATNUM);
    absorb_real(h, scheme_ratnum_numerator(v));
    absorb_real(h, scheme_ratnum_denominator(v));
  } else {
    absorb(h, TAG_VALUE);
    absorb(h, (uint64_t)v);
  }
}

static void absorb_number(hasher *h, scheme_value v) {
  if (scheme_is_compnum(v)) {
    absorb(h, TAG_COMPNUM);
    absorb_real(h, scheme_compnum_real(v));
    absorb_real(h, scheme_compnum_imag(v));
  } else {
    absorb_real(h, v);
  }
}

static uint64_t hash_identity(scheme_context *cx, scheme_value v,
                              bool *stable) {
  hasher h = new_hasher(cx);
  absorb(&h, TAG_VALUE);
  absorb(&h, (uint64_t)v);
  *stable = !scheme__is_object(v) || scheme__gc_is_pinned(v);
  return digest(&h);
}

static uint64_t api_hash_eq(scheme_context *cx, scheme_handle h, bool *stable) {
  scheme_value v;
  bool ignored;
  if (stable == NULL)
    stable = &ignored;
  *stable = true;
  return get(cx, h, "hash_eq", &v) ? hash_identity(cx, v, stable) : 0;
}

static uint64_t api_hash_eqv(scheme_context *cx, scheme_handle h,
                             bool *stable) {
  scheme_value v;
  bool ignored;
  if (stable == NULL)
    stable = &ignored;
  *stable = true;
  if (!get(cx, h, "hash_eqv", &v))
    return 0;
  if (!scheme_is_number(v))
    return hash_identity(cx, v, stable);
  hasher s = new_hasher(cx);
  absorb_number(&s, v);
  return digest(&s);
}

static uint64_t api_moves(scheme_context *cx) {
  return scheme__gc_collections(cx->m->gc);
}

static uint64_t api_major_moves(scheme_context *cx) {
  return scheme__gc_major_collections(cx->m->gc);
}

static uint64_t api_identity_hash(scheme_context *cx, scheme_handle h, bool eqv,
                                  scheme_hash_life *life) {
  scheme_value v;
  bool stable;
  uint64_t hash =
      eqv ? api_hash_eqv(cx, h, &stable) : api_hash_eq(cx, h, &stable);
  if (life != NULL) {
    *life = SCHEME_HASH_STABLE;
    if (!stable && get(cx, h, "identity_hash", &v))
      *life = scheme__gc_is_old(v) ? SCHEME_HASH_MAJOR : SCHEME_HASH_ANY;
  }
  return hash;
}

static void absorb_string(hasher *h, scheme_value s, bool fold) {
  size_t n = scheme_string_length(s);
  absorb(h, TAG_STRING);
  for (size_t k = 0; k < n; k++) {
    unicode_codepoint c = scheme_string_ref(s, k);
    /* string-ci=? folds each character to one, as here. */
    absorb(h, fold ? unicode_foldcase(c) : c);
  }
}

static uint64_t api_hash_equal(scheme_context *cx, scheme_handle h) {
  scheme_value v;
  if (!get(cx, h, "hash_equal", &v))
    return 0;
  /* The first parts in breadth-first order, which equal values share. */
  scheme_value queue[HASH_PARTS];
  size_t head = 0, tail = 0, work = 0;
  queue[tail++] = v;
  hasher s = new_hasher(cx);
  while (head < tail) {
    scheme_value x = queue[head++];
    if (scheme_is_pair(x)) {
      absorb(&s, TAG_PAIR);
      for (int k = 0; k < 2 && tail < HASH_PARTS; k++)
        queue[tail++] = k == 0 ? scheme_car(x) : scheme_cdr(x);
    } else if (scheme_is_vector(x)) {
      size_t n = scheme_vector_length(x);
      absorb(&s, TAG_VECTOR);
      absorb(&s, n);
      for (size_t k = 0; k < n && tail < HASH_PARTS; k++)
        queue[tail++] = scheme_vector_ref(x, k);
    } else if (scheme_is_string(x)) {
      absorb_string(&s, x, false);
      work += scheme_string_length(x);
    } else if (scheme_is_bytevector(x)) {
      size_t n = scheme_bytevector_length(x);
      const uint8_t *bytes = scheme__bytevector_of(x)->bytes;
      absorb(&s, TAG_BYTEVECTOR);
      absorb(&s, n);
      for (size_t k = 0; k < n; k += 8) {
        uint64_t word = 0;
        memcpy(&word, bytes + k, n - k < 8 ? n - k : 8);
        absorb(&s, word);
      }
      work += n / 8;
    } else if (scheme_is_number(x)) {
      absorb_number(&s, x);
    } else if (!scheme__is_object(x) || scheme__gc_is_pinned(x)) {
      absorb(&s, TAG_VALUE);
      absorb(&s, (uint64_t)x);
    } else {
      /* Compared by identity, but may move: only the type stays. */
      absorb(&s, TAG_TYPE);
      absorb(&s, (uint64_t)scheme_type_of(x));
    }
  }
  scheme__budget_work(scheme__gc_budget(cx->m->gc), work);
  return digest(&s);
}

static uint64_t api_hash_string(scheme_context *cx, scheme_handle h,
                                bool fold) {
  scheme_value v;
  if (!get(cx, h, "hash_string", &v) || !scheme_is_string(v))
    return 0;
  hasher s = new_hasher(cx);
  absorb_string(&s, v, fold);
  scheme__budget_work(scheme__gc_budget(cx->m->gc), scheme_string_length(v));
  return digest(&s);
}

/* Procedures. */

static scheme_handle api_make_procedure(scheme_context *cx, const char *name,
                                        size_t min_args, size_t max_args,
                                        scheme_native_fn *fn, void *data,
                                        scheme_handle state) {
  const char *f = "make_procedure";
  scheme_value v;
  if (name == NULL || !is_utf8(name, strlen(name))) {
    mistake(cx, f, "name not UTF-8");
    return 0;
  }
  if (fn == NULL || min_args > max_args) {
    mistake(cx, f, fn == NULL ? "no function" : "minimum beyond maximum");
    return 0;
  }
  if (state != 0 && !get(cx, state, f, &v))
    return 0;
  entry *e = find_entry(cx, fn, data, name);
  scheme_handle h = e != NULL ? new_handle(cx, f, scheme_false()) : 0;
  if (h == 0)
    return 0;
  scheme_gc *gc = cx->m->gc;
  if (!scheme_make_primitive(gc, call_native, name, min_args, max_args,
                             at(cx, h)))
    return made(cx, h, false);
  scheme__primitive_of(*at(cx, h))->data = e;
  if (state != 0)
    scheme__set_state(gc, *at(cx, h), *at(cx, state));
  return h;
}

static scheme_handle api_native_state(scheme_context *cx) {
  if (!in_native(cx, "native_state"))
    return 0;
  scheme_vm *vm = cx->m->vm;
  if (scheme__is_unassigned(
          scheme__primitive_of(scheme__vm_primitive(vm))->state))
    return 0;
  scheme_handle h = new_handle(cx, "native_state", scheme_false());
  if (h != 0)
    *at(cx, h) = scheme__primitive_of(scheme__vm_primitive(vm))->state;
  return h;
}

/* Objects of types modules define. */

void scheme__foreign_finalize(scheme__foreign *f) {
  if (f->native != NULL && f->type->finalize != NULL)
    f->type->finalize(f->native);
  free(f->native);
}

static scheme_handle api_make_object(scheme_context *cx,
                                     const scheme_object_type *type,
                                     size_t slots, size_t native_size) {
  const char *fn = "make_object";
  if (type == NULL || type->size < sizeof(*type) || type->name == NULL ||
      !is_utf8(type->name, strlen(type->name))) {
    mistake(cx, fn, "not a type");
    return 0;
  }
  if (slots > (SIZE_MAX - sizeof(scheme__foreign)) / sizeof(scheme_value)) {
    out_of_memory(cx);
    return 0;
  }
  scheme_handle h = new_handle(cx, fn, scheme_false());
  if (h == 0)
    return 0;
  scheme_gc *gc = cx->m->gc;
  void *native = NULL;
  if (native_size > 0) {
    native = scheme__gc_malloc(gc, native_size);
    if (native == NULL)
      return made(cx, h, false);
    memset(native, 0, native_size);
  }
  scheme__foreign *f = (scheme__foreign *)scheme_gc_allocate(
      gc, SCHEME_TYPE_FOREIGN, sizeof(*f) + slots * sizeof(scheme_value));
  if (f == NULL) {
    scheme__gc_release(gc, native, native_size);
    return made(cx, h, false);
  }
  f->type = type;
  f->native = native;
  f->native_size = native_size;
  f->count = slots;
  for (size_t k = 0; k < slots; k++)
    f->slots[k] = scheme_false();
  *at(cx, h) = scheme__value_of(&f->header);
  return h;
}

/* The object at h if it is one of type, or NULL. */
static scheme__foreign *object_at(scheme_context *cx, scheme_handle h,
                                  const scheme_object_type *type,
                                  const char *fn) {
  scheme_value v;
  if (!get(cx, h, fn, &v) || !scheme__is_foreign(v) ||
      scheme__foreign_of(v)->type != type)
    return NULL;
  return scheme__foreign_of(v);
}

static bool api_is_object(scheme_context *cx, scheme_handle h,
                          const scheme_object_type *type) {
  return object_at(cx, h, type, "is_object") != NULL;
}

static void *api_object_native(scheme_context *cx, scheme_handle h,
                               const scheme_object_type *type) {
  scheme__foreign *f = object_at(cx, h, type, "object_native");
  return f != NULL ? f->native : NULL;
}

static scheme_handle api_slot_ref(scheme_context *cx, scheme_handle obj,
                                  const scheme_object_type *type, size_t k) {
  scheme__foreign *f = object_at(cx, obj, type, "slot_ref");
  if (f == NULL || k >= f->count)
    return 0;
  scheme_handle h = new_handle(cx, "slot_ref", scheme_false());
  if (h != 0)
    *at(cx, h) = scheme__foreign_of(*at(cx, obj))->slots[k];
  return h;
}

static bool api_slot_set(scheme_context *cx, scheme_handle obj,
                         const scheme_object_type *type, size_t k,
                         scheme_handle value) {
  scheme_value v;
  scheme__foreign *f = object_at(cx, obj, type, "slot_set");
  if (f == NULL || !get(cx, value, "slot_set", &v) || k >= f->count)
    return false;
  f->slots[k] = v;
  scheme__gc_write_barrier(cx->m->gc, &f->header, v);
  return true;
}

/* Ports. */

static scheme_read_status read_from(scheme_context *cx, scheme_handle port,
                                    uint32_t *out, bool peek) {
  const char *fn = peek ? "peek_char" : "read_char";
  scheme_value p, c;
  if (!get(cx, port, fn, &p) || !scheme_is_input_port(p) ||
      !scheme_is_textual_port(p))
    return SCHEME_READ_FAILED;
  scheme_gc *gc = cx->m->gc;
  scheme_status s =
      peek ? scheme_peek_char(gc, p, &c) : scheme_read_char(gc, p, &c);
  if (s != SCHEME_OK) {
    if (scheme__is_fatal(s))
      failed(cx, s);
    return SCHEME_READ_FAILED;
  }
  if (scheme_is_eof(c))
    return SCHEME_READ_EOF;
  *out = scheme_char_value(c);
  return SCHEME_READ_CHAR;
}

static scheme_read_status api_read_char(scheme_context *cx, scheme_handle port,
                                        uint32_t *out) {
  return read_from(cx, port, out, false);
}

static scheme_read_status api_peek_char(scheme_context *cx, scheme_handle port,
                                        uint32_t *out) {
  return read_from(cx, port, out, true);
}

static bool api_write_text(scheme_context *cx, scheme_handle port,
                           const char *utf8, size_t len) {
  scheme_value p;
  if (!is_utf8(utf8, len)) {
    mistake(cx, "write_text", "text not UTF-8");
    return false;
  }
  if (!get(cx, port, "write_text", &p) || !scheme_is_output_port(p) ||
      !scheme_is_textual_port(p))
    return false;
  scheme_status s = scheme_write_utf8(cx->m->gc, p, (const uint8_t *)utf8, len);
  if (s != SCHEME_OK && scheme__is_fatal(s))
    failed(cx, s);
  return s == SCHEME_OK;
}

static scheme_handle current_port(scheme_context *cx, scheme__vm_register r) {
  scheme_handle h = new_handle(cx, "current port", scheme_false());
  if (h != 0)
    *at(cx, h) = scheme__vm_get(cx->m->vm, r);
  return h;
}

static scheme_handle api_current_input(scheme_context *cx) {
  return current_port(cx, SCHEME__VM_INPUT);
}

static scheme_handle api_current_output(scheme_context *cx) {
  return current_port(cx, SCHEME__VM_OUTPUT);
}

/* Definitions. */

static bool api_define(scheme_context *cx, const char *name,
                       scheme_handle value) {
  const char *fn = "define";
  scheme_value v;
  size_t len = name != NULL ? strlen(name) : 0;
  if (!in_init(cx, fn) || !get(cx, value, fn, &v))
    return false;
  if (!is_utf8(name, len)) {
    mistake(cx, fn, "name not UTF-8");
    return false;
  }
  scheme__modules *m = cx->m;
  size_t mark = api_mark(cx);
  scheme_handle symbol = new_handle(cx, fn, scheme_false());
  scheme_handle exports = symbol != 0 ? new_handle(cx, fn, scheme_false()) : 0;
  bool ok =
      exports != 0 &&
      scheme_intern_utf8(m->gc, (const uint8_t *)name, len, at(cx, symbol)) &&
      scheme_environment_define(m->gc, kept(m, cx->module->env),
                                *at(cx, symbol), *at(cx, value));
  if (ok) {
    scheme_value record = kept(m, cx->module->library);
    ok = scheme_make_pair(m->gc, *at(cx, symbol),
                          scheme_vector_ref(record, LIB_EXPORTS),
                          at(cx, exports));
    if (ok)
      scheme_vector_set(m->gc, kept(m, cx->module->library), LIB_EXPORTS,
                        *at(cx, exports));
  }
  api_release(cx, mark);
  if (!ok)
    out_of_memory(cx);
  return ok;
}

/* Keeps text from a string port as why evaluate() failed. */
static void note_failure(scheme_context *cx, scheme_value port) {
  scheme_gc *gc = cx->m->gc;
  scheme_handle h = new_handle(cx, "evaluate", scheme_false());
  if (h == 0 || scheme_get_output_string(gc, port, at(cx, h)) != SCHEME_OK) {
    out_of_memory(cx);
    return;
  }
  size_t n = scheme_string_utf8_length(*at(cx, h));
  char *text = new_text(cx, n + 1);
  if (text == NULL)
    return;
  scheme_string_to_utf8(*at(cx, h), (uint8_t *)text);
  /* The report ends with a line break. */
  while (n > 0 && text[n - 1] == '\n')
    n--;
  text[n] = '\0';
  cx->failure = text;
}

static bool api_evaluate(scheme_context *cx, const char *utf8, size_t len) {
  const char *fn = "evaluate";
  if (!in_init(cx, fn))
    return false;
  if (!is_utf8(utf8, len)) {
    mistake(cx, fn, "source not UTF-8");
    return false;
  }
  scheme__modules *m = cx->m;
  scheme_gc *gc = m->gc;
  size_t mark = api_mark(cx);
  /* The port, each form, the file of a syntax error and the report. */
  scheme_handle h = new_handle(cx, fn, scheme_false());
  for (int k = 0; k < 3 && h != 0; k++)
    if (new_handle(cx, fn, scheme_false()) == 0)
      h = 0;
  scheme_source_map *map = h != 0 ? scheme_source_map_new(gc) : NULL;
  if (map == NULL ||
      !scheme_source_map_set_name(map, cx->module->module->name)) {
    scheme_source_map_free(map);
    api_release(cx, mark);
    out_of_memory(cx);
    return false;
  }
  scheme_handle port = h, form = h + 1, file = h + 2, report = h + 3;
  scheme_read_error read_error;
  scheme_syntax_error syntax_error;
  scheme_status s =
      scheme_open_input_utf8(gc, (const uint8_t *)utf8, len, at(cx, port));
  while (s == SCHEME_OK) {
    /* The reader and the compiler cannot collect, so make room first. */
    scheme__gc_collect_if_due(gc);
    s = scheme_read(gc, *at(cx, port), map, at(cx, form), &read_error);
    if (s != SCHEME_OK || scheme_is_eof(*at(cx, form)))
      break;
    scheme__gc_collect_if_due(gc);
    scheme_value result;
    s = scheme__vm_eval_in(m->vm, kept(m, cx->module->env), *at(cx, form), map,
                           &result, &syntax_error);
    if (s == SCHEME_ERROR_SYNTAX) {
      *at(cx, form) = syntax_error.form;
      *at(cx, file) = syntax_error.file;
    }
  }
  if (s != SCHEME_OK && !scheme__is_fatal(s) &&
      scheme_open_output_string(gc, at(cx, report)) == SCHEME_OK) {
    scheme_value out = *at(cx, report);
    scheme_status r;
    if (s == SCHEME_ERROR_READ) {
      r = scheme__report_position(gc, out, read_error.position);
      if (r == SCHEME_OK)
        r = scheme__report_text(gc, out,
                                scheme_read_error_message(&read_error));
    } else if (s == SCHEME_ERROR_SYNTAX) {
      syntax_error.form = *at(cx, form);
      syntax_error.file = *at(cx, file);
      r = scheme__report_syntax_error(gc, out, &syntax_error, NULL);
    } else if (s == SCHEME_ERROR_UNCAUGHT) {
      r = scheme__report_raised(gc, out, scheme_vm_raised(m->vm), NULL);
    } else {
      r = scheme__report_text(gc, out, "input/output failed");
    }
    if (r == SCHEME_OK)
      note_failure(cx, *at(cx, report));
    else
      failed(cx, r);
  } else if (s != SCHEME_OK) {
    failed(cx, scheme__is_fatal(s) ? s : SCHEME_ERROR_OUT_OF_MEMORY);
  }
  scheme_source_map_free(map);
  api_release(cx, mark);
  return s == SCHEME_OK;
}

static scheme_handle api_module_state(scheme_context *cx) {
  scheme__modules *m = cx->m;
  if (scheme__is_unassigned(kept(m, cx->module->state)))
    return 0;
  return handle_of_kept(cx, "module_state", cx->module->state);
}

static void api_set_module_state(scheme_context *cx, scheme_handle state) {
  scheme_value v;
  if (get(cx, state, "set_module_state", &v))
    cx->m->kept.values[cx->module->state] = v;
}

static const scheme_module_api API = {
    sizeof(scheme_module_api),
    SCHEME_MODULE_MAJOR,
    SCHEME_MODULE_MINOR,
    api_mark,
    api_release,
    api_copy,
    api_assign,
    api_give,
    api_give_values,
    api_raise,
    api_fail,
    api_fail_kind,
    api_error_kind,
    api_fail_argument,
    api_tail_call,
    api_call,
    api_work,
    api_allowed,
    api_kind,
    api_constant,
    api_is_true,
    api_make_integer,
    api_make_real,
    api_parse_number,
    api_integer_value,
    api_real_value,
    api_number_text,
    api_make_char,
    api_char_value,
    api_make_string,
    api_string_text,
    api_string_length,
    api_string_ref,
    api_intern,
    api_symbol_name,
    api_cons,
    api_car,
    api_cdr,
    api_set_car,
    api_set_cdr,
    api_make_vector,
    api_vector_length,
    api_vector_ref,
    api_vector_set,
    api_make_bytevector,
    api_bytevector_length,
    api_bytevector_copy,
    api_eq,
    api_eqv,
    api_equal,
    api_hash_eq,
    api_hash_eqv,
    api_moves,
    api_hash_equal,
    api_hash_string,
    api_make_procedure,
    api_native_state,
    api_make_object,
    api_is_object,
    api_object_native,
    api_slot_ref,
    api_slot_set,
    api_read_char,
    api_peek_char,
    api_write_text,
    api_current_input,
    api_current_output,
    api_define,
    api_evaluate,
    api_module_state,
    api_set_module_state,
    api_major_moves,
    api_identity_hash,
};

/* Running native procedures. */

/* What the running native procedure asked for, as the machine takes it. */
static scheme_status finish(scheme_context *cx, scheme_native_result r,
                            scheme_value *result) {
  scheme_vm *vm = cx->m->vm;
  scheme_value a = scheme_false(), b = scheme_false();
  if (cx->stop != SCHEME_OK)
    return cx->stop;
  if (cx->a != 0)
    get(cx, cx->a, "result", &a);
  if (cx->b != 0)
    get(cx, cx->b, "result", &b);
  if (cx->mistake[0] != '\0')
    return scheme__vm_fail(vm, SCHEME_ERROR_WRONG_TYPE, "%s", cx->mistake);
  switch (r) {
  case SCHEME_NATIVE_RETURN:
    if (cx->request == REQUEST_NONE || cx->request == REQUEST_GIVE) {
      *result = cx->request == REQUEST_GIVE ? a : scheme_unspecified();
      return SCHEME_OK;
    }
    break;
  case SCHEME_NATIVE_RAISE:
    if (cx->request == REQUEST_RAISE)
      return scheme__vm_raise(vm, a);
    if (cx->request == REQUEST_FAIL)
      return scheme__vm_raise_error(vm, a, (const uint8_t *)cx->text,
                                    cx->text_len, b);
    if (cx->request == REQUEST_ARGUMENT)
      return scheme__vm_bad_argument(vm, cx->argument - 1,
                                     SCHEME_ERROR_WRONG_TYPE);
    break;
  case SCHEME_NATIVE_CALL:
    if (cx->request == REQUEST_CALL)
      return scheme__vm_tail_call(vm, a, 0, 0, b);
    break;
  case SCHEME_NATIVE_STOP:
    if (cx->error != SCHEME_OK)
      return cx->error;
    return scheme__vm_fail(vm, SCHEME_ERROR_WRONG_TYPE,
                           "stopped without a failure");
  }
  return scheme__vm_fail(vm, SCHEME_ERROR_WRONG_TYPE,
                         "returned a result it did not set");
}

static scheme_status call_native(scheme_vm *vm, scheme_value *args, size_t argc,
                                 scheme_value *result) {
  const entry *e = scheme__vm_primitive_data(vm);
  scheme__modules *m = e->module->system;
  scheme_context cx;
  begin(&cx, m, e->module, e);
  /* The arguments lie on the stack, which collections update in place. */
  if (argc >= UINT32_MAX ||
      !grow(m->gc, &m->handles, &m->handle_cap, m->handles.count + argc)) {
    end(&cx);
    return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  memcpy(&m->handles.values[m->handles.count], args,
         argc * sizeof(scheme_value));
  m->handles.count += argc;
  scheme_status s = finish(&cx, e->fn(&cx, argc, e->data), result);
  end(&cx);
  return s;
}

/* Adding modules. */

scheme__modules *scheme__modules_new(scheme_vm *vm) {
  scheme_gc *gc = scheme__vm_gc(vm);
  scheme__modules *m = calloc(1, sizeof(*m));
  if (m == NULL)
    return NULL;
  m->vm = vm;
  m->gc = gc;
  m->handles = (scheme__gc_root){NULL, 0, NULL};
  m->kept = (scheme__gc_root){NULL, 0, NULL};
  scheme__gc_push_root(gc, &m->handles);
  scheme__gc_push_root(gc, &m->kept);
  scheme_value system =
                   scheme__environment_of(scheme_vm_environment(vm))->system,
               symbol, proc;
  static const char NAME[] = "%call-native";
  if (!scheme_intern_utf8(gc, (const uint8_t *)NAME, sizeof(NAME) - 1,
                          &symbol) ||
      !scheme_environment_lookup(system, symbol, &proc) ||
      !keep(m, proc, &m->call_native)) {
    scheme__modules_free(m);
    return NULL;
  }
  return m;
}

void scheme__modules_free(scheme__modules *m) {
  if (m == NULL)
    return;
  scheme__gc_pop_root(m->gc, &m->kept);
  scheme__gc_pop_root(m->gc, &m->handles);
  scheme__gc_temp_free(m->kept.values);
  scheme__gc_temp_free(m->handles.values);
  while (m->entries != NULL) {
    entry *next = m->entries->next;
    scheme__gc_release(m->gc, m->entries, sizeof(*m->entries));
    m->entries = next;
  }
  while (m->modules != NULL) {
    module_rec *next = m->modules->next;
    scheme__gc_release(m->gc, m->modules, sizeof(*m->modules));
    m->modules = next;
  }
  free(m);
}

/* A malloc'd message about a module, or NULL. */
static char *module_message(const scheme_module *module, const char *text) {
  const char *name =
      module != NULL && module->name != NULL ? module->name : "(no name)";
  size_t len = strlen(name) + strlen(text) + 10;
  char *message = malloc(len);
  if (message != NULL)
    snprintf(message, len, "module %s: %s", name, text);
  return message;
}

/*
 * Makes the environment of a module's Scheme code, with the standard
 * procedures, and the record of (native), registered with the libraries.
 */
static bool prepare(scheme__modules *m, module_rec *rec) {
  scheme_gc *gc = m->gc;
  scheme_value system =
      scheme__environment_of(scheme_vm_environment(m->vm))->system;
  /* The environment, the record, a symbol and a list. */
  scheme_value v[4] = {scheme_false(), scheme_false(), scheme_false(),
                       scheme_empty_list()};
  SCHEME_GC_PROTECT_ARRAY(gc, v);
  scheme_value cell;
  bool ok = scheme_make_environment(gc, &v[0]);
  if (ok) {
    scheme__environment_of(v[0])->system = system;
    scheme__gc_write_barrier(gc, scheme__object_of(v[0]), system);
    ok = scheme__environment_import(gc, v[0], system);
  }
  ok = ok && scheme_intern_utf8(gc, (const uint8_t *)"native", 6, &v[2]) &&
       scheme_make_pair(gc, v[2], v[3], &v[3]) &&
       scheme_make_vector(gc, LIB_SIZE, scheme_false(), &v[1]);
  if (ok) {
    scheme_vector_set(gc, v[1], LIB_NAME, v[3]);
    scheme_vector_set(gc, v[1], LIB_ENV, v[0]);
    scheme_vector_set(gc, v[1], LIB_EXPORTS, scheme_empty_list());
    scheme_vector_set(gc, v[1], LIB_LOADED, scheme_true());
  }
  ok = ok && keep(m, v[0], &rec->env) &&
       keep(m, scheme__unassigned(), &rec->state) &&
       keep(m, v[1], &rec->library) &&
       scheme_intern_utf8(gc, (const uint8_t *)"%libraries", 10, &v[2]) &&
       scheme__environment_find(system, v[2], &cell);
  if (ok) {
    scheme_value list = scheme__cell_of(cell)->value;
    ok = scheme_make_pair(
        gc, v[1], scheme_is_pair(list) ? list : scheme_empty_list(), &v[3]);
    if (ok)
      scheme__environment_set_cell(gc, cell, v[3]);
  }
  SCHEME_GC_UNPROTECT(gc, v);
  return ok;
}

scheme_status scheme__modules_add(scheme__modules *m,
                                  const scheme_module *module, char **message) {
  *message = NULL;
  const char *refusal = NULL;
  char version[100];
  if (module == NULL || module->name == NULL || module->init == NULL ||
      !is_utf8(module->name, strlen(module->name))) {
    refusal = "not a module";
  } else if (module->major != SCHEME_MODULE_MAJOR ||
             module->minor > SCHEME_MODULE_MINOR) {
    snprintf(version, sizeof(version),
             "built for version %d.%d of the interface, not %d.%d",
             module->major, module->minor, SCHEME_MODULE_MAJOR,
             SCHEME_MODULE_MINOR);
    refusal = version;
  }
  for (module_rec *r = m->modules; refusal == NULL && r != NULL; r = r->next)
    if (r->module == module)
      refusal = "added already";
  if (refusal != NULL) {
    *message = module_message(module, refusal);
    return SCHEME_ERROR_UNCAUGHT;
  }

  module_rec *rec = scheme__gc_malloc(m->gc, sizeof(*rec));
  if (rec == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  *rec = (module_rec){m->modules, m, module, 0, 0, 0};
  m->modules = rec;
  if (!prepare(m, rec)) {
    /* Never used, it stays until the machine goes. */
    rec->module = NULL;
    return SCHEME_ERROR_OUT_OF_MEMORY;
  }

  scheme_context cx;
  begin(&cx, m, rec, NULL);
  scheme_native_result r = module->init(&cx, &API);
  scheme_status s = cx.stop;
  const char *reason = NULL;
  if (s != SCHEME_OK)
    ;
  else if (cx.mistake[0] != '\0')
    reason = cx.mistake;
  else if (cx.failure != NULL)
    reason = cx.failure;
  else if (r == SCHEME_NATIVE_RAISE && cx.request == REQUEST_FAIL)
    reason = cx.text;
  else if (r != SCHEME_NATIVE_RETURN)
    reason = "init failed";
  if (reason != NULL) {
    *message = module_message(module, reason);
    s = SCHEME_ERROR_UNCAUGHT;
  }
  end(&cx);
  /* Programs never see (native). */
  scheme_value record = kept(m, rec->library);
  scheme_vector_set(m->gc, record, LIB_LOADED, scheme_false());
  scheme_vector_set(m->gc, record, LIB_EXPORTS, scheme_empty_list());
  m->kept.values[rec->library] = scheme_false();
  return s;
}
