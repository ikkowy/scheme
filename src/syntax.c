#include "syntax.h"

#include "builtins.h"
#include "idmap.h"
#include "str.h"
#include "symbol.h"
#include "vector.h"

#include <stdlib.h>
#include <string.h>

bool scheme__is_identifier(scheme_value v) {
  return scheme_is_symbol(v) || scheme__is_renamed(v);
}

scheme_value scheme__identifier_symbol(scheme_value v) {
  while (scheme__is_renamed(v))
    v = scheme__identifier_of(v)->name;
  return v;
}

void scheme__rooted_init(scheme_gc *gc, scheme__rooted *r) {
  r->gc = gc;
  r->root = (scheme__gc_root){NULL, 0, NULL};
  r->cap = 0;
  scheme__gc_push_root(gc, &r->root);
}

bool scheme__rooted_push(scheme__rooted *r, scheme_value v) {
  if (r->root.count == r->cap) {
    size_t cap = r->cap != 0 ? r->cap * 2 : 64;
    scheme_value *values = scheme__gc_temp_try_realloc(r->gc, r->root.values,
                                                       cap * sizeof(*values));
    if (values == NULL)
      return false;
    r->root.values = values;
    r->cap = cap;
  }
  r->root.values[r->root.count++] = v;
  return true;
}

static scheme_value rooted_pop(scheme__rooted *r) {
  assert(r->root.count > 0);
  return r->root.values[--r->root.count];
}

void scheme__rooted_release(scheme_gc *gc, scheme__rooted *r) {
  scheme__gc_pop_root(gc, &r->root);
  scheme__gc_temp_free(r->root.values);
}

/*
 * A stack of values reachable from elsewhere. Its buffer, like the others
 * here, never collects, since the values have no root of their own.
 */
typedef struct {
  scheme_gc *gc;
  scheme_value *items;
  size_t depth;
  size_t cap;
} plain_stack;

static bool plain_push(plain_stack *s, scheme_value v) {
  if (s->depth == s->cap) {
    if (s->cap > SIZE_MAX / 2 / sizeof(*s->items))
      return false;
    size_t cap = s->cap != 0 ? s->cap * 2 : 64;
    scheme_value *items =
        scheme__gc_temp_try_realloc(s->gc, s->items, cap * sizeof(*items));
    if (items == NULL)
      return false;
    s->items = items;
    s->cap = cap;
  }
  s->items[s->depth++] = v;
  return true;
}

static bool is_compound(scheme_value v) {
  return scheme_is_pair(v) || scheme_is_vector(v);
}

bool scheme__make_identifier(scheme_gc *gc, scheme_value name, scheme_value env,
                             scheme_value token, void *scope,
                             scheme_value *out) {
  SCHEME_GC_PROTECT(gc, name);
  SCHEME_GC_PROTECT(gc, env);
  SCHEME_GC_PROTECT(gc, token);
  scheme__identifier *id = (scheme__identifier *)scheme_gc_allocate(
      gc, SCHEME_TYPE_IDENTIFIER, sizeof(*id));
  SCHEME_GC_UNPROTECT(gc, token);
  SCHEME_GC_UNPROTECT(gc, env);
  SCHEME_GC_UNPROTECT(gc, name);
  if (id == NULL)
    return false;
  id->name = name;
  id->env = env;
  id->token = token;
  id->scope = scope;
  *out = scheme__value_of(&id->header);
  return true;
}

scheme_status scheme__syntax_to_datum(scheme_gc *gc, scheme__rooted *keep,
                                      scheme_value datum, scheme_value *out) {
  if (scheme__is_renamed(datum) || !is_compound(datum)) {
    *out = scheme__identifier_symbol(datum);
    return SCHEME_OK;
  }
  /* First the compound objects, which may share structure or cycle. */
  idmap *copies = idmap_new_counted(scheme__gc_counter(gc));
  plain_stack todo = {gc, NULL, 0, 0}, objects = {gc, NULL, 0, 0};
  bool ok = copies != NULL && plain_push(&todo, datum);
  bool renamed = false;
  while (ok && todo.depth > 0) {
    scheme_value v = todo.items[--todo.depth];
    uintptr_t found;
    if (idmap_get(copies, v, &found))
      continue;
    ok = idmap_put(copies, v, v) && plain_push(&objects, v);
    size_t n = scheme_is_pair(v) ? 2 : scheme_vector_length(v);
    for (size_t k = 0; ok && k < n; k++) {
      scheme_value e = scheme_is_pair(v)
                           ? (k == 0 ? scheme_car(v) : scheme_cdr(v))
                           : scheme_vector_ref(v, k);
      if (scheme__is_renamed(e))
        renamed = true;
      else if (is_compound(e))
        ok = plain_push(&todo, e);
    }
  }
  /* Then copies of them all, filled in once they exist. */
  for (size_t k = 0; ok && renamed && k < objects.depth; k++) {
    scheme_value v = objects.items[k], copy;
    ok = scheme_is_pair(v)
             ? scheme_make_pair(gc, scheme_false(), scheme_false(), &copy)
             : scheme_make_vector(gc, scheme_vector_length(v), scheme_false(),
                                  &copy);
    ok = ok && scheme__rooted_push(keep, copy) && idmap_put(copies, v, copy);
  }
  for (size_t k = 0; ok && renamed && k < objects.depth; k++) {
    scheme_value v = objects.items[k];
    uintptr_t copy;
    idmap_get(copies, v, &copy);
    size_t n = scheme_is_pair(v) ? 2 : scheme_vector_length(v);
    for (size_t i = 0; i < n; i++) {
      scheme_value e = scheme_is_pair(v)
                           ? (i == 0 ? scheme_car(v) : scheme_cdr(v))
                           : scheme_vector_ref(v, i);
      uintptr_t c;
      if (scheme__is_renamed(e))
        e = scheme__identifier_symbol(e);
      else if (is_compound(e) && idmap_get(copies, e, &c))
        e = c;
      if (!scheme_is_pair(v))
        scheme_vector_set(gc, copy, i, e);
      else if (i == 0)
        scheme_set_car(gc, copy, e);
      else
        scheme_set_cdr(gc, copy, e);
    }
  }
  if (ok) {
    uintptr_t copy = datum;
    if (renamed)
      idmap_get(copies, datum, &copy);
    *out = copy;
  }
  idmap_free(copies);
  scheme__gc_temp_free(todo.items);
  scheme__gc_temp_free(objects.items);
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* What patterns and templates of one macro have in common. */
typedef struct {
  scheme__expander *e;
  scheme_value macro;
  scheme_value literals;
  scheme_value ellipsis;   /* a symbol, or #f if it is a literal */
  scheme_value underscore; /* a symbol, or #f if it is a literal */
} rules_context;

static bool is_literal(const rules_context *rc, scheme_value id) {
  for (scheme_value l = rc->literals; scheme_is_pair(l); l = scheme_cdr(l)) {
    if (scheme_is_eq(scheme_car(l), id))
      return true;
  }
  return false;
}

static bool is_named(scheme_value v, scheme_value symbol) {
  return scheme__is_identifier(v) &&
         scheme_is_eq(scheme__identifier_symbol(v), symbol);
}

static bool is_ellipsis(const rules_context *rc, scheme_value v) {
  return is_named(v, rc->ellipsis);
}

static scheme_status fail(scheme__expander *e, const char *message,
                          scheme_value culprit) {
  e->message = message;
  e->culprit = culprit;
  return SCHEME_ERROR_SYNTAX;
}

static scheme_status intern(scheme_gc *gc, const char *name,
                            scheme_value *out) {
  return scheme_intern_utf8(gc, (const uint8_t *)name, strlen(name), out)
             ? SCHEME_OK
             : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Sets up the context, interning the special identifiers. */
static scheme_status init_context(rules_context *rc, scheme__expander *e,
                                  scheme_value literals,
                                  scheme_value ellipsis) {
  rc->e = e;
  rc->macro = scheme_false();
  rc->literals = literals;
  rc->ellipsis = scheme__identifier_symbol(ellipsis);
  scheme_status s = intern(e->gc, "_", &rc->underscore);
  if (s != SCHEME_OK)
    return s;
  /* An ellipsis or underscore among the literals loses its meaning. */
  for (scheme_value l = literals; scheme_is_pair(l); l = scheme_cdr(l)) {
    scheme_value sym = scheme__identifier_symbol(scheme_car(l));
    if (scheme_is_eq(sym, rc->ellipsis))
      rc->ellipsis = scheme_false();
    if (scheme_is_eq(sym, rc->underscore))
      rc->underscore = scheme_false();
  }
  return SCHEME_OK;
}

/* The elements of a vector as a list that stays in keep. */
static scheme_status vector_list(scheme__expander *e, scheme_value v,
                                 scheme_value *out) {
  scheme_value list = scheme_empty_list();
  SCHEME_GC_PROTECT(e->gc, v);
  SCHEME_GC_PROTECT(e->gc, list);
  bool ok = true;
  for (size_t k = scheme_vector_length(v); ok && k-- > 0;)
    ok = scheme_make_pair(e->gc, scheme_vector_ref(v, k), list, &list);
  SCHEME_GC_UNPROTECT(e->gc, list);
  SCHEME_GC_UNPROTECT(e->gc, v);
  ok = ok && scheme__rooted_push(e->keep, list);
  *out = list;
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

scheme_status scheme__check_acyclic(scheme_gc *gc, scheme_value form,
                                    bool *acyclic) {
  enum { OPEN = 1, CLOSED = 2 };
  *acyclic = true;
  if (!is_compound(form))
    return SCHEME_OK;
  idmap *state = idmap_new_counted(scheme__gc_counter(gc));
  plain_stack todo = {gc, NULL, 0, 0};
  /* A compound object is pushed twice: to enter it and, below, to leave. */
  bool ok = state != NULL && plain_push(&todo, form) &&
            plain_push(&todo, scheme_false());
  while (ok && *acyclic && todo.depth > 0) {
    bool leaving = !scheme_is_false(todo.items[--todo.depth]);
    scheme_value v = todo.items[--todo.depth];
    uintptr_t found;
    if (leaving) {
      ok = idmap_put(state, v, CLOSED);
      continue;
    }
    if (idmap_get(state, v, &found)) {
      *acyclic = found == CLOSED;
      continue;
    }
    ok = idmap_put(state, v, OPEN) && plain_push(&todo, v) &&
         plain_push(&todo, scheme_true());
    size_t n = scheme_is_pair(v) ? 2 : scheme_vector_length(v);
    for (size_t k = 0; ok && k < n; k++) {
      scheme_value item = scheme_is_pair(v)
                              ? (k == 0 ? scheme_car(v) : scheme_cdr(v))
                              : scheme_vector_ref(v, k);
      if (is_compound(item))
        ok = plain_push(&todo, item) && plain_push(&todo, scheme_false());
    }
  }
  scheme__gc_temp_free(todo.items);
  idmap_free(state);
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Checks that every ellipsis of a pattern follows a subpattern. */
static scheme_status check_pattern(const rules_context *rc,
                                   scheme_value pattern) {
  plain_stack todo = {rc->e->gc, NULL, 0, 0};
  scheme_status s =
      plain_push(&todo, pattern) ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
  while (s == SCHEME_OK && todo.depth > 0) {
    scheme_value p = todo.items[--todo.depth];
    if (scheme_is_vector(p)) {
      s = vector_list(rc->e, p, &p);
      if (s != SCHEME_OK)
        break;
    }
    if (!scheme_is_pair(p))
      continue;
    bool seen = false;
    for (scheme_value l = p; s == SCHEME_OK; l = scheme_cdr(l)) {
      if (!scheme_is_pair(l)) {
        if (is_ellipsis(rc, l))
          s = fail(rc->e, "misplaced ellipsis", pattern);
        break;
      }
      scheme_value item = scheme_car(l);
      if (is_ellipsis(rc, item)) {
        if (seen || l == p)
          s = fail(rc->e, "misplaced ellipsis", pattern);
        seen = true;
      } else if (!plain_push(&todo, item)) {
        s = SCHEME_ERROR_OUT_OF_MEMORY;
      }
    }
  }
  scheme__gc_temp_free(todo.items);
  return s;
}

scheme_status scheme__make_syntax_rules(scheme__expander *e, scheme_value spec,
                                        scheme_value name, scheme_value env,
                                        scheme_value token, void *scope,
                                        scheme_value *out) {
  scheme_value rest = scheme_cdr(spec), ellipsis;
  scheme_status s = intern(e->gc, "...", &ellipsis);
  if (s != SCHEME_OK)
    return s;
  if (scheme_is_pair(rest) && scheme__is_identifier(scheme_car(rest))) {
    ellipsis = scheme_car(rest);
    rest = scheme_cdr(rest);
  }
  size_t n;
  if (!scheme_is_pair(rest) || !scheme__list_length(scheme_car(rest), &n) ||
      !scheme__list_length(scheme_cdr(rest), &n))
    return fail(e, "bad syntax-rules", spec);
  scheme_value literals = scheme_car(rest), rules = scheme_cdr(rest);
  for (scheme_value l = literals; scheme_is_pair(l); l = scheme_cdr(l)) {
    if (!scheme__is_identifier(scheme_car(l)))
      return fail(e, "literal is not an identifier", spec);
  }
  rules_context rc;
  s = init_context(&rc, e, literals, ellipsis);
  for (scheme_value l = rules; s == SCHEME_OK && scheme_is_pair(l);
       l = scheme_cdr(l)) {
    scheme_value rule = scheme_car(l);
    bool acyclic;
    if ((s = scheme__check_acyclic(e->gc, rule, &acyclic)) != SCHEME_OK)
      break;
    if (!acyclic || !scheme__list_length(rule, &n) || n != 2 ||
        !scheme_is_pair(scheme_car(rule)))
      return fail(e, "bad syntax rule", rule);
    s = check_pattern(&rc, scheme_cdr(scheme_car(rule)));
  }
  if (s != SCHEME_OK)
    return s;

  scheme_gc *gc = e->gc;
  scheme_value values[6] = {name, literals, rules, ellipsis, env, token};
  SCHEME_GC_PROTECT_ARRAY(gc, values);
  scheme__macro *m =
      (scheme__macro *)scheme_gc_allocate(gc, SCHEME_TYPE_MACRO, sizeof(*m));
  SCHEME_GC_UNPROTECT(gc, values);
  if (m == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  m->name = values[0];
  m->literals = values[1];
  m->rules = values[2];
  m->ellipsis = values[3];
  m->env = values[4];
  m->token = values[5];
  m->scope = scope;
  *out = scheme__value_of(&m->header);
  return scheme__rooted_push(e->keep, *out) ? SCHEME_OK
                                            : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Pattern variables with their depth: (var . depth) in a list. */
static scheme_status pattern_vars(const rules_context *rc, scheme_value p,
                                  scheme_value *out) {
  scheme_gc *gc = rc->e->gc;
  plain_stack todo = {gc, NULL, 0, 0};
  scheme_value vars = scheme_empty_list();
  SCHEME_GC_PROTECT(gc, vars);
  bool ok = plain_push(&todo, p) && plain_push(&todo, scheme_make_fixnum(0));
  scheme_status s = ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
  while (s == SCHEME_OK && todo.depth > 0) {
    scheme_value depth = todo.items[--todo.depth];
    scheme_value q = todo.items[--todo.depth];
    if (scheme__is_identifier(q)) {
      if (is_literal(rc, q) || is_named(q, rc->underscore) ||
          is_ellipsis(rc, q))
        continue;
      scheme_value entry;
      if (!scheme_make_pair(gc, q, depth, &entry) ||
          !scheme_make_pair(gc, entry, vars, &vars))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
      continue;
    }
    if (scheme_is_vector(q)) {
      s = vector_list(rc->e, q, &q);
      if (s != SCHEME_OK)
        break;
    }
    if (!scheme_is_pair(q))
      continue;
    scheme_value d = depth;
    if (scheme_is_pair(scheme_cdr(q)) &&
        is_ellipsis(rc, scheme_car(scheme_cdr(q)))) {
      d = scheme_make_fixnum(scheme_fixnum_value(depth) + 1);
      ok = plain_push(&todo, scheme_cdr(scheme_cdr(q))) &&
           plain_push(&todo, depth);
    } else {
      ok = plain_push(&todo, scheme_cdr(q)) && plain_push(&todo, depth);
    }
    ok = ok && plain_push(&todo, scheme_car(q)) && plain_push(&todo, d);
    if (!ok)
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  SCHEME_GC_UNPROTECT(gc, vars);
  scheme__gc_temp_free(todo.items);
  *out = vars;
  return s;
}

static bool is_same_datum(scheme_value a, scheme_value b) {
  if (scheme__is_eqv(a, b))
    return true;
  if (!scheme_is_string(a) || !scheme_is_string(b))
    return false;
  size_t n = scheme_string_length(a);
  if (n != scheme_string_length(b))
    return false;
  for (size_t k = 0; k < n; k++) {
    if (scheme_string_ref(a, k) != scheme_string_ref(b, k))
      return false;
  }
  return true;
}

typedef enum { M_MATCH, M_FRAME, M_BEGIN, M_END, M_COLLECT } match_kind;

typedef struct {
  match_kind kind;
  scheme_value pattern;
  scheme_value form;
} match_task;

typedef struct {
  scheme_gc *gc;
  match_task *items;
  size_t depth;
  size_t cap;
} match_stack;

static bool push_match(match_stack *st, match_kind kind, scheme_value p,
                       scheme_value f) {
  if (st->depth == st->cap) {
    size_t cap = st->cap != 0 ? st->cap * 2 : 64;
    match_task *items =
        scheme__gc_temp_try_realloc(st->gc, st->items, cap * sizeof(*items));
    if (items == NULL)
      return false;
    st->items = items;
    st->cap = cap;
  }
  st->items[st->depth++] = (match_task){kind, p, f};
  return true;
}

/* Prepends (var depth . value) to the bindings on top of values. */
static bool bind(scheme_gc *gc, scheme__rooted *values, scheme_value var,
                 scheme_value depth, scheme_value value) {
  scheme_value *top = &values->root.values[values->root.count - 1];
  scheme_value entry;
  SCHEME_GC_PROTECT(gc, var);
  bool ok = scheme_make_pair(gc, depth, value, &entry) &&
            scheme_make_pair(gc, var, entry, &entry);
  SCHEME_GC_UNPROTECT(gc, var);
  top = &values->root.values[values->root.count - 1];
  return ok && scheme_make_pair(gc, entry, *top, top);
}

/* The number of pairs a value starts with. */
/* The pairs of an acyclic list, which may be improper. */
static size_t pair_count(scheme_value v) {
  size_t n = 0;
  for (; scheme_is_pair(v); v = scheme_cdr(v))
    n++;
  return n;
}

/* Like pair_count(), but false for a circular list. */
static bool count_pairs(scheme_value v, size_t *out) {
  size_t n = 0;
  scheme_value slow = v;
  while (scheme_is_pair(v)) {
    v = scheme_cdr(v);
    n++;
    if (n % 2 == 0) {
      slow = scheme_cdr(slow);
      if (scheme_is_eq(slow, v) && scheme_is_pair(v))
        return false;
    }
  }
  *out = n;
  return true;
}

static scheme_value drop(scheme_value v, size_t n) {
  for (; n > 0; n--)
    v = scheme_cdr(v);
  return v;
}

/* Turns the matches of one subpattern for each element into sequences. */
static scheme_status collect(const rules_context *rc, scheme__rooted *values,
                             scheme_value pattern) {
  scheme_gc *gc = rc->e->gc;
  scheme_value vars;
  scheme_status s = pattern_vars(rc, pattern, &vars);
  if (s != SCHEME_OK)
    return s;
  SCHEME_GC_PROTECT(gc, vars);
  /* The frame lists the bindings of each element, the last first. */
  scheme_value frame = rooted_pop(values);
  SCHEME_GC_PROTECT(gc, frame);
  for (scheme_value v = vars; s == SCHEME_OK && scheme_is_pair(v);
       v = scheme_cdr(v)) {
    scheme_value var = scheme_car(scheme_car(v));
    scheme_value seq = scheme_empty_list();
    SCHEME_GC_PROTECT(gc, seq);
    for (scheme_value f = frame; s == SCHEME_OK && scheme_is_pair(f);
         f = scheme_cdr(f)) {
      scheme_value b = scheme_car(f);
      while (!scheme_is_eq(scheme_car(scheme_car(b)), var))
        b = scheme_cdr(b);
      scheme_value value = scheme_cdr(scheme_cdr(scheme_car(b)));
      if (!scheme_make_pair(gc, value, seq, &seq))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    }
    scheme_value depth =
        scheme_make_fixnum(scheme_fixnum_value(scheme_cdr(scheme_car(v))) + 1);
    if (s == SCHEME_OK && !bind(gc, values, var, depth, seq))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
    SCHEME_GC_UNPROTECT(gc, seq);
  }
  SCHEME_GC_UNPROTECT(gc, frame);
  SCHEME_GC_UNPROTECT(gc, vars);
  return s;
}

/* One step of matching; sets *matched to false on a mismatch. */
static scheme_status match_step(const rules_context *rc, match_stack *st,
                                scheme__rooted *values, match_task t,
                                bool *matched) {
  scheme_gc *gc = rc->e->gc;
  scheme_value p = t.pattern, f = t.form;
  switch (t.kind) {
  case M_FRAME:
  case M_BEGIN:
    return scheme__rooted_push(values, scheme_empty_list())
               ? SCHEME_OK
               : SCHEME_ERROR_OUT_OF_MEMORY;
  case M_END: {
    scheme_value b = rooted_pop(values);
    scheme_value *frame = &values->root.values[values->root.count - 1];
    return scheme_make_pair(gc, b, *frame, frame) ? SCHEME_OK
                                                  : SCHEME_ERROR_OUT_OF_MEMORY;
  }
  case M_COLLECT:
    return collect(rc, values, p);
  case M_MATCH:
    break;
  }
  if (scheme__is_identifier(p)) {
    if (is_literal(rc, p))
      *matched = scheme__is_identifier(f) &&
                 rc->e->is_same_binding(rc->e->context, f, rc->macro, p);
    else if (!is_named(p, rc->underscore) &&
             !bind(gc, values, p, scheme_make_fixnum(0), f))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    return SCHEME_OK;
  }
  if (scheme_is_vector(p)) {
    if (!scheme_is_vector(f)) {
      *matched = false;
      return SCHEME_OK;
    }
    scheme_status s = vector_list(rc->e, p, &p);
    if (s == SCHEME_OK)
      s = vector_list(rc->e, f, &f);
    if (s == SCHEME_OK && !push_match(st, M_MATCH, p, f))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
    return s;
  }
  if (!scheme_is_pair(p)) {
    *matched =
        scheme_is_empty_list(p) ? scheme_is_empty_list(f) : is_same_datum(p, f);
    return SCHEME_OK;
  }
  if (scheme_is_pair(scheme_cdr(p)) &&
      is_ellipsis(rc, scheme_car(scheme_cdr(p)))) {
    scheme_value rest = scheme_cdr(scheme_cdr(p));
    /* The pattern is acyclic, but the form need not be. */
    size_t after = pair_count(rest), available;
    if (!count_pairs(f, &available) || available < after) {
      *matched = false;
      return SCHEME_OK;
    }
    size_t items = available - after;
    bool ok = push_match(st, M_MATCH, rest, drop(f, items)) &&
              push_match(st, M_COLLECT, scheme_car(p), f);
    /* Each element takes three tasks, filled in last to first. */
    size_t base = st->depth;
    for (size_t k = 0; ok && k < 3 * items; k++)
      ok = push_match(st, M_END, p, f);
    scheme_value l = f;
    for (size_t k = items; ok && k-- > 0; l = scheme_cdr(l)) {
      st->items[base + 3 * k + 1] =
          (match_task){M_MATCH, scheme_car(p), scheme_car(l)};
      st->items[base + 3 * k + 2].kind = M_BEGIN;
    }
    ok = ok && push_match(st, M_FRAME, p, f);
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
  }
  if (!scheme_is_pair(f)) {
    *matched = false;
    return SCHEME_OK;
  }
  return push_match(st, M_MATCH, scheme_cdr(p), scheme_cdr(f)) &&
                 push_match(st, M_MATCH, scheme_car(p), scheme_car(f))
             ? SCHEME_OK
             : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Matches a form against a pattern; *bindings becomes #f on a mismatch. */
static scheme_status match(const rules_context *rc, scheme_value pattern,
                           scheme_value form, scheme_value *bindings) {
  scheme__rooted values;
  scheme__rooted_init(rc->e->gc, &values);
  match_stack st = {rc->e->gc, NULL, 0, 0};
  bool matched = true;
  scheme_status s = scheme__rooted_push(&values, scheme_empty_list()) &&
                            push_match(&st, M_MATCH, pattern, form)
                        ? SCHEME_OK
                        : SCHEME_ERROR_OUT_OF_MEMORY;
  scheme__budget *budget = scheme__gc_budget(rc->e->gc);
  while (s == SCHEME_OK && matched && st.depth > 0) {
    scheme__budget_work(budget, 1);
    match_task t = st.items[--st.depth];
    s = match_step(rc, &st, &values, t, &matched);
  }
  *bindings =
      s == SCHEME_OK && matched ? values.root.values[0] : scheme_false();
  if (s == SCHEME_OK && matched && !scheme__rooted_push(rc->e->keep, *bindings))
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  scheme__gc_temp_free(st.items);
  scheme__rooted_release(rc->e->gc, &values);
  return s;
}

typedef enum { T_EXPAND, T_ITERATE, T_BUILD, T_VECTOR } build_kind;

typedef struct {
  build_kind kind;
  scheme_value template;
  scheme_value bindings;
  size_t count; /* ellipses to iterate, or start of items */
  bool escaped; /* ellipses have no meaning */
  bool tail;    /* a tail value follows the items */
} build_task;

typedef struct {
  scheme_gc *gc;
  build_task *items;
  size_t depth;
  size_t cap;
} build_stack;

static bool push_build(build_stack *st, build_task t) {
  if (st->depth == st->cap) {
    size_t cap = st->cap != 0 ? st->cap * 2 : 64;
    build_task *items =
        scheme__gc_temp_try_realloc(st->gc, st->items, cap * sizeof(*items));
    if (items == NULL)
      return false;
    st->items = items;
    st->cap = cap;
  }
  st->items[st->depth++] = t;
  return true;
}

static scheme_value lookup_var(scheme_value bindings, scheme_value id) {
  for (; scheme_is_pair(bindings); bindings = scheme_cdr(bindings)) {
    if (scheme_is_eq(scheme_car(scheme_car(bindings)), id))
      return scheme_cdr(scheme_car(bindings));
  }
  return scheme_false();
}

typedef struct {
  const rules_context *rc;
  build_stack st;
  scheme__rooted *values;
  idmap *renames;
} builder;

static scheme_status rename_identifier(builder *b, scheme_value id) {
  uintptr_t found;
  if (!idmap_get(b->renames, id, &found)) {
    scheme_value alias;
    const scheme__macro *m = scheme__macro_of(b->rc->macro);
    if (!scheme__make_identifier(b->rc->e->gc, id, m->env, m->token, m->scope,
                                 &alias) ||
        !scheme__rooted_push(b->rc->e->keep, alias) ||
        !idmap_put(b->renames, id, alias))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    found = alias;
  }
  return scheme__rooted_push(b->values, found) ? SCHEME_OK
                                               : SCHEME_ERROR_OUT_OF_MEMORY;
}

static scheme_status expand_list(builder *b, const build_task *t) {
  scheme_value tmpl = t->template;
  size_t height = b->values->root.count;
  scheme_value tail = tmpl;
  while (scheme_is_pair(tail))
    tail = scheme_cdr(tail);
  bool has_tail = !scheme_is_empty_list(tail);
  bool ok =
      push_build(&b->st, (build_task){T_BUILD, scheme_false(), scheme_false(),
                                      height, false, has_tail});
  if (ok && has_tail)
    ok = push_build(&b->st, (build_task){T_EXPAND, tail, t->bindings, 0,
                                         t->escaped, false});
  /* Each element with the ellipses after it, pushed in reverse. */
  size_t n = pair_count(tmpl);
  scheme_gc *gc = b->rc->e->gc;
  scheme_value *items = n <= SIZE_MAX / sizeof(size_t)
                            ? scheme__gc_temp_try_realloc(
                                  gc, NULL, (n > 0 ? n : 1) * sizeof(*items))
                            : NULL;
  size_t *counts = items != NULL
                       ? scheme__gc_temp_try_realloc(
                             gc, NULL, (n > 0 ? n : 1) * sizeof(*counts))
                       : NULL;
  size_t m = 0;
  ok = ok && items != NULL && counts != NULL;
  for (scheme_value l = tmpl; ok && scheme_is_pair(l); l = scheme_cdr(l)) {
    if (!t->escaped && m > 0 && is_ellipsis(b->rc, scheme_car(l))) {
      counts[m - 1]++;
      continue;
    }
    items[m] = scheme_car(l);
    counts[m++] = 0;
  }
  for (size_t k = m; ok && k-- > 0;) {
    build_kind kind = counts[k] > 0 ? T_ITERATE : T_EXPAND;
    ok = push_build(&b->st, (build_task){kind, items[k], t->bindings, counts[k],
                                         t->escaped, false});
  }
  scheme__gc_temp_free(items);
  scheme__gc_temp_free(counts);
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/*
 * Collects the pattern variables that an ellipsis after a template
 * iterates over: those with more depth than the ellipses that follow them
 * inside the template use up.
 */
static scheme_status control_vars(const rules_context *rc, const build_task *t,
                                  plain_stack *vars) {
  plain_stack todo = {rc->e->gc, NULL, 0, 0};
  bool ok = plain_push(&todo, t->template) &&
            plain_push(&todo, scheme_make_fixnum(0));
  while (ok && todo.depth > 0) {
    intptr_t inner = scheme_fixnum_value(todo.items[--todo.depth]);
    scheme_value v = todo.items[--todo.depth];
    if (scheme__is_identifier(v)) {
      scheme_value entry = lookup_var(t->bindings, v);
      if (!scheme_is_pair(entry) ||
          scheme_fixnum_value(scheme_car(entry)) <= inner)
        continue;
      bool seen = false;
      for (size_t k = 0; k < vars->depth; k++)
        seen = seen || scheme_is_eq(vars->items[k], v);
      ok = seen || plain_push(vars, v);
      continue;
    }
    if (scheme_is_vector(v)) {
      ok = vector_list(rc->e, v, &v) == SCHEME_OK;
      if (!ok)
        break;
    }
    if (!scheme_is_pair(v))
      continue;
    /* (... template) has no ellipses that iterate. */
    if (!t->escaped && is_ellipsis(rc, scheme_car(v)))
      continue;
    for (; ok && scheme_is_pair(v); v = scheme_cdr(v)) {
      scheme_value item = scheme_car(v);
      intptr_t count = 0;
      while (!t->escaped && scheme_is_pair(scheme_cdr(v)) &&
             is_ellipsis(rc, scheme_car(scheme_cdr(v)))) {
        v = scheme_cdr(v);
        count++;
      }
      ok = plain_push(&todo, item) &&
           plain_push(&todo, scheme_make_fixnum(inner + count));
    }
    if (ok && !scheme_is_empty_list(v))
      ok = plain_push(&todo, v) && plain_push(&todo, scheme_make_fixnum(inner));
  }
  scheme__gc_temp_free(todo.items);
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Expands a template once for each element of its variables' sequences. */
static scheme_status iterate(builder *b, const build_task *t) {
  scheme__expander *e = b->rc->e;
  plain_stack vars = {e->gc, NULL, 0, 0};
  scheme_status s = control_vars(b->rc, t, &vars);
  size_t n = 0;
  if (s == SCHEME_OK && vars.depth == 0)
    s = fail(e, "no pattern variable before ellipsis", t->template);
  for (size_t k = 0; s == SCHEME_OK && k < vars.depth; k++) {
    size_t len;
    scheme_value seq = scheme_cdr(lookup_var(t->bindings, vars.items[k]));
    if (!scheme__list_length(seq, &len))
      len = 0;
    if (k > 0 && len != n)
      s = fail(e, "sequences of different length", t->template);
    n = len;
  }
  /* The bindings of each round, built first and pushed in reverse. */
  scheme_value *rounds =
      s == SCHEME_OK && n <= SIZE_MAX / sizeof(*rounds)
          ? scheme__gc_temp_try_realloc(e->gc, NULL,
                                        (n > 0 ? n : 1) * sizeof(*rounds))
          : NULL;
  /* Where each variable's sequence has got to. */
  scheme_value *rests =
      rounds != NULL
          ? scheme__gc_temp_try_realloc(
                e->gc, NULL, (vars.depth > 0 ? vars.depth : 1) * sizeof(*rests))
          : NULL;
  if (s == SCHEME_OK && (rounds == NULL || rests == NULL))
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  for (size_t k = 0; s == SCHEME_OK && k < vars.depth; k++)
    rests[k] = scheme_cdr(lookup_var(t->bindings, vars.items[k]));
  for (size_t i = 0; s == SCHEME_OK && i < n; i++) {
    scheme_value round = t->bindings;
    SCHEME_GC_PROTECT(e->gc, round);
    for (size_t k = 0; s == SCHEME_OK && k < vars.depth; k++) {
      scheme_value entry = lookup_var(t->bindings, vars.items[k]);
      scheme_value value = scheme_car(rests[k]);
      rests[k] = scheme_cdr(rests[k]);
      scheme_value depth =
          scheme_make_fixnum(scheme_fixnum_value(scheme_car(entry)) - 1);
      scheme_value cell;
      if (!scheme_make_pair(e->gc, depth, value, &cell) ||
          !scheme_make_pair(e->gc, vars.items[k], cell, &cell) ||
          !scheme_make_pair(e->gc, cell, round, &round))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    }
    SCHEME_GC_UNPROTECT(e->gc, round);
    if (s == SCHEME_OK && !scheme__rooted_push(e->keep, round))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
    rounds[i] = round;
  }
  for (size_t i = n; s == SCHEME_OK && i-- > 0;) {
    build_kind kind = t->count > 1 ? T_ITERATE : T_EXPAND;
    if (!push_build(&b->st, (build_task){kind, t->template, rounds[i],
                                         t->count - 1, t->escaped, false}))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  scheme__gc_temp_free(rests);
  scheme__gc_temp_free(rounds);
  scheme__gc_temp_free(vars.items);
  return s;
}

static scheme_status build_step(builder *b, const build_task *t) {
  scheme__expander *e = b->rc->e;
  scheme_value tmpl = t->template;
  switch (t->kind) {
  case T_ITERATE:
    return iterate(b, t);
  case T_BUILD: {
    scheme_value list = t->tail ? rooted_pop(b->values) : scheme_empty_list();
    SCHEME_GC_PROTECT(e->gc, list);
    bool ok = true;
    while (ok && b->values->root.count > t->count) {
      scheme_value item = b->values->root.values[b->values->root.count - 1];
      ok = scheme_make_pair(e->gc, item, list, &list);
      b->values->root.count--;
    }
    SCHEME_GC_UNPROTECT(e->gc, list);
    return ok && scheme__rooted_push(b->values, list)
               ? SCHEME_OK
               : SCHEME_ERROR_OUT_OF_MEMORY;
  }
  case T_VECTOR: {
    scheme_value list = b->values->root.values[b->values->root.count - 1];
    size_t n = pair_count(list);
    scheme_value v;
    if (!scheme_make_vector(e->gc, n, scheme_false(), &v))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    list = b->values->root.values[b->values->root.count - 1];
    for (size_t k = 0; k < n; k++, list = scheme_cdr(list))
      scheme_vector_set(e->gc, v, k, scheme_car(list));
    b->values->root.values[b->values->root.count - 1] = v;
    return SCHEME_OK;
  }
  case T_EXPAND:
    break;
  }
  if (scheme__is_identifier(tmpl)) {
    scheme_value entry = lookup_var(t->bindings, tmpl);
    if (!scheme_is_pair(entry))
      return rename_identifier(b, tmpl);
    if (scheme_fixnum_value(scheme_car(entry)) != 0)
      return fail(e, "pattern variable needs an ellipsis", tmpl);
    return scheme__rooted_push(b->values, scheme_cdr(entry))
               ? SCHEME_OK
               : SCHEME_ERROR_OUT_OF_MEMORY;
  }
  if (scheme_is_pair(tmpl)) {
    if (!t->escaped && is_ellipsis(b->rc, scheme_car(tmpl))) {
      /* (... template) stands for template without ellipses. */
      scheme_value rest = scheme_cdr(tmpl);
      if (!scheme_is_pair(rest) || !scheme_is_empty_list(scheme_cdr(rest)))
        return fail(e, "misplaced ellipsis", tmpl);
      return push_build(&b->st, (build_task){T_EXPAND, scheme_car(rest),
                                             t->bindings, 0, true, false})
                 ? SCHEME_OK
                 : SCHEME_ERROR_OUT_OF_MEMORY;
    }
    return expand_list(b, t);
  }
  if (scheme_is_vector(tmpl)) {
    scheme_value list;
    scheme_status s = vector_list(e, tmpl, &list);
    if (s != SCHEME_OK)
      return s;
    bool ok =
        push_build(&b->st, (build_task){T_VECTOR, scheme_false(),
                                        scheme_false(), 0, false, false}) &&
        push_build(&b->st, (build_task){T_EXPAND, list, t->bindings, 0,
                                        t->escaped, false});
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
  }
  return scheme__rooted_push(b->values, tmpl) ? SCHEME_OK
                                              : SCHEME_ERROR_OUT_OF_MEMORY;
}

static scheme_status instantiate(const rules_context *rc, scheme_value tmpl,
                                 scheme_value bindings, scheme_value *out) {
  scheme__rooted values;
  scheme__rooted_init(rc->e->gc, &values);
  builder b = {rc,
               {rc->e->gc, NULL, 0, 0},
               &values,
               idmap_new_counted(scheme__gc_counter(rc->e->gc))};
  scheme_status s =
      b.renames != NULL &&
              push_build(&b.st, (build_task){T_EXPAND, tmpl, bindings, 0, false,
                                             false})
          ? SCHEME_OK
          : SCHEME_ERROR_OUT_OF_MEMORY;
  scheme__budget *budget = scheme__gc_budget(rc->e->gc);
  while (s == SCHEME_OK && b.st.depth > 0) {
    scheme__budget_work(budget, 1);
    build_task t = b.st.items[--b.st.depth];
    s = build_step(&b, &t);
  }
  if (s == SCHEME_OK) {
    *out = values.root.values[0];
    if (!scheme__rooted_push(rc->e->keep, *out))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  idmap_free(b.renames);
  scheme__gc_temp_free(b.st.items);
  scheme__rooted_release(rc->e->gc, &values);
  return s;
}

scheme_status scheme__expand(scheme__expander *e, scheme_value macro,
                             scheme_value form, scheme_value *out) {
  const scheme__macro *m = scheme__macro_of(macro);
  rules_context rc;
  scheme_status s = init_context(&rc, e, m->literals, m->ellipsis);
  rc.macro = macro;
  for (scheme_value l = m->rules; s == SCHEME_OK && scheme_is_pair(l);
       l = scheme_cdr(l)) {
    scheme_value rule = scheme_car(l), bindings;
    s = match(&rc, scheme_cdr(scheme_car(rule)), scheme_cdr(form), &bindings);
    if (s == SCHEME_OK && !scheme_is_false(bindings))
      return instantiate(&rc, scheme_car(scheme_cdr(rule)), bindings, out);
  }
  return s != SCHEME_OK ? s : fail(e, "no syntax rule matches", form);
}
