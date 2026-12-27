#include "compiler.h"

#include "bytecode.h"
#include "environment.h"
#include "idmap.h"
#include "procedure.h"
#include "str.h"
#include "symbol.h"
#include "syntax.h"
#include "unicode.h"
#include "vector.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The compiler works in three passes. The first turns the form into a tree
 * of nodes and resolves every variable, which tells which local variables
 * are assigned. The second analyzes the tree for the variables that
 * closures capture and for loops. The third generates the code. All use
 * explicit stacks of tasks instead of recursion.
 */

/* Where a datum was read, with the name of its file if it has one. */
typedef struct {
  size_t line;
  size_t column;
  const char *file; /* of a source map, which outlives the compilation */
} place;

typedef struct arena_chunk {
  struct arena_chunk *next;
  size_t used;
  size_t cap;
  max_align_t data[];
} arena_chunk;

typedef struct lambda lambda;

typedef struct binding {
  scheme_value name;
  lambda *owner;
  size_t slot;
  bool assigned;        /* by set! */
  bool defined;         /* by an internal definition */
  bool captured;        /* referred to by an inner closure */
  scheme_value macro;   /* a macro, or #f for a variable */
  struct binding *next; /* in the owner, the newest first */
  /* The lambda expression its definition gives it, if any. */
  struct lambda *value;
  bool not_loop; /* found not to name a loop */
  bool referred; /* in the current pass of the analysis */
} binding;

struct lambda {
  lambda *parent;
  lambda *next_allocated;
  binding *bindings;
  size_t params;
  bool rest;
  size_t slots;
  binding **free; /* in the order of the closure's slots */
  size_t free_count;
  size_t free_cap;
  scheme_value name;
  scheme_value env; /* where its global variables are */
  struct node *body;
  /*
   * The lambda whose closure runs the body: itself, or for one called in
   * place the closure around it. Set by analyze().
   */
  lambda *home;
  binding *self; /* the variable whose definition it is the value of */
  bool entered;  /* as a loop, from its one call from outside */
  size_t head;   /* as a loop, where its iterations begin */
};

typedef enum {
  NODE_CONST,
  NODE_LOCAL,
  NODE_GLOBAL,
  NODE_SET_LOCAL,
  NODE_SET_GLOBAL,
  NODE_DEFINE_GLOBAL,
  NODE_IF,
  NODE_LAMBDA,
  NODE_SEQUENCE,
  NODE_CALL
} node_kind;

/* How a call takes part in a loop, whose lambda it holds. */
typedef enum { LOOP_NONE, LOOP_ENTER, LOOP_JUMP } loop_role;

typedef struct node {
  node_kind kind;
  bool self;      /* a variable that holds the running closure */
  loop_role loop; /* for a call */
  place position;
  scheme_value value; /* the constant, or the global's cell */
  binding *binding;
  lambda *lambda;
  /* The value of an assignment; test, consequent and alternative; the
   * expressions of a sequence; operator and operands. */
  struct node **items;
  size_t count;
  /*
   * Code generation: a jump to patch, or for a lambda called in place the
   * first slot of its variables; and the stack depth to restore.
   */
  size_t jump;
  size_t depth;
} node;

enum {
  KEY_QUOTE,
  KEY_LAMBDA,
  KEY_IF,
  KEY_SET,
  KEY_DEFINE,
  KEY_BEGIN,
  KEY_DEFINE_SYNTAX,
  KEY_LET_SYNTAX,
  KEY_LETREC_SYNTAX,
  KEY_SYNTAX_RULES,
  KEY_SYNTAX_ERROR,
  KEY_LET,
  KEY_LET_STAR,
  KEY_LETREC,
  KEY_LETREC_STAR,
  KEY_COND,
  KEY_CASE,
  KEY_AND,
  KEY_OR,
  KEY_WHEN,
  KEY_UNLESS,
  KEY_DO,
  KEY_QUASIQUOTE,
  KEY_IMPORT,
  KEY_DEFINE_LIBRARY,
  KEY_INCLUDE,
  KEY_INCLUDE_CI,
  KEY_COND_EXPAND,
  KEY_COUNT,
  /* Auxiliary syntax, which is not a keyword of its own. */
  SYM_ELSE = KEY_COUNT,
  SYM_ARROW,
  SYM_UNQUOTE,
  SYM_UNQUOTE_SPLICING,
  /* Modifiers of import sets, in this order. */
  SYM_ONLY,
  SYM_EXCEPT,
  SYM_PREFIX,
  SYM_RENAME,
  /* The variable that holds the libraries. */
  SYM_LIBRARIES,
  /* What marks a library loaded once its body has run. */
  SYM_VECTOR_SET,
  SYMBOL_COUNT,
  /* What head_of() returns for a macro use. */
  HEAD_MACRO = SYMBOL_COUNT
};

static const char *const SYMBOLS[SYMBOL_COUNT] = {"quote",
                                                  "lambda",
                                                  "if",
                                                  "set!",
                                                  "define",
                                                  "begin",
                                                  "define-syntax",
                                                  "let-syntax",
                                                  "letrec-syntax",
                                                  "syntax-rules",
                                                  "syntax-error",
                                                  "let",
                                                  "let*",
                                                  "letrec",
                                                  "letrec*",
                                                  "cond",
                                                  "case",
                                                  "and",
                                                  "or",
                                                  "when",
                                                  "unless",
                                                  "do",
                                                  "quasiquote",
                                                  "import",
                                                  "define-library",
                                                  "include",
                                                  "include-ci",
                                                  "cond-expand",
                                                  "else",
                                                  "=>",
                                                  "unquote",
                                                  "unquote-splicing",
                                                  "only",
                                                  "except",
                                                  "prefix",
                                                  "rename",
                                                  "%libraries",
                                                  "vector-set!"};

typedef enum {
  PARSE_EXPRESSION,
  PARSE_TOPLEVEL,
  PARSE_BODY,
  PARSE_IMPORT,
  PARSE_LIBRARY
} parse_kind;

typedef struct {
  parse_kind kind;
  scheme_value form;
  place position;
  lambda *scope;
  node **dest;
  /* For a lambda, the variable it defines; for a library, its record. */
  scheme_value name;
} parse_task;

typedef enum { CONTEXT_VALUE, CONTEXT_EFFECT, CONTEXT_TAIL } context;

typedef struct {
  scheme_gc *gc;
  lambda *lambda;
  uint32_t *code;
  size_t length;
  size_t code_cap;
  scheme_value *constants;
  size_t constant_cap;
  scheme__gc_root root;  /* over the constants */
  idmap *constant_index; /* constant to index plus one */
  scheme__line *lines;
  size_t line_count;
  size_t line_cap;
  const char *file;  /* of the last position noted */
  size_t file_index; /* the constant of its name */
  size_t depth;
  size_t max_depth;
  size_t loops; /* the loops whose body is being generated */
} builder;

typedef enum {
  GEN_EXPRESSION,
  GEN_IF_TEST_DONE,
  GEN_IF_CONSEQUENT_DONE,
  GEN_IF_DONE,
  GEN_SET_DONE,
  GEN_CALL_DONE,
  GEN_INLINE_DONE,
  GEN_LET_BIND,
  GEN_LOOP_HEAD,
  GEN_LOOP_END,
  GEN_LOOP_JUMP,
  GEN_LAMBDA_DONE
} gen_kind;

typedef struct {
  gen_kind kind;
  node *node;
  builder *builder;
  context context;
} gen_task;

/*
 * A change to a global environment, to undo if the compilation fails:
 * of the entry of symbol in env, or else of the value of cell.
 */
typedef struct {
  scheme_value env;
  scheme_value symbol;
  scheme__environment_entry entry;
  scheme_value cell;
  scheme_value value;
} change;

/* A file read during the compilation, with where its data came from. */
typedef struct source_file {
  scheme_source_map *map;
  struct source_file *next;
} source_file;

typedef struct {
  scheme_gc *gc;
  scheme_value env;
  const scheme_source_map *map;
  source_file *files;
  scheme_syntax_error *error;
  scheme_value symbols[SYMBOL_COUNT];
  scheme_value system; /* where core identifiers refer to */
  scheme_value token;  /* identifies this compilation */
  scheme__rooted keep; /* what the compilation creates */
  arena_chunk *arena;
  lambda *lambdas;

  parse_task *parse_tasks;
  size_t parse_count;
  size_t parse_cap;

  gen_task *gen_tasks;
  size_t gen_count;
  size_t gen_cap;
  builder **builders; /* live builders, innermost last */
  size_t builder_count;
  size_t builder_cap;

  /* The compiler puts off collections, so these values need no root. */
  change *changes;
  size_t change_count;
  size_t change_cap;
} compiler;

static const place NO_POSITION = {0, 0, NULL};

static scheme_status status_of(bool ok) {
  return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/*
 * Doubles the capacity of an array of items of the given size, a buffer
 * from scheme__gc_temp_malloc().
 */
static bool grow(scheme_gc *gc, void **items, size_t *cap, size_t size,
                 size_t initial) {
  size_t n = *cap != 0 ? *cap * 2 : initial;
  if (n > SIZE_MAX / size)
    return false;
  void *p = scheme__gc_temp_realloc(gc, *items, n * size);
  if (p == NULL)
    return false;
  *items = p;
  *cap = n;
  return true;
}

/*
 * Zeroed memory that lives until the compilation ends, counted toward the
 * heap. The compiler puts off collections, so none moves an object here.
 */
static void *allocate(compiler *c, size_t size) {
  size_t align = sizeof(max_align_t);
  if (size > SIZE_MAX - align)
    return NULL;
  size = (size + align - 1) / align * align;
  arena_chunk *chunk = c->arena;
  if (chunk == NULL || chunk->cap - chunk->used < size) {
    /* Small at first, since most forms are, which tight limits need. */
    size_t cap = c->arena == NULL        ? 4096
                 : c->arena->cap < 32768 ? 2 * c->arena->cap
                                         : 65536;
    if (cap < size)
      cap = size;
    if (cap > SIZE_MAX - sizeof(*chunk))
      return NULL;
    chunk = scheme__gc_malloc(c->gc, sizeof(*chunk) + cap);
    if (chunk == NULL)
      return NULL;
    chunk->next = c->arena;
    chunk->used = 0;
    chunk->cap = cap;
    c->arena = chunk;
  }
  void *p = (char *)chunk->data + chunk->used;
  chunk->used += size;
  memset(p, 0, size);
  return p;
}

static scheme_status syntax_error(compiler *c, const char *message,
                                  scheme_value form, place position) {
  if (c->error != NULL) {
    scheme_value datum;
    if (scheme__syntax_to_datum(c->gc, &c->keep, form, &datum) != SCHEME_OK)
      datum = form;
    c->error->message = message;
    c->error->form = datum;
    c->error->position =
        (scheme_lexer_position){position.line, position.column};
    /* The collector waits, so the symbol needs no root here. */
    size_t len = position.file != NULL ? strlen(position.file) : 0;
    c->error->file = scheme_false();
    if (len > 0 && unicode_is_valid_utf8((const uint8_t *)position.file, len) &&
        !scheme_intern_utf8(c->gc, (const uint8_t *)position.file, len,
                            &c->error->file))
      c->error->file = scheme_false();
  }
  return SCHEME_ERROR_SYNTAX;
}

/* Where v was read according to map, if it was. */
static bool find_in(const scheme_source_map *map, scheme_value v, bool car,
                    place *p) {
  scheme_lexer_position q;
  if (map == NULL || !(car ? scheme_source_map_find_car(map, v, &q)
                           : scheme_source_map_find(map, v, &q)))
    return false;
  *p = (place){q.line, q.column, scheme_source_map_name(map)};
  return true;
}

static bool find_position(const compiler *c, scheme_value v, bool car,
                          place *p) {
  if (find_in(c->map, v, car, p))
    return true;
  for (const source_file *f = c->files; f != NULL; f = f->next) {
    if (find_in(f->map, v, car, p))
      return true;
  }
  return false;
}

/*
 * Where the car of a pair was read, or else the list or vector in it, as
 * in expansions; otherwise the fallback.
 */
static place car_position(const compiler *c, scheme_value pair,
                          place fallback) {
  place p;
  scheme_value item = scheme_car(pair);
  if (find_position(c, pair, true, &p) ||
      ((scheme_is_pair(item) || scheme_is_vector(item)) &&
       find_position(c, item, false, &p)))
    return p;
  return fallback;
}

static scheme_value second(scheme_value list) {
  return scheme_car(scheme_cdr(list));
}

static binding *lookup(lambda *scope, scheme_value name) {
  for (lambda *l = scope; l != NULL; l = l->parent) {
    for (binding *b = l->bindings; b != NULL; b = b->next) {
      if (scheme_is_eq(b->name, name))
        return b;
    }
  }
  return NULL;
}

/*
 * What an identifier refers to: a local variable or macro, or else a
 * global name, which may be a keyword or a global macro.
 */
typedef struct {
  binding *binding;
  scheme_value symbol; /* the global name */
  scheme_value env;    /* the environment it is global in */
  scheme_value macro;  /* a macro, or #f */
  int keyword;         /* a keyword, or -1 */
} denotation;

/*
 * Resolves an identifier in a scope and global environment. A renamed
 * identifier that is not bound as such refers to what its original
 * identifier refers to where the macro that inserted it was defined.
 */
static void resolve_in(const compiler *c, lambda *scope, scheme_value env,
                       scheme_value id, denotation *d) {
  for (;;) {
    binding *b = lookup(scope, id);
    if (b != NULL) {
      *d = (denotation){b, scheme_false(), env, b->macro, -1};
      return;
    }
    if (!scheme__is_renamed(id))
      break;
    const scheme__identifier *r = scheme__identifier_of(id);
    /* Scopes of finished compilations are gone. */
    scope = scheme_is_eq(r->token, c->token) ? r->scope : NULL;
    env = r->env;
    id = r->name;
  }
  *d = (denotation){NULL, id, env, scheme_false(), -1};
  for (int k = 0; k < KEY_COUNT; k++) {
    if (scheme_is_eq(id, c->symbols[k])) {
      d->keyword = k;
      return;
    }
  }
  scheme_value cell;
  if (scheme__environment_find(env, id, &cell) &&
      scheme__is_macro(scheme__cell_of(cell)->value))
    d->macro = scheme__cell_of(cell)->value;
}

static void resolve(const compiler *c, lambda *scope, scheme_value id,
                    denotation *d) {
  resolve_in(c, scope, scope->env, id, d);
}

/*
 * The keyword a form starts with, or HEAD_MACRO with *macro set for a
 * macro use; -1 for other forms.
 */
static int head_of(const compiler *c, lambda *scope, scheme_value form,
                   scheme_value *macro) {
  if (!scheme_is_pair(form) || !scheme__is_identifier(scheme_car(form)))
    return -1;
  denotation d;
  resolve(c, scope, scheme_car(form), &d);
  if (!scheme_is_false(d.macro)) {
    *macro = d.macro;
    return HEAD_MACRO;
  }
  return d.keyword;
}

static int keyword_of(const compiler *c, lambda *scope, scheme_value form) {
  scheme_value macro = scheme_false();
  int k = head_of(c, scope, form, &macro);
  return k == HEAD_MACRO ? -1 : k;
}

/* Whether an identifier is free and has the given name, such as else. */
static bool is_aux(const compiler *c, lambda *scope, scheme_value id,
                   int which) {
  if (!scheme__is_identifier(id))
    return false;
  denotation d;
  resolve(c, scope, id, &d);
  return d.binding == NULL && scheme_is_eq(d.symbol, c->symbols[which]);
}

static int keyword_index(const compiler *c, scheme_value symbol) {
  for (int k = 0; k < KEY_COUNT; k++) {
    if (scheme_is_eq(symbol, c->symbols[k]))
      return k;
  }
  return -1;
}

/* Whether the binding belongs to scope or a lambda around it. */
static bool is_visible(lambda *scope, const binding *b) {
  for (lambda *l = scope; l != NULL; l = l->parent) {
    if (l == b->owner)
      return true;
  }
  return false;
}

/*
 * Continuations copy the stack, so a variable that set! assigns lives in a
 * box: resuming a continuation must not restore its old value. Closures
 * copy captured variables, so those that are defined later need boxes, too.
 */
static bool is_boxed(const binding *b) {
  return b->assigned || (b->captured && b->defined);
}

static node *new_node(compiler *c, node_kind kind, place position,
                      size_t count) {
  node *n = allocate(c, sizeof(*n));
  if (n == NULL)
    return NULL;
  n->kind = kind;
  n->position = position;
  n->count = count;
  if (count > 0) {
    if (count > SIZE_MAX / sizeof(node *))
      return NULL;
    n->items = allocate(c, count * sizeof(node *));
    if (n->items == NULL)
      return NULL;
  }
  return n;
}

static lambda *new_lambda(compiler *c, lambda *parent, scheme_value name) {
  lambda *l = allocate(c, sizeof(*l));
  if (l == NULL)
    return NULL;
  l->parent = parent;
  l->env = parent != NULL ? parent->env : c->env;
  l->name =
      scheme__is_identifier(name) ? scheme__identifier_symbol(name) : name;
  l->next_allocated = c->lambdas;
  c->lambdas = l;
  return l;
}

static binding *add_binding(compiler *c, lambda *l, scheme_value name) {
  binding *b = allocate(c, sizeof(*b));
  if (b == NULL)
    return NULL;
  b->name = name;
  b->owner = l;
  b->slot = l->slots++;
  b->macro = scheme_false();
  b->next = l->bindings;
  l->bindings = b;
  return b;
}

static binding *add_macro_binding(compiler *c, lambda *l, scheme_value name,
                                  scheme_value macro) {
  binding *b = allocate(c, sizeof(*b));
  if (b == NULL)
    return NULL;
  b->name = name;
  b->owner = l;
  b->macro = macro;
  b->next = l->bindings;
  l->bindings = b;
  return b;
}

static bool note(compiler *c, change ch) {
  if (c->change_count == c->change_cap &&
      !grow(c->gc, (void **)&c->changes, &c->change_cap, sizeof(*c->changes),
            16))
    return false;
  c->changes[c->change_count++] = ch;
  return true;
}

static bool note_entry(compiler *c, scheme_value env, scheme_value symbol) {
  return note(c, (change){env, symbol, scheme__environment_save(env, symbol),
                          scheme_false(), scheme_false()});
}

/* scheme__environment_cell(), noted if it makes a cell. */
static bool global_cell(compiler *c, scheme_value env, scheme_value symbol,
                        scheme_value *out) {
  return scheme__environment_find(env, symbol, out) ||
         (note_entry(c, env, symbol) &&
          scheme__environment_cell(c->gc, env, symbol, out));
}

/* scheme__environment_own_cell(), noted. */
static bool own_global_cell(compiler *c, scheme_value env, scheme_value symbol,
                            scheme_value *out) {
  if (!scheme__environment_is_imported(env, symbol))
    return global_cell(c, env, symbol, out);
  return note_entry(c, env, symbol) &&
         scheme__environment_own_cell(c->gc, env, symbol, out);
}

/* scheme__environment_link(), noted. */
static bool link_global(compiler *c, scheme_value env, scheme_value symbol,
                        scheme_value cell) {
  return note_entry(c, env, symbol) &&
         scheme__environment_link(c->gc, env, symbol, cell);
}

/* scheme__environment_set_cell(), noted. */
static bool set_global(compiler *c, scheme_value cell, scheme_value value) {
  scheme__environment_entry none = {scheme_false(), scheme_false()};
  if (!note(c, (change){scheme_false(), scheme_false(), none, cell,
                        scheme__cell_of(cell)->value}))
    return false;
  scheme__environment_set_cell(c->gc, cell, value);
  return true;
}

/* Undoes the changes to global environments, the last first. */
static void undo_changes(compiler *c) {
  while (c->change_count > 0) {
    const change *ch = &c->changes[--c->change_count];
    if (scheme_is_false(ch->env))
      scheme__environment_set_cell(c->gc, ch->cell, ch->value);
    else
      scheme__environment_restore(c->gc, ch->env, ch->symbol, ch->entry);
  }
}

static scheme_status push_parse(compiler *c, parse_kind kind, scheme_value form,
                                place position, lambda *scope, node **dest,
                                scheme_value name) {
  if (c->parse_count == c->parse_cap &&
      !grow(c->gc, (void **)&c->parse_tasks, &c->parse_cap,
            sizeof(*c->parse_tasks), 64))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  c->parse_tasks[c->parse_count++] =
      (parse_task){kind, form, position, scope, dest, name};
  return SCHEME_OK;
}

typedef struct {
  scheme_gc *gc;
  scheme_value *items;
  size_t depth;
  size_t cap;
} value_stack;

/* Marks v immutable and schedules its elements, unless it is marked. */
static bool visit_constant(value_stack *st, scheme_value v) {
  if (!scheme__is_object(v) || scheme_is_immutable(v))
    return true;
  scheme_set_immutable(v);
  if (!scheme_is_pair(v) && !scheme_is_vector(v))
    return true;
  if (st->depth == st->cap &&
      !grow(st->gc, (void **)&st->items, &st->cap, sizeof(*st->items), 64))
    return false;
  st->items[st->depth++] = v;
  return true;
}

/* Makes a literal constant immutable, together with everything in it. */
static scheme_status make_immutable(scheme_gc *gc, scheme_value datum) {
  value_stack st = {gc, NULL, 0, 0};
  bool ok = visit_constant(&st, datum);
  while (ok && st.depth > 0) {
    scheme_value v = st.items[--st.depth];
    if (scheme_is_pair(v)) {
      ok = visit_constant(&st, scheme_car(v)) &&
           visit_constant(&st, scheme_cdr(v));
    } else {
      for (size_t k = 0; ok && k < scheme_vector_length(v); k++)
        ok = visit_constant(&st, scheme_vector_ref(v, k));
    }
  }
  scheme__gc_temp_free(st.items);
  return status_of(ok);
}

/*
 * Whether scope already binds name, among the bindings up to stop. The
 * search counts as work, since the bindings of a scope may be many.
 */
static bool is_bound_in(compiler *c, const lambda *scope, scheme_value name,
                        const binding *stop) {
  size_t n = 0;
  bool found = false;
  for (const binding *b = scope->bindings; !found && b != stop; b = b->next) {
    found = scheme_is_eq(b->name, name);
    n++;
  }
  scheme__budget_work(scheme__gc_budget(c->gc), n);
  return found;
}

/*
 * Creates a lambda node for the given formals and body, and schedules the
 * body for parsing.
 */
static scheme_status parse_lambda(compiler *c, lambda *scope,
                                  scheme_value formals, scheme_value body,
                                  scheme_value name, scheme_value form,
                                  place position, node **dest) {
  lambda *l = new_lambda(c, scope, name);
  node *n = new_node(c, NODE_LAMBDA, position, 0);
  if (l == NULL || n == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  n->lambda = l;

  scheme_value f = formals;
  for (; scheme_is_pair(f); f = scheme_cdr(f)) {
    scheme_value param = scheme_car(f);
    if (!scheme__is_identifier(param))
      return syntax_error(c, "parameter is not an identifier", form, position);
    if (is_bound_in(c, l, param, NULL))
      return syntax_error(c, "duplicate parameter", form, position);
    if (add_binding(c, l, param) == NULL)
      return SCHEME_ERROR_OUT_OF_MEMORY;
    l->params++;
    if (l->params > SCHEME__OPERAND_MAX)
      return SCHEME_ERROR_RESTRICTION;
  }
  if (scheme__is_identifier(f)) {
    if (is_bound_in(c, l, f, NULL))
      return syntax_error(c, "duplicate parameter", form, position);
    if (add_binding(c, l, f) == NULL)
      return SCHEME_ERROR_OUT_OF_MEMORY;
    l->rest = true;
  } else if (!scheme_is_empty_list(f)) {
    return syntax_error(c, "parameter is not an identifier", form, position);
  }
  *dest = n;
  return push_parse(c, PARSE_BODY, body, position, l, &l->body, scheme_false());
}

/*
 * Checks the shape of a definition. Sets *name, and either *value to the
 * expression, or *formals and *body for the procedure form.
 */
static scheme_status parse_definition(compiler *c, scheme_value form,
                                      place position, scheme_value *name,
                                      scheme_value *value,
                                      scheme_value *formals, scheme_value *body,
                                      bool *procedure) {
  size_t length;
  if (!scheme__list_length(form, &length) || length < 3)
    return syntax_error(c, "bad definition", form, position);
  scheme_value target = second(form);
  if (scheme__is_identifier(target)) {
    if (length != 3)
      return syntax_error(c, "bad definition", form, position);
    *name = target;
    *value = scheme_car(scheme_cdr(scheme_cdr(form)));
    *procedure = false;
    return SCHEME_OK;
  }
  if (!scheme_is_pair(target) || !scheme__is_identifier(scheme_car(target)))
    return syntax_error(c, "bad definition", form, position);
  *name = scheme_car(target);
  *formals = scheme_cdr(target);
  *body = scheme_cdr(scheme_cdr(form));
  *procedure = true;
  return SCHEME_OK;
}

static scheme_status parse_global_definition(compiler *c, const parse_task *t) {
  scheme_value name, value = scheme_false(), formals = scheme_false();
  scheme_value body = scheme_false();
  bool procedure;
  scheme_status s = parse_definition(c, t->form, t->position, &name, &value,
                                     &formals, &body, &procedure);
  if (s != SCHEME_OK)
    return s;
  scheme_value symbol = scheme__identifier_symbol(name);
  if (keyword_index(c, symbol) >= 0)
    return syntax_error(c, "cannot define a keyword", t->form, t->position);
  node *n = new_node(c, NODE_DEFINE_GLOBAL, t->position, 1);
  if (n == NULL || !own_global_cell(c, t->scope->env, symbol, &n->value))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  *t->dest = n;
  if (procedure)
    return parse_lambda(c, t->scope, formals, body, name, t->form, t->position,
                        &n->items[0]);
  scheme_value rest = scheme_cdr(scheme_cdr(t->form));
  return push_parse(c, PARSE_EXPRESSION, value,
                    car_position(c, rest, t->position), t->scope, &n->items[0],
                    name);
}

/* Schedules the elements of a list, each into its own item of n. */
static scheme_status parse_items(compiler *c, parse_kind kind,
                                 scheme_value list, lambda *scope, node *n,
                                 size_t first, place fallback) {
  /* Pushed last to first, so that they are parsed in order. */
  size_t count = 0;
  for (scheme_value l = list; scheme_is_pair(l); l = scheme_cdr(l))
    count++;
  size_t base = c->parse_count;
  for (size_t k = 0; k < count; k++) {
    scheme_status s =
        push_parse(c, kind, scheme_car(list), car_position(c, list, fallback),
                   scope, &n->items[first + k], scheme_false());
    if (s != SCHEME_OK)
      return s;
    list = scheme_cdr(list);
  }
  for (size_t i = base, j = c->parse_count; i + 1 < j; i++, j--) {
    parse_task swap = c->parse_tasks[i];
    c->parse_tasks[i] = c->parse_tasks[j - 1];
    c->parse_tasks[j - 1] = swap;
  }
  return SCHEME_OK;
}

static scheme_status parse_variable(compiler *c, const parse_task *t) {
  denotation d;
  resolve(c, t->scope, t->form, &d);
  if (d.keyword >= 0 || !scheme_is_false(d.macro))
    return syntax_error(c, "keyword used as an expression", t->form,
                        t->position);
  if (d.binding != NULL) {
    if (!is_visible(t->scope, d.binding))
      return syntax_error(c, "identifier used out of its scope", t->form,
                          t->position);
    node *n = new_node(c, NODE_LOCAL, t->position, 0);
    if (n == NULL)
      return SCHEME_ERROR_OUT_OF_MEMORY;
    n->binding = d.binding;
    *t->dest = n;
    return SCHEME_OK;
  }
  node *n = new_node(c, NODE_GLOBAL, t->position, 0);
  if (n == NULL || !global_cell(c, d.env, d.symbol, &n->value))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  *t->dest = n;
  return SCHEME_OK;
}

static scheme_status parse_assignment(compiler *c, const parse_task *t) {
  size_t length;
  if (!scheme__list_length(t->form, &length) || length != 3 ||
      !scheme__is_identifier(second(t->form)))
    return syntax_error(c, "bad assignment", t->form, t->position);
  denotation d;
  resolve(c, t->scope, second(t->form), &d);
  if (d.keyword >= 0 || !scheme_is_false(d.macro))
    return syntax_error(c, "cannot assign a keyword", t->form, t->position);
  node *n;
  if (d.binding != NULL) {
    if (!is_visible(t->scope, d.binding))
      return syntax_error(c, "identifier used out of its scope", t->form,
                          t->position);
    n = new_node(c, NODE_SET_LOCAL, t->position, 1);
    if (n == NULL)
      return SCHEME_ERROR_OUT_OF_MEMORY;
    n->binding = d.binding;
    d.binding->assigned = true;
  } else {
    if (scheme__environment_is_imported(d.env, d.symbol))
      return syntax_error(c, "cannot assign an imported variable", t->form,
                          t->position);
    n = new_node(c, NODE_SET_GLOBAL, t->position, 1);
    if (n == NULL || !global_cell(c, d.env, d.symbol, &n->value))
      return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  *t->dest = n;
  scheme_value rest = scheme_cdr(scheme_cdr(t->form));
  return push_parse(c, PARSE_EXPRESSION, scheme_car(rest),
                    car_position(c, rest, t->position), t->scope, &n->items[0],
                    scheme_false());
}

/* Building forms. Whatever they consist of must be reachable. */

static scheme_status keep(compiler *c, scheme_value v) {
  return status_of(scheme__rooted_push(&c->keep, v));
}

static scheme_status kcons(compiler *c, scheme_value a, scheme_value d,
                           scheme_value *out) {
  if (!scheme_make_pair(c->gc, a, d, out))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  return keep(c, *out);
}

/* A list of n items ending in tail. */
static scheme_status klist_tail(compiler *c, scheme_value *out, size_t n,
                                const scheme_value *items, scheme_value tail) {
  scheme_status s = SCHEME_OK;
  for (size_t k = n; s == SCHEME_OK && k-- > 0;)
    s = kcons(c, items[k], tail, &tail);
  *out = tail;
  return s;
}

#define ITEMS(...)                                                             \
  (const scheme_value[]) { __VA_ARGS__ }
#define COUNT(...) (sizeof(ITEMS(__VA_ARGS__)) / sizeof(scheme_value))
#define LIST(c, out, ...)                                                      \
  klist_tail(c, out, COUNT(__VA_ARGS__), ITEMS(__VA_ARGS__),                   \
             scheme_empty_list())
#define LIST_TAIL(c, out, tail, ...)                                           \
  klist_tail(c, out, COUNT(__VA_ARGS__), ITEMS(__VA_ARGS__), tail)

/*
 * An identifier for a name of the standard environment that the program
 * cannot shadow or redefine. Each is a new identifier, so that it can name
 * a temporary variable, too.
 */
static scheme_status core_named(compiler *c, const char *name,
                                scheme_value *out) {
  scheme_value symbol;
  if (!scheme_intern_utf8(c->gc, (const uint8_t *)name, strlen(name),
                          &symbol) ||
      !scheme__make_identifier(c->gc, symbol, c->system, scheme_false(), NULL,
                               out))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  return keep(c, *out);
}

static scheme_status core(compiler *c, int which, scheme_value *out) {
  return core_named(c, SYMBOLS[which], out);
}

/* (if #f #f), which yields the unspecified value. */
static scheme_status unspecified_form(compiler *c, scheme_value *out) {
  scheme_value if_id;
  scheme_status s = core(c, KEY_IF, &if_id);
  return s != SCHEME_OK ? s
                        : LIST(c, out, if_id, scheme_false(), scheme_false());
}

/*
 * The elements of a proper list in an array from scheme__gc_temp_malloc().
 */
static scheme_status list_items(compiler *c, scheme_value list,
                                scheme_value **out, size_t *count) {
  size_t n;
  if (!scheme__list_length(list, &n))
    return SCHEME_ERROR_SYNTAX;
  if (n > SIZE_MAX / sizeof(scheme_value))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme_value *items =
      scheme__gc_temp_malloc(c->gc, (n > 0 ? n : 1) * sizeof(*items));
  if (items == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  for (size_t k = 0; k < n; k++, list = scheme_cdr(list))
    items[k] = scheme_car(list);
  *out = items;
  *count = n;
  return SCHEME_OK;
}

/* The variables and values of bindings ((variable value) ...). */
static scheme_status split_bindings(compiler *c, const parse_task *t,
                                    scheme_value bindings, const char *message,
                                    scheme_value *vars, scheme_value *inits) {
  scheme_value *items;
  size_t n;
  scheme_status s = list_items(c, bindings, &items, &n);
  if (s == SCHEME_ERROR_SYNTAX)
    return syntax_error(c, message, t->form, t->position);
  if (s != SCHEME_OK)
    return s;
  *vars = *inits = scheme_empty_list();
  for (size_t k = n; s == SCHEME_OK && k-- > 0;) {
    size_t m;
    scheme_value b = items[k];
    if (!scheme__list_length(b, &m) || m != 2 ||
        !scheme__is_identifier(scheme_car(b))) {
      s = syntax_error(c, message, b, car_position(c, b, t->position));
      break;
    }
    s = kcons(c, scheme_car(b), *vars, vars);
    if (s == SCHEME_OK)
      s = kcons(c, second(b), *inits, inits);
  }
  scheme__gc_temp_free(items);
  return s;
}

/* (let bindings body ...) and (let name bindings body ...). */
static scheme_status rewrite_let(compiler *c, const parse_task *t,
                                 scheme_value *out) {
  size_t length;
  if (!scheme__list_length(t->form, &length) || length < 3)
    return syntax_error(c, "bad let", t->form, t->position);
  scheme_value rest = scheme_cdr(t->form), name = scheme_false();
  if (scheme__is_identifier(scheme_car(rest))) {
    if (length < 4)
      return syntax_error(c, "bad let", t->form, t->position);
    name = scheme_car(rest);
    rest = scheme_cdr(rest);
  }
  scheme_value vars, inits, lambda_id, fn;
  scheme_status s =
      split_bindings(c, t, scheme_car(rest), "bad let", &vars, &inits);
  if (s == SCHEME_OK)
    s = core(c, KEY_LAMBDA, &lambda_id);
  if (s == SCHEME_OK)
    s = LIST_TAIL(c, &fn, scheme_cdr(rest), lambda_id, vars);
  if (s != SCHEME_OK || scheme_is_false(name))
    return s != SCHEME_OK ? s : kcons(c, fn, inits, out);
  /*
   * (let ((temp init) ...)
   *   (letrec ((name (lambda vars body ...))) (name temp ...)))
   * The call of name is in sight, so that it may become a loop.
   */
  scheme_value letrec_id, let_id, binding, call, *items = NULL;
  scheme_value temps = scheme_empty_list(), bindings = scheme_empty_list();
  size_t n = 0;
  s = core(c, KEY_LETREC, &letrec_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_LET, &let_id);
  if (s == SCHEME_OK)
    s = list_items(c, inits, &items, &n);
  for (size_t k = n; s == SCHEME_OK && k-- > 0;) {
    scheme_value temp, pair;
    s = core_named(c, "temp", &temp);
    if (s == SCHEME_OK)
      s = kcons(c, temp, temps, &temps);
    if (s == SCHEME_OK)
      s = LIST(c, &pair, temp, items[k]);
    if (s == SCHEME_OK)
      s = kcons(c, pair, bindings, &bindings);
  }
  scheme__gc_temp_free(items);
  if (s == SCHEME_OK)
    s = kcons(c, name, temps, &call);
  if (s == SCHEME_OK)
    s = LIST(c, &binding, name, fn);
  if (s == SCHEME_OK)
    s = LIST(c, &binding, binding);
  if (s == SCHEME_OK)
    s = LIST(c, &call, letrec_id, binding, call);
  return s != SCHEME_OK ? s : LIST(c, out, let_id, bindings, call);
}

static scheme_status rewrite_let_star(compiler *c, const parse_task *t,
                                      scheme_value *out) {
  size_t length, n;
  if (!scheme__list_length(t->form, &length) || length < 3 ||
      !scheme__list_length(second(t->form), &n))
    return syntax_error(c, "bad let*", t->form, t->position);
  scheme_value bindings = second(t->form);
  scheme_value body = scheme_cdr(scheme_cdr(t->form));
  scheme_value let_id, let_star_id, first, inner;
  scheme_status s = core(c, KEY_LET, &let_id);
  if (s != SCHEME_OK || n == 0)
    return s != SCHEME_OK
               ? s
               : LIST_TAIL(c, out, body, let_id, scheme_empty_list());
  s = core(c, KEY_LET_STAR, &let_star_id);
  if (s == SCHEME_OK)
    s = LIST_TAIL(c, &inner, body, let_star_id, scheme_cdr(bindings));
  if (s == SCHEME_OK)
    s = LIST(c, &first, scheme_car(bindings));
  return s != SCHEME_OK ? s : LIST(c, out, let_id, first, inner);
}

/* ((lambda () (define variable value) ... (let () body ...))) */
static scheme_status rewrite_letrec(compiler *c, const parse_task *t,
                                    scheme_value *out) {
  size_t length;
  if (!scheme__list_length(t->form, &length) || length < 3)
    return syntax_error(c, "bad letrec", t->form, t->position);
  scheme_value vars, inits, define_id, lambda_id, let_id, body;
  scheme_status s =
      split_bindings(c, t, second(t->form), "bad letrec", &vars, &inits);
  if (s == SCHEME_OK)
    s = core(c, KEY_DEFINE, &define_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_LAMBDA, &lambda_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_LET, &let_id);
  if (s == SCHEME_OK)
    s = LIST_TAIL(c, &body, scheme_cdr(scheme_cdr(t->form)), let_id,
                  scheme_empty_list());
  if (s == SCHEME_OK)
    s = LIST(c, &body, body);
  scheme_value *defs = NULL;
  size_t n = 0;
  if (s == SCHEME_OK)
    s = list_items(c, vars, &defs, &n);
  for (size_t k = 0; s == SCHEME_OK && k < n; k++, inits = scheme_cdr(inits))
    s = LIST(c, &defs[k], define_id, defs[k], scheme_car(inits));
  if (s == SCHEME_OK)
    s = klist_tail(c, &body, n, defs, body);
  scheme__gc_temp_free(defs);
  if (s == SCHEME_OK)
    s = LIST_TAIL(c, &body, body, lambda_id, scheme_empty_list());
  return s != SCHEME_OK ? s : LIST(c, out, body);
}

/* (let ((temp value)) (if temp (receiver temp) otherwise)) */
static scheme_status arrow_form(compiler *c, scheme_value value,
                                scheme_value receiver, scheme_value otherwise,
                                scheme_value *out) {
  scheme_value temp, let_id, if_id, call, binding;
  scheme_status s = core_named(c, "temp", &temp);
  if (s == SCHEME_OK)
    s = core(c, KEY_LET, &let_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_IF, &if_id);
  if (s == SCHEME_OK)
    s = LIST(c, &call, receiver, temp);
  if (s == SCHEME_OK)
    s = LIST(c, &call, if_id, temp, call, otherwise);
  if (s == SCHEME_OK)
    s = LIST(c, &binding, temp, value);
  if (s == SCHEME_OK)
    s = LIST(c, &binding, binding);
  return s != SCHEME_OK ? s : LIST(c, out, let_id, binding, call);
}

static scheme_status rewrite_cond(compiler *c, const parse_task *t,
                                  scheme_value *out) {
  scheme_value *clauses, result, if_id, begin_id, or_id;
  size_t n;
  scheme_status s = list_items(c, scheme_cdr(t->form), &clauses, &n);
  if (s == SCHEME_ERROR_SYNTAX || (s == SCHEME_OK && n == 0)) {
    if (s == SCHEME_OK)
      scheme__gc_temp_free(clauses);
    return syntax_error(c, "bad cond", t->form, t->position);
  }
  if (s != SCHEME_OK)
    return s;
  s = unspecified_form(c, &result);
  if (s == SCHEME_OK)
    s = core(c, KEY_IF, &if_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_BEGIN, &begin_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_OR, &or_id);
  for (size_t k = n; s == SCHEME_OK && k-- > 0;) {
    scheme_value clause = clauses[k], body;
    size_t m;
    if (!scheme__list_length(clause, &m) || m == 0) {
      s = syntax_error(c, "bad cond clause", clause, t->position);
      break;
    }
    scheme_value test = scheme_car(clause);
    if (is_aux(c, t->scope, test, SYM_ELSE)) {
      if (k + 1 != n || m < 2)
        s = syntax_error(c, "bad cond clause", clause, t->position);
      else
        s = kcons(c, begin_id, scheme_cdr(clause), &result);
    } else if (m >= 2 && is_aux(c, t->scope, second(clause), SYM_ARROW)) {
      if (m != 3)
        s = syntax_error(c, "bad cond clause", clause, t->position);
      else
        s = arrow_form(c, test, second(scheme_cdr(clause)), result, &result);
    } else if (m == 1) {
      s = LIST(c, &result, or_id, test, result);
    } else {
      s = kcons(c, begin_id, scheme_cdr(clause), &body);
      if (s == SCHEME_OK)
        s = LIST(c, &result, if_id, test, body, result);
    }
  }
  scheme__gc_temp_free(clauses);
  if (s == SCHEME_OK)
    *out = result;
  return s;
}

static scheme_status rewrite_case(compiler *c, const parse_task *t,
                                  scheme_value *out) {
  size_t length;
  if (!scheme__list_length(t->form, &length) || length < 2)
    return syntax_error(c, "bad case", t->form, t->position);
  scheme_value *clauses, result, key, if_id, begin_id, quote_id, memv_id;
  size_t n;
  scheme_status s =
      list_items(c, scheme_cdr(scheme_cdr(t->form)), &clauses, &n);
  if (s != SCHEME_OK)
    return s;
  s = unspecified_form(c, &result);
  if (s == SCHEME_OK)
    s = core_named(c, "key", &key);
  if (s == SCHEME_OK)
    s = core(c, KEY_IF, &if_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_BEGIN, &begin_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_QUOTE, &quote_id);
  if (s == SCHEME_OK)
    s = core_named(c, "memv", &memv_id);
  for (size_t k = n; s == SCHEME_OK && k-- > 0;) {
    scheme_value clause = clauses[k], action, test;
    size_t m, d;
    if (!scheme__list_length(clause, &m) || m < 2) {
      s = syntax_error(c, "bad case clause", clause, t->position);
      break;
    }
    bool is_else = is_aux(c, t->scope, scheme_car(clause), SYM_ELSE);
    if ((is_else && k + 1 != n) ||
        (!is_else && !scheme__list_length(scheme_car(clause), &d))) {
      s = syntax_error(c, "bad case clause", clause, t->position);
      break;
    }
    if (m == 3 && is_aux(c, t->scope, second(clause), SYM_ARROW))
      s = LIST(c, &action, second(scheme_cdr(clause)), key);
    else
      s = kcons(c, begin_id, scheme_cdr(clause), &action);
    if (s != SCHEME_OK || is_else) {
      result = action;
      continue;
    }
    s = LIST(c, &test, quote_id, scheme_car(clause));
    if (s == SCHEME_OK)
      s = LIST(c, &test, memv_id, key, test);
    if (s == SCHEME_OK)
      s = LIST(c, &result, if_id, test, action, result);
  }
  scheme__gc_temp_free(clauses);
  /* (let ((key value)) clauses ...) */
  scheme_value let_id, binding;
  if (s == SCHEME_OK)
    s = core(c, KEY_LET, &let_id);
  if (s == SCHEME_OK)
    s = LIST(c, &binding, key, second(t->form));
  if (s == SCHEME_OK)
    s = LIST(c, &binding, binding);
  return s != SCHEME_OK ? s : LIST(c, out, let_id, binding, result);
}

/* and, or, when and unless. */
static scheme_status rewrite_logic(compiler *c, const parse_task *t,
                                   int keyword, scheme_value *out) {
  size_t length;
  if (!scheme__list_length(t->form, &length) ||
      ((keyword == KEY_WHEN || keyword == KEY_UNLESS) && length < 3))
    return syntax_error(c,
                        keyword == KEY_AND  ? "bad and"
                        : keyword == KEY_OR ? "bad or"
                                            : "bad conditional",
                        t->form, t->position);
  scheme_value args = scheme_cdr(t->form), if_id, rest, body;
  scheme_status s = core(c, KEY_IF, &if_id);
  if (s != SCHEME_OK)
    return s;
  if (keyword == KEY_WHEN || keyword == KEY_UNLESS) {
    scheme_value begin_id, none;
    s = core(c, KEY_BEGIN, &begin_id);
    if (s == SCHEME_OK)
      s = kcons(c, begin_id, scheme_cdr(args), &body);
    if (s == SCHEME_OK && keyword == KEY_WHEN)
      return LIST(c, out, if_id, scheme_car(args), body);
    if (s == SCHEME_OK)
      s = unspecified_form(c, &none);
    return s != SCHEME_OK ? s
                          : LIST(c, out, if_id, scheme_car(args), none, body);
  }
  if (length == 1) {
    *out = scheme_make_boolean(keyword == KEY_AND);
    return SCHEME_OK;
  }
  if (length == 2) {
    *out = scheme_car(args);
    return SCHEME_OK;
  }
  s = core(c, keyword, &rest);
  if (s == SCHEME_OK)
    s = kcons(c, rest, scheme_cdr(args), &rest);
  if (s != SCHEME_OK)
    return s;
  if (keyword == KEY_AND)
    return LIST(c, out, if_id, scheme_car(args), rest, scheme_false());
  /* (let ((temp first)) (if temp temp (or rest ...))) */
  scheme_value temp, let_id, binding;
  s = core_named(c, "temp", &temp);
  if (s == SCHEME_OK)
    s = core(c, KEY_LET, &let_id);
  if (s == SCHEME_OK)
    s = LIST(c, &body, if_id, temp, temp, rest);
  if (s == SCHEME_OK)
    s = LIST(c, &binding, temp, scheme_car(args));
  if (s == SCHEME_OK)
    s = LIST(c, &binding, binding);
  return s != SCHEME_OK ? s : LIST(c, out, let_id, binding, body);
}

/*
 * (do ((var init step) ...) (test result ...) command ...) becomes
 * (let loop ((var init) ...)
 *   (if test (begin (if #f #f) result ...)
 *       (begin command ... (loop step ...))))
 */
static scheme_status rewrite_do(compiler *c, const parse_task *t,
                                scheme_value *out) {
  size_t length, m;
  if (!scheme__list_length(t->form, &length) || length < 3 ||
      !scheme__list_length(second(t->form), &m) ||
      !scheme__list_length(second(scheme_cdr(t->form)), &m) || m == 0)
    return syntax_error(c, "bad do", t->form, t->position);
  scheme_value *specs;
  size_t n;
  scheme_status s = list_items(c, second(t->form), &specs, &n);
  if (s != SCHEME_OK)
    return s;
  scheme_value loop, bindings = scheme_empty_list();
  scheme_value steps = scheme_empty_list();
  s = core_named(c, "loop", &loop);
  for (size_t k = n; s == SCHEME_OK && k-- > 0;) {
    scheme_value spec = specs[k], binding;
    if (!scheme__list_length(spec, &m) || m < 2 || m > 3 ||
        !scheme__is_identifier(scheme_car(spec))) {
      s = syntax_error(c, "bad do", spec, t->position);
      break;
    }
    scheme_value step = m == 3 ? second(scheme_cdr(spec)) : scheme_car(spec);
    s = LIST(c, &binding, scheme_car(spec), second(spec));
    if (s == SCHEME_OK)
      s = kcons(c, binding, bindings, &bindings);
    if (s == SCHEME_OK)
      s = kcons(c, step, steps, &steps);
  }
  scheme__gc_temp_free(specs);
  scheme_value exit = second(scheme_cdr(t->form));
  scheme_value commands = scheme_cdr(scheme_cdr(scheme_cdr(t->form)));
  scheme_value if_id, begin_id, let_id, none, done, again, *cmds = NULL;
  if (s == SCHEME_OK)
    s = core(c, KEY_IF, &if_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_BEGIN, &begin_id);
  if (s == SCHEME_OK)
    s = core(c, KEY_LET, &let_id);
  if (s == SCHEME_OK)
    s = unspecified_form(c, &none);
  if (s == SCHEME_OK)
    s = LIST_TAIL(c, &done, scheme_cdr(exit), begin_id, none);
  if (s == SCHEME_OK)
    s = kcons(c, loop, steps, &again);
  if (s == SCHEME_OK)
    s = LIST(c, &again, again);
  if (s == SCHEME_OK)
    s = list_items(c, commands, &cmds, &n);
  if (s == SCHEME_OK)
    s = klist_tail(c, &again, n, cmds, again);
  scheme__gc_temp_free(cmds);
  if (s == SCHEME_OK)
    s = kcons(c, begin_id, again, &again);
  if (s == SCHEME_OK)
    s = LIST(c, &again, if_id, scheme_car(exit), done, again);
  return s != SCHEME_OK ? s : LIST(c, out, let_id, loop, bindings, again);
}

typedef enum { QQ_EXPAND, QQ_CONS, QQ_APPEND, QQ_LIST, QQ_VECTOR } qq_kind;

typedef struct {
  qq_kind kind;
  scheme_value x;
  size_t depth;
} qq_task;

typedef struct {
  compiler *c;
  lambda *scope;
  qq_task *tasks;
  size_t count;
  size_t cap;
  scheme__rooted values;
  scheme_value quote_id;
} quasi;

static bool push_qq(quasi *q, qq_kind kind, scheme_value x, size_t depth) {
  if (q->count == q->cap &&
      !grow(q->c->gc, (void **)&q->tasks, &q->cap, sizeof(*q->tasks), 32))
    return false;
  q->tasks[q->count++] = (qq_task){kind, x, depth};
  return true;
}

static bool is_quoted(const quasi *q, scheme_value v) {
  return scheme_is_pair(v) && scheme_is_eq(scheme_car(v), q->quote_id);
}

/* Whether form is (keyword x) for the keyword or auxiliary name. */
static bool is_tagged(const quasi *q, scheme_value form, int which) {
  size_t n;
  if (!scheme_is_pair(form) || !scheme__list_length(form, &n) || n != 2)
    return false;
  scheme_value head = scheme_car(form);
  if (which < KEY_COUNT)
    return keyword_of(q->c, q->scope, form) == which;
  return is_aux(q->c, q->scope, head, which);
}

static scheme_status qq_push_value(quasi *q, scheme_value v) {
  return status_of(scheme__rooted_push(&q->values, v));
}

static scheme_value qq_pop(quasi *q) {
  return q->values.root.values[--q->values.root.count];
}

/* A form that yields x as a constant. */
static scheme_status qq_quote(quasi *q, scheme_value x, scheme_value *out) {
  return LIST(q->c, out, q->quote_id, x);
}

static scheme_status qq_step(quasi *q, qq_task t) {
  compiler *c = q->c;
  scheme_value x = t.x, form, a, d, id;
  scheme_status s = SCHEME_OK;
  switch (t.kind) {
  case QQ_CONS:
    d = qq_pop(q);
    a = qq_pop(q);
    if (is_quoted(q, a) && is_quoted(q, d)) {
      s = kcons(c, second(a), second(d), &form);
      if (s == SCHEME_OK)
        s = qq_quote(q, form, &form);
    } else {
      s = core_named(c, "cons", &id);
      if (s == SCHEME_OK)
        s = LIST(c, &form, id, a, d);
    }
    return s != SCHEME_OK ? s : qq_push_value(q, form);
  case QQ_APPEND:
    d = qq_pop(q);
    if (is_quoted(q, d) && scheme_is_empty_list(second(d)))
      return qq_push_value(q, x);
    s = core_named(c, "append", &id);
    if (s == SCHEME_OK)
      s = LIST(c, &form, id, x, d);
    return s != SCHEME_OK ? s : qq_push_value(q, form);
  case QQ_LIST:
    a = qq_pop(q);
    if (is_quoted(q, a)) {
      s = LIST(c, &form, x, second(a));
      if (s == SCHEME_OK)
        s = qq_quote(q, form, &form);
    } else {
      s = core_named(c, "list", &id);
      if (s == SCHEME_OK)
        s = qq_quote(q, x, &d);
      if (s == SCHEME_OK)
        s = LIST(c, &form, id, d, a);
    }
    return s != SCHEME_OK ? s : qq_push_value(q, form);
  case QQ_VECTOR:
    a = qq_pop(q);
    if (is_quoted(q, a)) {
      scheme_value list = second(a);
      size_t n = 0;
      for (scheme_value l = list; scheme_is_pair(l); l = scheme_cdr(l))
        n++;
      if (!scheme_make_vector(c->gc, n, scheme_false(), &form))
        return SCHEME_ERROR_OUT_OF_MEMORY;
      for (size_t k = 0; k < n; k++, list = scheme_cdr(list))
        scheme_vector_set(c->gc, form, k, scheme_car(list));
      s = keep(c, form);
      if (s == SCHEME_OK)
        s = qq_quote(q, form, &form);
    } else {
      s = core_named(c, "list->vector", &id);
      if (s == SCHEME_OK)
        s = LIST(c, &form, id, a);
    }
    return s != SCHEME_OK ? s : qq_push_value(q, form);
  case QQ_EXPAND:
    break;
  }
  if (scheme_is_vector(x) && scheme_vector_length(x) > 0) {
    scheme_value list = scheme_empty_list();
    for (size_t k = scheme_vector_length(x); s == SCHEME_OK && k-- > 0;)
      s = kcons(c, scheme_vector_ref(x, k), list, &list);
    if (s == SCHEME_OK && !(push_qq(q, QQ_VECTOR, x, t.depth) &&
                            push_qq(q, QQ_EXPAND, list, t.depth)))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
    return s;
  }
  if (!scheme_is_pair(x)) {
    s = qq_quote(q, x, &form);
    return s != SCHEME_OK ? s : qq_push_value(q, form);
  }
  bool ok;
  scheme_value head = scheme_car(x);
  if (is_tagged(q, x, SYM_UNQUOTE)) {
    if (t.depth == 1)
      return qq_push_value(q, second(x));
    ok = push_qq(q, QQ_LIST, c->symbols[SYM_UNQUOTE], 0) &&
         push_qq(q, QQ_EXPAND, second(x), t.depth - 1);
  } else if (is_tagged(q, x, KEY_QUASIQUOTE)) {
    ok = push_qq(q, QQ_LIST, c->symbols[KEY_QUASIQUOTE], 0) &&
         push_qq(q, QQ_EXPAND, second(x), t.depth + 1);
  } else if (is_tagged(q, head, SYM_UNQUOTE_SPLICING)) {
    if (t.depth == 1) {
      ok = push_qq(q, QQ_APPEND, second(head), 0) &&
           push_qq(q, QQ_EXPAND, scheme_cdr(x), t.depth);
    } else {
      ok = push_qq(q, QQ_CONS, x, 0) &&
           push_qq(q, QQ_EXPAND, scheme_cdr(x), t.depth) &&
           push_qq(q, QQ_LIST, c->symbols[SYM_UNQUOTE_SPLICING], 0) &&
           push_qq(q, QQ_EXPAND, second(head), t.depth - 1);
    }
  } else {
    ok = push_qq(q, QQ_CONS, x, 0) &&
         push_qq(q, QQ_EXPAND, scheme_cdr(x), t.depth) &&
         push_qq(q, QQ_EXPAND, head, t.depth);
  }
  return status_of(ok);
}

static scheme_status rewrite_quasiquote(compiler *c, const parse_task *t,
                                        scheme_value *out) {
  size_t length;
  bool acyclic = false;
  scheme_status s = scheme__check_acyclic(c->gc, t->form, &acyclic);
  if (s != SCHEME_OK)
    return s;
  if (!acyclic || !scheme__list_length(t->form, &length) || length != 2)
    return syntax_error(c, "bad quasiquotation", t->form, t->position);
  quasi q = {
      c, t->scope, NULL, 0, 0, {c->gc, {NULL, 0, NULL}, 0}, scheme_false()};
  scheme__rooted_init(c->gc, &q.values);
  s = core(c, KEY_QUOTE, &q.quote_id);
  if (s == SCHEME_OK && !push_qq(&q, QQ_EXPAND, second(t->form), 1))
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  scheme__budget *budget = scheme__gc_budget(c->gc);
  while (s == SCHEME_OK && q.count > 0) {
    scheme__budget_work(budget, 1);
    qq_task task = q.tasks[--q.count];
    s = qq_step(&q, task);
  }
  if (s == SCHEME_OK)
    s = keep(c, *out = q.values.root.values[0]);
  scheme__gc_temp_free(q.tasks);
  scheme__rooted_release(c->gc, &q.values);
  return s;
}

/* Files, features and libraries. */

const char *const scheme__features[] = {"r7rs",          "exact-closed",
                                        "exact-complex", "ieee-float",
                                        "full-unicode",  "ratios"};

const size_t scheme__feature_count =
    sizeof(scheme__features) / sizeof(scheme__features[0]);

/* Fails with a message made like printf(), for messages with names. */
static scheme_status syntax_error_text(compiler *c, scheme_value form,
                                       place position, const char *format,
                                       ...) {
  scheme_status s = syntax_error(c, "", form, position);
  if (c->error != NULL) {
    va_list ap;
    va_start(ap, format);
    vsnprintf(c->error->text, sizeof(c->error->text), format, ap);
    va_end(ap);
    c->error->message = c->error->text;
  }
  return s;
}

static bool has_name(scheme_value v, const char *name) {
  if (!scheme__is_identifier(v))
    return false;
  size_t len;
  const uint8_t *s =
      scheme_symbol_name_utf8(scheme__identifier_symbol(v), &len);
  return len == strlen(name) && memcmp(s, name, len) == 0;
}

/* The name of the file a form was read from, or NULL if unknown. */
static const char *origin_of(const compiler *c, scheme_value form) {
  scheme_lexer_position p;
  for (const source_file *f = c->files; f != NULL; f = f->next) {
    if (scheme_source_map_find(f->map, form, &p))
      return scheme_source_map_name(f->map);
  }
  return c->map != NULL ? scheme_source_map_name(c->map) : NULL;
}

/* A malloc'd path of name in the directory of the file origin. */
static char *relative_path(const char *origin, const char *name) {
  size_t dir = 0;
  if (name[0] != '/' && origin != NULL) {
    const char *slash = strrchr(origin, '/');
    if (slash != NULL)
      dir = (size_t)(slash - origin) + 1;
  }
  size_t n = strlen(name);
  char *path = malloc(dir + n + 1);
  if (path == NULL)
    return NULL;
  if (dir > 0)
    memcpy(path, origin, dir);
  memcpy(path + dir, name, n + 1);
  return path;
}

/*
 * A string as a C string from scheme__gc_temp_malloc(); *out is NULL if it
 * holds a NUL.
 */
static scheme_status c_string(compiler *c, scheme_value string, char **out) {
  size_t len = scheme_string_utf8_length(string);
  char *s = scheme__gc_temp_malloc(c->gc, len + 1);
  if (s == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme_string_to_utf8(string, (uint8_t *)s);
  s[len] = '\0';
  if (strlen(s) != len) {
    scheme__gc_temp_free(s);
    s = NULL;
  }
  *out = s;
  return SCHEME_OK;
}

/* The bytes of a file, from scheme__gc_temp_malloc(). */
static bool slurp(scheme_gc *gc, FILE *f, uint8_t **out, size_t *len) {
  size_t n = 0, cap = 0;
  uint8_t *text = NULL;
  for (;;) {
    if (n == cap && !grow(gc, (void **)&text, &cap, 1, 4096)) {
      scheme__gc_temp_free(text);
      return false;
    }
    size_t got = fread(text + n, 1, cap - n, f);
    n += got;
    if (got == 0)
      break;
  }
  *out = text;
  *len = n;
  return true;
}

/*
 * Reads the data of a file into a list that stays in keep. form is what
 * asks for the file, for errors.
 */
static scheme_status read_file(compiler *c, const char *path, bool fold_case,
                               scheme_value form, place position,
                               scheme_value *out) {
  if (!(scheme__gc_capabilities(c->gc) & SCHEME__CAPABILITY_FILES))
    return syntax_error_text(c, form, position, "file access is not permitted");
  FILE *f = fopen(path, "rb");
  if (f == NULL)
    return syntax_error_text(c, form, position, "cannot open file \"%s\"",
                             path);
  uint8_t *text;
  size_t len;
  bool ok = slurp(c->gc, f, &text, &len);
  bool failed = ok && ferror(f);
  fclose(f);
  if (!ok)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  if (failed) {
    scheme__gc_temp_free(text);
    return syntax_error_text(c, form, position, "cannot read file \"%s\"",
                             path);
  }
  scheme_value port;
  scheme_status s = scheme_open_input_utf8(c->gc, text, len, &port);
  scheme__gc_temp_free(text);
  if (s == SCHEME_OK && fold_case)
    s = scheme__port_fold_case(c->gc, port);
  if (s != SCHEME_OK)
    return s;
  source_file *file = malloc(sizeof(*file));
  scheme_source_map *map = scheme_source_map_new(c->gc);
  if (file == NULL || map == NULL || !scheme_source_map_set_name(map, path)) {
    free(file);
    scheme_source_map_free(map);
    return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  file->map = map;
  file->next = c->files;
  c->files = file;

  SCHEME_GC_PROTECT(c->gc, port);
  size_t start = c->keep.root.count;
  for (;;) {
    scheme_value datum;
    scheme_read_error error;
    s = scheme_read(c->gc, port, map, &datum, &error);
    if (s == SCHEME_ERROR_READ)
      s = syntax_error_text(c, form, position, "%s:%u:%u: %s", path,
                            (unsigned)error.position.line,
                            (unsigned)error.position.column,
                            scheme_read_error_message(&error));
    if (s != SCHEME_OK || scheme_is_eof(datum))
      break;
    s = keep(c, datum);
    if (s != SCHEME_OK)
      break;
  }
  SCHEME_GC_UNPROTECT(c->gc, port);
  size_t n = c->keep.root.count - start;
  scheme_value *items =
      s == SCHEME_OK
          ? scheme__gc_temp_malloc(c->gc, (n > 0 ? n : 1) * sizeof(*items))
          : NULL;
  if (s == SCHEME_OK && items == NULL)
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  if (s == SCHEME_OK) {
    memcpy(items, &c->keep.root.values[start], n * sizeof(*items));
    s = klist_tail(c, out, n, items, scheme_empty_list());
  }
  scheme__gc_temp_free(items);
  return s;
}

/* The data of the files that strings name, in one list. */
static scheme_status read_files(compiler *c, scheme_value form,
                                scheme_value names, bool fold_case,
                                place position, scheme_value *out) {
  const char *origin = origin_of(c, form);
  scheme_value *files;
  size_t n;
  scheme_status s = list_items(c, names, &files, &n);
  if (s == SCHEME_ERROR_SYNTAX || (s == SCHEME_OK && n == 0)) {
    if (s == SCHEME_OK)
      scheme__gc_temp_free(files);
    return syntax_error(c, "bad include", form, position);
  }
  if (s != SCHEME_OK)
    return s;
  /* Each file's data go before what the later files give. */
  scheme_value all = scheme_empty_list();
  for (size_t k = n; s == SCHEME_OK && k-- > 0;) {
    char *name = NULL, *path = NULL;
    if (scheme_is_string(files[k]))
      s = c_string(c, files[k], &name);
    if (s == SCHEME_OK && name == NULL)
      s = syntax_error(c, "bad file name", files[k], position);
    if (s == SCHEME_OK) {
      path = relative_path(origin, name);
      if (path == NULL)
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    }
    scheme_value data, *items = NULL;
    size_t m = 0;
    if (s == SCHEME_OK)
      s = read_file(c, path, fold_case, form, position, &data);
    if (s == SCHEME_OK)
      s = list_items(c, data, &items, &m);
    if (s == SCHEME_OK)
      s = klist_tail(c, &all, m, items, all);
    scheme__gc_temp_free(items);
    free(path);
    scheme__gc_temp_free(name);
  }
  scheme__gc_temp_free(files);
  if (s == SCHEME_OK)
    *out = all;
  return s;
}

/* (include "file" ...) becomes (begin data ...). */
static scheme_status rewrite_include(compiler *c, const parse_task *t,
                                     bool fold_case, scheme_value *out) {
  scheme_value data, begin_id;
  scheme_status s = read_files(c, t->form, scheme_cdr(t->form), fold_case,
                               t->position, &data);
  if (s == SCHEME_OK)
    s = core(c, KEY_BEGIN, &begin_id);
  return s != SCHEME_OK ? s : kcons(c, begin_id, data, out);
}

/* Checks a library name and gives it as a datum. */
static scheme_status library_name(compiler *c, scheme_value name,
                                  place position, scheme_value *out) {
  size_t n;
  if (!scheme__list_length(name, &n) || n == 0)
    return syntax_error(c, "bad library name", name, position);
  for (scheme_value l = name; scheme_is_pair(l); l = scheme_cdr(l)) {
    scheme_value part = scheme_car(l);
    if (!scheme__is_identifier(part) &&
        !(scheme_is_fixnum(part) && scheme_fixnum_value(part) >= 0))
      return syntax_error(c, "bad library name", name, position);
  }
  return scheme__syntax_to_datum(c->gc, &c->keep, name, out);
}

static bool is_same_name(scheme_value a, scheme_value b) {
  for (; scheme_is_pair(a) && scheme_is_pair(b);
       a = scheme_cdr(a), b = scheme_cdr(b)) {
    if (!scheme_is_eq(scheme_car(a), scheme_car(b)))
      return false;
  }
  return scheme_is_empty_list(a) && scheme_is_empty_list(b);
}

/*
 * The libraries are records #(name environment exports loaded?) in a list
 * in a variable of the standard environment. An environment of #f is the
 * standard one; an export is a symbol or (external . internal). A library
 * is loaded, #t, once its body has run. Before, loaded? holds the token of
 * the compilation that parses it, and once that is done, a list of the
 * token, so that what comes after it in that compilation may import it.
 * A library of another compilation that never got to run its body is left
 * for a new one.
 */
enum { LIB_NAME, LIB_ENV, LIB_EXPORTS, LIB_LOADED, LIB_SIZE };

static scheme_value registry(const compiler *c) {
  scheme_value cell;
  if (!scheme__environment_find(c->system, c->symbols[SYM_LIBRARIES], &cell))
    return scheme_empty_list();
  scheme_value list = scheme__cell_of(cell)->value;
  return scheme_is_pair(list) ? list : scheme_empty_list();
}

static scheme_value find_library(const compiler *c, scheme_value name) {
  for (scheme_value l = registry(c); scheme_is_pair(l); l = scheme_cdr(l)) {
    scheme_value record = scheme_car(l);
    if (!scheme_is_vector(record) || scheme_vector_length(record) != LIB_SIZE ||
        !is_same_name(scheme_vector_ref(record, LIB_NAME), name))
      continue;
    scheme_value loaded = scheme_vector_ref(record, LIB_LOADED);
    if (scheme_is_eq(loaded, scheme_true()) || scheme_is_eq(loaded, c->token) ||
        (scheme_is_pair(loaded) && scheme_is_eq(scheme_car(loaded), c->token)))
      return record;
  }
  return scheme_false();
}

static scheme_status register_library(compiler *c, scheme_value name,
                                      scheme_value env, scheme_value *out) {
  scheme_value record, cell, list;
  if (!scheme_make_vector(c->gc, LIB_SIZE, scheme_false(), &record))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme_vector_set(c->gc, record, LIB_NAME, name);
  scheme_vector_set(c->gc, record, LIB_ENV, env);
  scheme_vector_set(c->gc, record, LIB_EXPORTS, scheme_empty_list());
  scheme_vector_set(c->gc, record, LIB_LOADED, c->token);
  scheme_status s = keep(c, record);
  if (s == SCHEME_OK &&
      !global_cell(c, c->system, c->symbols[SYM_LIBRARIES], &cell))
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  if (s == SCHEME_OK)
    s = kcons(c, record, registry(c), &list);
  if (s == SCHEME_OK && !set_global(c, cell, list))
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  if (s == SCHEME_OK)
    *out = record;
  return s;
}

/* The file of a library, malloc'd, or NULL if there is none. */
static char *library_file(compiler *c, scheme_value name, const char *origin) {
  if (!(scheme__gc_capabilities(c->gc) & SCHEME__CAPABILITY_FILES))
    return NULL;
  size_t len = 0;
  for (scheme_value l = name; scheme_is_pair(l); l = scheme_cdr(l)) {
    size_t n = 24;
    if (scheme_is_symbol(scheme_car(l)))
      scheme_symbol_name_utf8(scheme_car(l), &n);
    len += n + 1;
  }
  char *relative = malloc(len + 4);
  if (relative == NULL)
    return NULL;
  char *p = relative;
  for (scheme_value l = name; scheme_is_pair(l); l = scheme_cdr(l)) {
    if (p != relative)
      *p++ = '/';
    size_t n;
    if (scheme_is_symbol(scheme_car(l))) {
      const uint8_t *s = scheme_symbol_name_utf8(scheme_car(l), &n);
      memcpy(p, s, n);
    } else {
      n = (size_t)sprintf(p, "%ld", (long)scheme_fixnum_value(scheme_car(l)));
    }
    p += n;
  }
  strcpy(p, ".sld");

  /* Next to the importing file, along the search path, then here. */
  const char *search = scheme__gc_library_path(c->gc);
  char *found = NULL;
  for (int round = 0; found == NULL && round < 3; round++) {
    const char *dirs = round == 0   ? (origin != NULL ? "" : NULL)
                       : round == 1 ? search
                                    : "";
    while (found == NULL && dirs != NULL) {
      const char *end = strchr(dirs, ':');
      size_t n = end != NULL ? (size_t)(end - dirs) : strlen(dirs);
      char *path = malloc(n + strlen(relative) + 2);
      if (path == NULL)
        break;
      memcpy(path, dirs, n);
      path[n] = '\0';
      if (n > 0)
        strcat(path, "/");
      strcat(path, relative);
      char *full = round == 0 ? relative_path(origin, path) : path;
      if (round == 0)
        free(path);
      FILE *f = full != NULL ? fopen(full, "rb") : NULL;
      if (f != NULL) {
        fclose(f);
        found = full;
      } else {
        free(full);
      }
      dirs = end != NULL ? end + 1 : NULL;
    }
  }
  free(relative);
  return found;
}

static bool has_feature(scheme_value id) {
  for (size_t k = 0; k < scheme__feature_count; k++) {
    if (has_name(id, scheme__features[k]))
      return true;
  }
  return false;
}

typedef struct {
  scheme_value rest; /* requirements still to combine */
  bool is_or;
  bool is_not;
  bool value;
} requirement_frame;

/* Evaluates a feature requirement of cond-expand. */
static scheme_status evaluate_requirement(compiler *c, scheme_value form,
                                          scheme_value requirement,
                                          place position, bool *out) {
  requirement_frame *frames = NULL;
  size_t depth = 0, cap = 0;
  scheme_value next = requirement;
  bool pending = true, have = false, value = false;
  scheme_status s = SCHEME_OK;
  for (;;) {
    if (pending) {
      pending = false;
      size_t n;
      if (scheme__is_identifier(next)) {
        value = has_feature(next);
        have = true;
      } else if (!scheme__list_length(next, &n) || n == 0) {
        s = syntax_error(c, "bad feature requirement", form, position);
      } else if (has_name(scheme_car(next), "library") && n == 2) {
        scheme_value name;
        s = library_name(c, second(next), position, &name);
        char *file = NULL;
        if (s == SCHEME_OK && scheme_is_false(find_library(c, name)))
          file = library_file(c, name, origin_of(c, form));
        value = s == SCHEME_OK &&
                (file != NULL || !scheme_is_false(find_library(c, name)));
        free(file);
        have = true;
      } else if (has_name(scheme_car(next), "and") ||
                 has_name(scheme_car(next), "or") ||
                 (has_name(scheme_car(next), "not") && n == 2)) {
        if (depth == cap &&
            !grow(c->gc, (void **)&frames, &cap, sizeof(*frames), 8)) {
          s = SCHEME_ERROR_OUT_OF_MEMORY;
        } else {
          bool is_or = has_name(scheme_car(next), "or");
          frames[depth++] =
              (requirement_frame){scheme_cdr(next), is_or,
                                  has_name(scheme_car(next), "not"), !is_or};
        }
      } else {
        s = syntax_error(c, "bad feature requirement", form, position);
      }
      if (s != SCHEME_OK)
        break;
    }
    if (have) {
      have = false;
      if (depth == 0) {
        *out = value;
        break;
      }
      requirement_frame *top = &frames[depth - 1];
      top->value = top->is_not  ? !value
                   : top->is_or ? top->value || value
                                : top->value && value;
    }
    requirement_frame *top = &frames[depth - 1];
    if (scheme_is_pair(top->rest)) {
      next = scheme_car(top->rest);
      top->rest = scheme_cdr(top->rest);
      pending = true;
    } else {
      value = top->value;
      depth--;
      have = true;
    }
  }
  scheme__gc_temp_free(frames);
  return s;
}

/* The forms of the first clause of a cond-expand whose requirement holds. */
static scheme_status choose_clause(compiler *c, scheme_value form,
                                   place position, scheme_value *out) {
  size_t n;
  if (!scheme__list_length(form, &n))
    return syntax_error(c, "bad cond-expand", form, position);
  *out = scheme_empty_list();
  for (scheme_value l = scheme_cdr(form); scheme_is_pair(l);
       l = scheme_cdr(l)) {
    scheme_value clause = scheme_car(l);
    if (!scheme__list_length(clause, &n) || n == 0)
      return syntax_error(c, "bad cond-expand clause", clause, position);
    bool holds = true;
    if (!has_name(scheme_car(clause), "else")) {
      scheme_status s =
          evaluate_requirement(c, clause, scheme_car(clause), position, &holds);
      if (s != SCHEME_OK)
        return s;
    } else if (!scheme_is_empty_list(scheme_cdr(l))) {
      return syntax_error(c, "bad cond-expand clause", clause, position);
    }
    if (holds) {
      *out = scheme_cdr(clause);
      break;
    }
  }
  return SCHEME_OK;
}

static scheme_status rewrite_cond_expand(compiler *c, const parse_task *t,
                                         scheme_value *out) {
  scheme_value forms, begin_id;
  scheme_status s = choose_clause(c, t->form, t->position, &forms);
  if (s == SCHEME_OK)
    s = core(c, KEY_BEGIN, &begin_id);
  return s != SCHEME_OK ? s : kcons(c, begin_id, forms, out);
}

/* What an import set binds: a name and the variable of the library. */
typedef struct {
  scheme_value name;
  scheme_value internal;
} import_binding;

static int modifier_of(const compiler *c, scheme_value set) {
  size_t n;
  if (!scheme_is_pair(set) || !scheme__is_identifier(scheme_car(set)) ||
      !scheme__list_length(set, &n) || n < 2 || !scheme_is_pair(second(set)))
    return -1;
  scheme_value head = scheme__identifier_symbol(scheme_car(set));
  for (int k = SYM_ONLY; k <= SYM_RENAME; k++) {
    if (scheme_is_eq(head, c->symbols[k]))
      return k;
  }
  return -1;
}

static scheme_status import_library_name(compiler *c, scheme_value set,
                                         place position, scheme_value *out) {
  while (modifier_of(c, set) >= 0)
    set = second(set);
  return library_name(c, set, position, out);
}

static size_t find_binding(const import_binding *b, size_t n,
                           scheme_value name) {
  for (size_t k = 0; k < n; k++) {
    if (scheme_is_eq(b[k].name, name))
      return k;
  }
  return SIZE_MAX;
}

static scheme_status prefixed(compiler *c, scheme_value prefix,
                              scheme_value name, scheme_value *out) {
  size_t lp, ln;
  const uint8_t *p = scheme_symbol_name_utf8(prefix, &lp);
  const uint8_t *n = scheme_symbol_name_utf8(name, &ln);
  uint8_t *text = scheme__gc_temp_malloc(c->gc, lp + ln + 1);
  if (text == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  memcpy(text, p, lp);
  memcpy(text + lp, n, ln);
  bool ok = scheme_intern_utf8(c->gc, text, lp + ln, out);
  scheme__gc_temp_free(text);
  return ok ? keep(c, *out) : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Applies one modifier of an import set to its bindings. */
static scheme_status modify(compiler *c, scheme_value modifier, int kind,
                            import_binding *b, size_t *count, place position) {
  scheme_value args = scheme_cdr(scheme_cdr(modifier));
  size_t n = *count;
  if (kind == SYM_PREFIX) {
    if (!scheme_is_pair(args) || !scheme_is_empty_list(scheme_cdr(args)) ||
        !scheme__is_identifier(scheme_car(args)))
      return syntax_error(c, "bad import set", modifier, position);
    scheme_value prefix = scheme__identifier_symbol(scheme_car(args));
    for (size_t k = 0; k < n; k++) {
      scheme_status s = prefixed(c, prefix, b[k].name, &b[k].name);
      if (s != SCHEME_OK)
        return s;
    }
    return SCHEME_OK;
  }
  bool *chosen = scheme__gc_temp_malloc(c->gc, n > 0 ? n : 1);
  if (chosen == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  for (size_t k = 0; k < n; k++)
    chosen[k] = false;
  scheme_status s = SCHEME_OK;
  for (scheme_value l = args; s == SCHEME_OK && scheme_is_pair(l);
       l = scheme_cdr(l)) {
    scheme_value from = scheme_car(l), to = scheme_false();
    size_t m;
    if (kind == SYM_RENAME) {
      if (!scheme__list_length(from, &m) || m != 2 ||
          !scheme__is_identifier(second(from))) {
        s = syntax_error(c, "bad import set", modifier, position);
        break;
      }
      to = scheme__identifier_symbol(second(from));
      from = scheme_car(from);
    }
    if (!scheme__is_identifier(from)) {
      s = syntax_error(c, "bad import set", modifier, position);
      break;
    }
    size_t k = find_binding(b, n, scheme__identifier_symbol(from));
    if (k == SIZE_MAX) {
      s = syntax_error(c, "identifier is not exported", from, position);
      break;
    }
    chosen[k] = true;
    if (kind == SYM_RENAME)
      b[k].name = to;
  }
  if (s == SCHEME_OK && kind != SYM_RENAME) {
    size_t kept = 0;
    for (size_t k = 0; k < n; k++) {
      if (chosen[k] == (kind == SYM_ONLY))
        b[kept++] = b[k];
    }
    *count = kept;
  }
  scheme__gc_temp_free(chosen);
  return s;
}

/* Binds in the scope's environment what an import set imports. */
static scheme_status apply_import(compiler *c, const parse_task *t,
                                  scheme_value set, scheme_value record,
                                  place position) {
  scheme_value *modifiers = NULL;
  size_t mods = 0, mods_cap = 0;
  scheme_status s = SCHEME_OK;
  for (; modifier_of(c, set) >= 0; set = second(set)) {
    if (mods == mods_cap &&
        !grow(c->gc, (void **)&modifiers, &mods_cap, sizeof(*modifiers), 4)) {
      scheme__gc_temp_free(modifiers);
      return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    modifiers[mods++] = set;
  }
  scheme_value exports = scheme_vector_ref(record, LIB_EXPORTS);
  size_t n = 0;
  for (scheme_value l = exports; scheme_is_pair(l); l = scheme_cdr(l))
    n++;
  import_binding *b =
      n <= SIZE_MAX / sizeof(*b)
          ? scheme__gc_temp_malloc(c->gc, (n > 0 ? n : 1) * sizeof(*b))
          : NULL;
  if (b == NULL)
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  size_t k = 0;
  for (scheme_value l = exports; s == SCHEME_OK && scheme_is_pair(l);
       l = scheme_cdr(l), k++) {
    scheme_value e = scheme_car(l);
    b[k] = scheme_is_pair(e) ? (import_binding){scheme_car(e), scheme_cdr(e)}
                             : (import_binding){e, e};
  }
  for (size_t m = mods; s == SCHEME_OK && m-- > 0;)
    s = modify(c, modifiers[m], modifier_of(c, modifiers[m]), b, &n, position);
  scheme_value env = scheme_vector_ref(record, LIB_ENV);
  if (scheme_is_false(env))
    env = c->system;
  for (k = 0; s == SCHEME_OK && k < n; k++) {
    scheme_value cell;
    if (!global_cell(c, env, b[k].internal, &cell) ||
        !link_global(c, t->scope->env, b[k].name, cell))
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  scheme__gc_temp_free(b);
  scheme__gc_temp_free(modifiers);
  return s;
}

static node *unspecified_node(compiler *c, place position) {
  node *n = new_node(c, NODE_CONST, position, 0);
  if (n != NULL)
    n->value = scheme_unspecified();
  return n;
}

/* Parses forms as top-level forms of scope into *dest. */
static scheme_status parse_toplevel_forms(compiler *c, scheme_value forms,
                                          lambda *scope, node **dest,
                                          place position) {
  size_t n = 0;
  for (scheme_value l = forms; scheme_is_pair(l); l = scheme_cdr(l))
    n++;
  node *seq = n > 0 ? new_node(c, NODE_SEQUENCE, position, n)
                    : unspecified_node(c, position);
  if (seq == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  *dest = seq;
  return n > 0 ? parse_items(c, PARSE_TOPLEVEL, forms, scope, seq, 0, position)
               : SCHEME_OK;
}

/*
 * The import sets in t->form. A library that is not there yet is loaded
 * from its file first, whose code runs before what imports it. t->name is
 * the name of the library loaded last, to tell if its file lacks it.
 */
static scheme_status parse_import(compiler *c, const parse_task *t) {
  for (scheme_value sets = t->form; scheme_is_pair(sets);
       sets = scheme_cdr(sets)) {
    scheme_value set = scheme_car(sets), name;
    place position = car_position(c, sets, t->position);
    scheme_status s = import_library_name(c, set, position, &name);
    if (s != SCHEME_OK)
      return s;
    scheme_value record = find_library(c, name);
    if (scheme_is_false(record)) {
      if (!scheme_is_false(t->name) && is_same_name(t->name, name))
        return syntax_error(c, "library file does not define it", name,
                            position);
      char *path = library_file(c, name, origin_of(c, set));
      if (path == NULL)
        return syntax_error(c, "library not found", name, position);
      scheme_value forms;
      s = read_file(c, path, false, set, position, &forms);
      free(path);
      node *seq = new_node(c, NODE_SEQUENCE, position, 2);
      if (s == SCHEME_OK && seq == NULL)
        s = SCHEME_ERROR_OUT_OF_MEMORY;
      if (s == SCHEME_OK) {
        *t->dest = seq;
        s = push_parse(c, PARSE_IMPORT, sets, t->position, t->scope,
                       &seq->items[1], name);
      }
      return s != SCHEME_OK ? s
                            : parse_toplevel_forms(c, forms, t->scope,
                                                   &seq->items[0], position);
    }
    if (scheme_is_eq(scheme_vector_ref(record, LIB_LOADED), c->token))
      return syntax_error(c, "library imports itself", name, position);
    s = apply_import(c, t, set, record, position);
    if (s != SCHEME_OK)
      return s;
  }
  *t->dest = unspecified_node(c, t->position);
  return *t->dest != NULL ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* (define-library name declaration ...) */
static scheme_status parse_define_library(compiler *c, const parse_task *t) {
  size_t length;
  if (!scheme__list_length(t->form, &length) || length < 2)
    return syntax_error(c, "bad library definition", t->form, t->position);
  scheme_value name, env, record;
  scheme_status s = library_name(c, second(t->form), t->position, &name);
  if (s != SCHEME_OK)
    return s;
  if (!scheme_make_environment(c->gc, &env))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme__environment_of(env)->system = c->system;
  scheme__gc_write_barrier(c->gc, scheme__object_of(env), c->system);
  s = keep(c, env);
  if (s == SCHEME_OK)
    s = register_library(c, name, env, &record);
  if (s != SCHEME_OK)
    return s;
  lambda *l = new_lambda(c, t->scope, scheme_false());
  node *fn = new_node(c, NODE_LAMBDA, t->position, 0);
  node *call = new_node(c, NODE_CALL, t->position, 1);
  if (l == NULL || fn == NULL || call == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  l->env = env;
  fn->lambda = l;
  call->items[0] = fn;
  *t->dest = call;
  return push_parse(c, PARSE_LIBRARY, scheme_cdr(scheme_cdr(t->form)),
                    t->position, l, &l->body, record);
}

static scheme_status add_exports(compiler *c, scheme_value record,
                                 scheme_value decl, place position) {
  scheme_value exports = scheme_vector_ref(record, LIB_EXPORTS);
  for (scheme_value l = scheme_cdr(decl); scheme_is_pair(l);
       l = scheme_cdr(l)) {
    scheme_value spec = scheme_car(l), entry;
    size_t n;
    scheme_status s = SCHEME_OK;
    if (scheme__is_identifier(spec)) {
      entry = scheme__identifier_symbol(spec);
    } else if (scheme__list_length(spec, &n) && n == 3 &&
               has_name(scheme_car(spec), "rename") &&
               scheme__is_identifier(second(spec)) &&
               scheme__is_identifier(second(scheme_cdr(spec)))) {
      s = kcons(c, scheme__identifier_symbol(second(scheme_cdr(spec))),
                scheme__identifier_symbol(second(spec)), &entry);
    } else {
      return syntax_error(c, "bad export", spec, position);
    }
    if (s == SCHEME_OK)
      s = kcons(c, entry, exports, &exports);
    if (s != SCHEME_OK)
      return s;
  }
  scheme_vector_set(c->gc, record, LIB_EXPORTS, exports);
  return SCHEME_OK;
}

/*
 * Checks that the library defines what it exports, and ends its body with
 * marking it loaded.
 */
static scheme_status finish_library(compiler *c, const parse_task *t) {
  scheme_value record = t->name;
  scheme_value env = scheme_vector_ref(record, LIB_ENV);
  for (scheme_value l = scheme_vector_ref(record, LIB_EXPORTS);
       scheme_is_pair(l); l = scheme_cdr(l)) {
    scheme_value e = scheme_car(l), cell;
    scheme_value internal = scheme_is_pair(e) ? scheme_cdr(e) : e;
    if (!scheme__environment_find(env, internal, &cell) &&
        keyword_index(c, internal) < 0)
      return syntax_error(c, "exported identifier is not defined", internal,
                          t->position);
  }
  scheme_value parsed, cell;
  if (!scheme__environment_find(c->system, c->symbols[SYM_VECTOR_SET], &cell))
    return syntax_error(c, "library cannot be marked loaded", t->form,
                        t->position);
  scheme_status s = kcons(c, c->token, scheme_empty_list(), &parsed);
  if (s != SCHEME_OK)
    return s;
  scheme_vector_set(c->gc, record, LIB_LOADED, parsed);
  /* (vector-set! record LIB_LOADED #t) */
  scheme_value args[4] = {scheme__cell_of(cell)->value, record,
                          scheme_make_fixnum(LIB_LOADED), scheme_true()};
  node *call = new_node(c, NODE_CALL, t->position, 4);
  if (call == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  for (size_t k = 0; k < 4; k++) {
    node *n = new_node(c, NODE_CONST, t->position, 0);
    if (n == NULL)
      return SCHEME_ERROR_OUT_OF_MEMORY;
    n->value = args[k];
    call->items[k] = n;
  }
  *t->dest = call;
  return SCHEME_OK;
}

/*
 * The declarations of a library still to process, in t->form, one at a
 * time: what one declaration brings in must be there for the next.
 */
static scheme_status parse_library(compiler *c, const parse_task *t) {
  scheme_value decls = t->form;
  if (!scheme_is_pair(decls)) {
    if (!scheme_is_empty_list(decls))
      return syntax_error(c, "bad library definition", decls, t->position);
    return finish_library(c, t);
  }
  scheme_value decl = scheme_car(decls), rest = scheme_cdr(decls);
  place position = car_position(c, decls, t->position);
  size_t n;
  if (!scheme__list_length(decl, &n) || n == 0 ||
      !scheme__is_identifier(scheme_car(decl)))
    return syntax_error(c, "bad library declaration", decl, position);
  scheme_value head = scheme_car(decl), more, *items = NULL;
  scheme_status s = SCHEME_OK;

  /* Declarations that stand for others. */
  if (has_name(head, "export")) {
    s = add_exports(c, t->name, decl, position);
    return s != SCHEME_OK ? s
                          : push_parse(c, PARSE_LIBRARY, rest, t->position,
                                       t->scope, t->dest, t->name);
  }
  if (has_name(head, "include-library-declarations"))
    s = read_files(c, decl, scheme_cdr(decl), false, position, &more);
  else if (has_name(head, "cond-expand"))
    s = choose_clause(c, decl, position, &more);
  else
    more = scheme_false();
  if (s != SCHEME_OK || !scheme_is_false(more)) {
    if (s == SCHEME_OK)
      s = list_items(c, more, &items, &n);
    if (s == SCHEME_OK)
      s = klist_tail(c, &more, n, items, rest);
    scheme__gc_temp_free(items);
    return s != SCHEME_OK ? s
                          : push_parse(c, PARSE_LIBRARY, more, t->position,
                                       t->scope, t->dest, t->name);
  }

  /* Declarations with code, which runs before that of the rest. */
  node *seq = new_node(c, NODE_SEQUENCE, position, 2);
  if (seq == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  *t->dest = seq;
  s = push_parse(c, PARSE_LIBRARY, rest, t->position, t->scope, &seq->items[1],
                 t->name);
  if (s != SCHEME_OK)
    return s;
  if (has_name(head, "import"))
    return push_parse(c, PARSE_IMPORT, scheme_cdr(decl), position, t->scope,
                      &seq->items[0], scheme_false());
  if (has_name(head, "begin"))
    more = scheme_cdr(decl);
  else if (has_name(head, "include") || has_name(head, "include-ci"))
    s = read_files(c, decl, scheme_cdr(decl), has_name(head, "include-ci"),
                   position, &more);
  else
    return syntax_error(c, "bad library declaration", decl, position);
  return s != SCHEME_OK ? s
                        : parse_toplevel_forms(c, more, t->scope,
                                               &seq->items[0], position);
}

/* Rewrites a derived form into simpler ones. */
static scheme_status rewrite(compiler *c, const parse_task *t, int keyword,
                             scheme_value *out) {
  switch (keyword) {
  case KEY_LET:
    return rewrite_let(c, t, out);
  case KEY_LET_STAR:
    return rewrite_let_star(c, t, out);
  case KEY_LETREC:
  case KEY_LETREC_STAR:
    return rewrite_letrec(c, t, out);
  case KEY_COND:
    return rewrite_cond(c, t, out);
  case KEY_CASE:
    return rewrite_case(c, t, out);
  case KEY_DO:
    return rewrite_do(c, t, out);
  case KEY_QUASIQUOTE:
    return rewrite_quasiquote(c, t, out);
  case KEY_INCLUDE:
  case KEY_INCLUDE_CI:
    return rewrite_include(c, t, keyword == KEY_INCLUDE_CI, out);
  case KEY_COND_EXPAND:
    return rewrite_cond_expand(c, t, out);
  default:
    return rewrite_logic(c, t, keyword, out);
  }
}

/* Macros. */

typedef struct {
  compiler *c;
  lambda *scope;
} use_site;

static bool is_same_binding(void *context, scheme_value id, scheme_value macro,
                            scheme_value literal) {
  const use_site *u = context;
  const scheme__macro *m = scheme__macro_of(macro);
  lambda *scope = scheme_is_eq(m->token, u->c->token) ? m->scope : NULL;
  denotation a, b;
  resolve(u->c, u->scope, id, &a);
  resolve_in(u->c, scope, m->env, literal, &b);
  if (a.binding != NULL || b.binding != NULL)
    return a.binding == b.binding;
  return scheme_is_eq(a.symbol, b.symbol);
}

static scheme_status expand(compiler *c, lambda *scope, scheme_value macro,
                            scheme_value form, place position,
                            scheme_value *out) {
  /* Each expansion is a step, so that endless expansion ends. */
  scheme_status s = scheme__budget_step(scheme__gc_budget(c->gc));
  if (s != SCHEME_OK)
    return s;
  use_site u = {c, scope};
  scheme__expander e = {c->gc, &c->keep, is_same_binding,
                        &u,    NULL,     scheme_false()};
  s = scheme__expand(&e, macro, form, out);
  if (s == SCHEME_ERROR_SYNTAX)
    return syntax_error(c, e.message, e.culprit, position);
  return s;
}

/*
 * Makes a macro from a transformer spec, which use resolves. The macro
 * belongs to scope, or is global if scope is NULL.
 */
static scheme_status make_macro(compiler *c, lambda *use, lambda *scope,
                                scheme_value name, scheme_value spec,
                                place position, scheme_value *out) {
  scheme_value macro = scheme_false();
  if (head_of(c, use, spec, &macro) != KEY_SYNTAX_RULES)
    return syntax_error(c, "bad macro transformer", spec, position);
  use_site u = {c, use};
  scheme__expander e = {c->gc, &c->keep, is_same_binding,
                        &u,    NULL,     scheme_false()};
  scheme_status s = scheme__make_syntax_rules(
      &e, spec, scheme__identifier_symbol(name), use->env,
      scope != NULL ? c->token : scheme_false(), scope, out);
  if (s == SCHEME_ERROR_SYNTAX)
    return syntax_error(c, e.message, e.culprit, position);
  return s;
}

/* Checks (define-syntax name spec). */
static bool is_syntax_definition(scheme_value form) {
  size_t length;
  return scheme__list_length(form, &length) && length == 3 &&
         scheme__is_identifier(second(form));
}

static scheme_status parse_global_syntax(compiler *c, const parse_task *t) {
  if (!is_syntax_definition(t->form))
    return syntax_error(c, "bad syntax definition", t->form, t->position);
  scheme_value name = second(t->form), macro, cell;
  scheme_value symbol = scheme__identifier_symbol(name);
  if (keyword_index(c, symbol) >= 0)
    return syntax_error(c, "cannot define a keyword", t->form, t->position);
  scheme_value spec = second(scheme_cdr(t->form));
  scheme_status s =
      make_macro(c, t->scope, NULL, name, spec, t->position, &macro);
  if (s != SCHEME_OK)
    return s;
  if (!own_global_cell(c, t->scope->env, symbol, &cell) ||
      !set_global(c, cell, macro))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  node *n = new_node(c, NODE_CONST, t->position, 0);
  if (n == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  n->value = scheme_unspecified();
  *t->dest = n;
  return SCHEME_OK;
}

/* Defines a macro of a body, visible in all of the body. */
static scheme_status define_local_syntax(compiler *c, lambda *l,
                                         scheme_value form, place position) {
  if (!is_syntax_definition(form))
    return syntax_error(c, "bad syntax definition", form, position);
  scheme_value macro;
  scheme_status s = make_macro(c, l, l, second(form), second(scheme_cdr(form)),
                               position, &macro);
  if (s == SCHEME_OK && add_macro_binding(c, l, second(form), macro) == NULL)
    s = SCHEME_ERROR_OUT_OF_MEMORY;
  return s;
}

/*
 * (let-syntax ((name spec) ...) body ...) becomes a call of a lambda
 * without parameters whose body sees the macros.
 */
static scheme_status parse_syntax_binding(compiler *c, const parse_task *t,
                                          bool recursive) {
  size_t length, n;
  if (!scheme__list_length(t->form, &length) || length < 3 ||
      !scheme__list_length(second(t->form), &n))
    return syntax_error(c, recursive ? "bad letrec-syntax" : "bad let-syntax",
                        t->form, t->position);
  lambda *l = new_lambda(c, t->scope, scheme_false());
  node *fn = new_node(c, NODE_LAMBDA, t->position, 0);
  node *call = new_node(c, NODE_CALL, t->position, 1);
  if (l == NULL || fn == NULL || call == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  fn->lambda = l;
  call->items[0] = fn;
  lambda *scope = recursive ? l : t->scope;
  scheme_status s = SCHEME_OK;
  for (scheme_value b = second(t->form); s == SCHEME_OK && scheme_is_pair(b);
       b = scheme_cdr(b)) {
    scheme_value spec = scheme_car(b), macro;
    size_t m;
    if (!scheme__list_length(spec, &m) || m != 2 ||
        !scheme__is_identifier(scheme_car(spec)))
      return syntax_error(c, "bad syntax binding", spec, t->position);
    if (is_bound_in(c, l, scheme_car(spec), NULL))
      return syntax_error(c, "duplicate definition", spec, t->position);
    s = make_macro(c, scope, scope, scheme_car(spec), second(spec), t->position,
                   &macro);
    if (s == SCHEME_OK &&
        add_macro_binding(c, l, scheme_car(spec), macro) == NULL)
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  if (s != SCHEME_OK)
    return s;
  *t->dest = call;
  return push_parse(c, PARSE_BODY, scheme_cdr(scheme_cdr(t->form)), t->position,
                    l, &l->body, scheme_false());
}

/* (syntax-error message irritant ...) reports an error at expansion. */
static scheme_status user_syntax_error(compiler *c, const parse_task *t) {
  size_t length;
  if (!scheme__list_length(t->form, &length) || length < 2 ||
      !scheme_is_string(second(t->form)))
    return syntax_error(c, "bad syntax-error", t->form, t->position);
  scheme_value irritants = scheme_cdr(scheme_cdr(t->form));
  scheme_status s =
      syntax_error(c, "", scheme_is_empty_list(irritants) ? t->form : irritants,
                   t->position);
  if (c->error == NULL)
    return s;
  scheme_value message = second(t->form);
  size_t len = scheme_string_utf8_length(message);
  uint8_t *text = scheme__gc_temp_malloc(c->gc, len + 1);
  if (text == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme_string_to_utf8(message, text);
  /* Truncated at the start of a character if it is too long. */
  size_t n = len < sizeof(c->error->text) ? len : sizeof(c->error->text) - 1;
  while (n < len && n > 0 && (text[n] & 0xC0) == 0x80)
    n--;
  memcpy(c->error->text, text, n);
  c->error->text[n] = '\0';
  scheme__gc_temp_free(text);
  c->error->message = c->error->text;
  return s;
}

/* A constant, without the renamings macros leave in it. */
static scheme_status parse_constant(compiler *c, const parse_task *t,
                                    scheme_value datum) {
  node *n = new_node(c, NODE_CONST, t->position, 0);
  if (n == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  scheme_status s = scheme__syntax_to_datum(c->gc, &c->keep, datum, &n->value);
  if (s != SCHEME_OK)
    return s;
  *t->dest = n;
  return make_immutable(c->gc, n->value);
}

static scheme_status parse_expression(compiler *c, const parse_task *task) {
  parse_task copy = *task;
  const parse_task *t = &copy;
  for (;;) {
    scheme_value form = t->form, macro = scheme_false();
    if (scheme__is_identifier(form))
      return parse_variable(c, t);
    if (scheme_is_empty_list(form))
      return syntax_error(c, "empty combination", form, t->position);
    if (!scheme_is_pair(form))
      return parse_constant(c, t, form);

    size_t length;
    bool proper = scheme__list_length(form, &length);
    int keyword = head_of(c, t->scope, form, &macro);
    scheme_status s;
    switch (keyword) {
    case HEAD_MACRO:
      s = expand(c, t->scope, macro, form, t->position, &copy.form);
      if (s != SCHEME_OK)
        return s;
      continue;
    case KEY_QUOTE:
      if (!proper || length != 2)
        return syntax_error(c, "bad quotation", form, t->position);
      return parse_constant(c, t, second(form));
    case KEY_LAMBDA:
      if (!proper || length < 3)
        return syntax_error(c, "bad lambda expression", form, t->position);
      return parse_lambda(c, t->scope, second(form),
                          scheme_cdr(scheme_cdr(form)), t->name, form,
                          t->position, t->dest);
    case KEY_IF: {
      if (!proper || length < 3 || length > 4)
        return syntax_error(c, "bad conditional", form, t->position);
      node *n = new_node(c, NODE_IF, t->position, 3);
      if (n == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
      *t->dest = n;
      return parse_items(c, PARSE_EXPRESSION, scheme_cdr(form), t->scope, n, 0,
                         t->position);
    }
    case KEY_SET:
      return parse_assignment(c, t);
    case KEY_DEFINE:
    case KEY_DEFINE_SYNTAX:
      return syntax_error(c, "definition in expression context", form,
                          t->position);
    case KEY_BEGIN: {
      if (!proper || length < 2)
        return syntax_error(c, "bad sequence", form, t->position);
      node *n = new_node(c, NODE_SEQUENCE, t->position, length - 1);
      if (n == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
      *t->dest = n;
      return parse_items(c, PARSE_EXPRESSION, scheme_cdr(form), t->scope, n, 0,
                         t->position);
    }
    case KEY_LET_SYNTAX:
    case KEY_LETREC_SYNTAX:
      return parse_syntax_binding(c, t, keyword == KEY_LETREC_SYNTAX);
    case KEY_SYNTAX_RULES:
      return syntax_error(c,
                          "syntax-rules outside of a macro "
                          "definition",
                          form, t->position);
    case KEY_SYNTAX_ERROR:
      return user_syntax_error(c, t);
    case KEY_IMPORT:
    case KEY_DEFINE_LIBRARY:
      return syntax_error(c,
                          keyword == KEY_IMPORT
                              ? "import outside of the top level"
                              : "define-library outside of the top "
                                "level",
                          form, t->position);
    case -1: {
      if (!proper)
        return syntax_error(c, "bad combination", form, t->position);
      if (length - 1 > SCHEME__OPERAND_MAX)
        return SCHEME_ERROR_RESTRICTION;
      node *n = new_node(c, NODE_CALL, t->position, length);
      if (n == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
      *t->dest = n;
      return parse_items(c, PARSE_EXPRESSION, form, t->scope, n, 0,
                         t->position);
    }
    default:
      s = rewrite(c, t, keyword, &copy.form);
      if (s != SCHEME_OK)
        return s;
      continue;
    }
  }
}

static scheme_status parse_toplevel(compiler *c, const parse_task *task) {
  parse_task copy = *task;
  for (;;) {
    scheme_value macro = scheme_false();
    int keyword = head_of(c, copy.scope, copy.form, &macro);
    scheme_status s;
    switch (keyword) {
    case HEAD_MACRO:
      s = expand(c, copy.scope, macro, copy.form, copy.position, &copy.form);
      if (s != SCHEME_OK)
        return s;
      continue;
    case KEY_INCLUDE:
    case KEY_INCLUDE_CI:
    case KEY_COND_EXPAND:
      s = rewrite(c, &copy, keyword, &copy.form);
      if (s != SCHEME_OK)
        return s;
      continue;
    case KEY_IMPORT: {
      size_t length;
      if (!scheme__list_length(copy.form, &length) || length < 2)
        return syntax_error(c, "bad import", copy.form, copy.position);
      return push_parse(c, PARSE_IMPORT, scheme_cdr(copy.form), copy.position,
                        copy.scope, copy.dest, scheme_false());
    }
    case KEY_DEFINE_LIBRARY:
      return parse_define_library(c, &copy);
    case KEY_DEFINE:
      return parse_global_definition(c, &copy);
    case KEY_DEFINE_SYNTAX:
      return parse_global_syntax(c, &copy);
    case KEY_BEGIN: {
      size_t length;
      if (!scheme__list_length(copy.form, &length))
        return syntax_error(c, "bad sequence", copy.form, copy.position);
      node *n;
      if (length == 1) {
        n = new_node(c, NODE_CONST, copy.position, 0);
        if (n == NULL)
          return SCHEME_ERROR_OUT_OF_MEMORY;
        n->value = scheme_unspecified();
        *copy.dest = n;
        return SCHEME_OK;
      }
      n = new_node(c, NODE_SEQUENCE, copy.position, length - 1);
      if (n == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
      *copy.dest = n;
      return parse_items(c, PARSE_TOPLEVEL, scheme_cdr(copy.form), copy.scope,
                         n, 0, copy.position);
    }
    default:
      return parse_expression(c, &copy);
    }
  }
}

typedef struct {
  scheme_value form;
  place position;
  binding *binding; /* the variable a definition defines */
} body_form;

/* Binds the name of a definition or macro definition in a body. */
static scheme_status define_in_body(compiler *c, lambda *l, int keyword,
                                    scheme_value form, place position,
                                    binding *first_local, binding **out) {
  scheme_value name, value, formals, body;
  bool procedure;
  scheme_status s = SCHEME_OK;
  if (keyword == KEY_DEFINE)
    s = parse_definition(c, form, position, &name, &value, &formals, &body,
                         &procedure);
  else if (!is_syntax_definition(form))
    s = syntax_error(c, "bad syntax definition", form, position);
  else
    name = second(form);
  if (s != SCHEME_OK)
    return s;
  if (is_bound_in(c, l, name, first_local))
    return syntax_error(c, "duplicate definition", form, position);
  *out = NULL;
  if (keyword == KEY_DEFINE_SYNTAX)
    return define_local_syntax(c, l, form, position);
  binding *b = add_binding(c, l, name);
  if (b == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  if (l->slots > SCHEME__OPERAND_MAX)
    return SCHEME_ERROR_RESTRICTION;
  b->defined = true;
  *out = b;
  return SCHEME_OK;
}

/*
 * Flattens a body, expanding macro uses and splicing the forms of begin
 * into it. Binds the definitions, which come first. *forms is malloc'd.
 */
static scheme_status flatten_body(compiler *c, const parse_task *t,
                                  body_form **forms, size_t *count,
                                  size_t *definitions) {
  lambda *l = t->scope;
  binding *first_local = l->bindings;
  body_form *out = NULL;
  size_t n = 0, cap = 0, defined = 0;
  scheme_value *pending = NULL; /* the rest of each enclosing list */
  size_t depth = 0, pending_cap = 0;
  scheme_value list = t->form;
  size_t length;
  scheme_status s = scheme__list_length(list, &length)
                        ? SCHEME_OK
                        : syntax_error(c, "bad body", t->form, t->position);
  while (s == SCHEME_OK) {
    if (!scheme_is_pair(list)) {
      if (!scheme_is_empty_list(list)) {
        s = syntax_error(c, "bad body", t->form, t->position);
        break;
      }
      if (depth == 0)
        break;
      list = pending[--depth];
      continue;
    }
    scheme_value form = scheme_car(list), macro = scheme_false();
    place position = car_position(c, list, t->position);
    list = scheme_cdr(list);
    int keyword = -1;
    while (s == SCHEME_OK) {
      keyword = head_of(c, l, form, &macro);
      if (keyword == HEAD_MACRO) {
        s = expand(c, l, macro, form, position, &form);
      } else if (keyword == KEY_INCLUDE || keyword == KEY_INCLUDE_CI ||
                 keyword == KEY_COND_EXPAND) {
        parse_task part = {PARSE_BODY, form, position, l, NULL, scheme_false()};
        s = rewrite(c, &part, keyword, &form);
      } else {
        break;
      }
    }
    if (s != SCHEME_OK)
      break;
    size_t length;
    if (keyword == KEY_BEGIN && !scheme__list_length(form, &length)) {
      s = syntax_error(c, "bad begin", form, position);
      break;
    }
    if (keyword == KEY_BEGIN) {
      if (depth == pending_cap &&
          !grow(c->gc, (void **)&pending, &pending_cap, sizeof(*pending), 8)) {
        s = SCHEME_ERROR_OUT_OF_MEMORY;
        break;
      }
      pending[depth++] = list;
      list = scheme_cdr(form);
      continue;
    }
    binding *b = NULL;
    if (keyword == KEY_DEFINE || keyword == KEY_DEFINE_SYNTAX) {
      if (n > defined) {
        s = syntax_error(c, "definition after expression", form, position);
        break;
      }
      s = define_in_body(c, l, keyword, form, position, first_local, &b);
      if (s != SCHEME_OK || b == NULL)
        continue;
      defined++;
    }
    if (n == cap && !grow(c->gc, (void **)&out, &cap, sizeof(*out), 16)) {
      s = SCHEME_ERROR_OUT_OF_MEMORY;
      break;
    }
    out[n++] = (body_form){form, position, b};
  }
  scheme__gc_temp_free(pending);
  if (s != SCHEME_OK) {
    scheme__gc_temp_free(out);
    return s;
  }
  *forms = out;
  *count = n;
  *definitions = defined;
  return SCHEME_OK;
}

/*
 * A body: internal definitions, then expressions. The definitions become
 * local variables of the lambda, assigned in order.
 */
static scheme_status parse_body(compiler *c, const parse_task *t) {
  body_form *forms;
  size_t count, definitions;
  scheme_status s = flatten_body(c, t, &forms, &count, &definitions);
  if (s != SCHEME_OK)
    return s;
  lambda *l = t->scope;
  if (definitions == count)
    s = syntax_error(c, "body without expression", t->form, t->position);
  node *seq = NULL;
  if (s == SCHEME_OK) {
    seq = new_node(c, NODE_SEQUENCE, t->position, count);
    if (seq == NULL)
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  for (size_t k = 0; k < count && s == SCHEME_OK; k++) {
    scheme_value form = forms[k].form;
    if (forms[k].binding == NULL) {
      s = push_parse(c, PARSE_EXPRESSION, form, forms[k].position, l,
                     &seq->items[k], scheme_false());
      continue;
    }
    scheme_value name, value = scheme_false(), formals = scheme_false();
    scheme_value body = scheme_false();
    bool procedure;
    parse_definition(c, form, forms[k].position, &name, &value, &formals, &body,
                     &procedure);
    node *n = new_node(c, NODE_SET_LOCAL, forms[k].position, 1);
    if (n == NULL) {
      s = SCHEME_ERROR_OUT_OF_MEMORY;
      break;
    }
    n->binding = forms[k].binding;
    seq->items[k] = n;
    if (procedure) {
      s = parse_lambda(c, l, formals, body, name, form, forms[k].position,
                       &n->items[0]);
    } else {
      scheme_value rest = scheme_cdr(scheme_cdr(form));
      s = push_parse(c, PARSE_EXPRESSION, value,
                     car_position(c, rest, forms[k].position), l, &n->items[0],
                     name);
    }
  }
  scheme__gc_temp_free(forms);
  if (s == SCHEME_OK)
    *t->dest = seq;
  return s;
}

static scheme_status parse(compiler *c, scheme_value form, place position,
                           lambda *top) {
  scheme_status s = push_parse(c, PARSE_TOPLEVEL, form, position, top,
                               &top->body, scheme_false());
  while (s == SCHEME_OK && c->parse_count > 0 &&
         (s = scheme__budget_step(scheme__gc_budget(c->gc))) == SCHEME_OK) {
    parse_task t = c->parse_tasks[--c->parse_count];
    switch (t.kind) {
    case PARSE_EXPRESSION:
      s = parse_expression(c, &t);
      break;
    case PARSE_TOPLEVEL:
      s = parse_toplevel(c, &t);
      break;
    case PARSE_BODY:
      s = parse_body(c, &t);
      break;
    case PARSE_IMPORT:
      s = parse_import(c, &t);
      break;
    case PARSE_LIBRARY:
      s = parse_library(c, &t);
      break;
    }
  }
  return s;
}

/* Analysis. */

_Thread_local bool scheme__compiler_optimizes = true;

/* Whether a call applies a lambda expression to as many arguments. */
static bool is_let(const node *n) {
  const node *f = n->items[0];
  return f->kind == NODE_LAMBDA && !f->lambda->rest &&
         f->lambda->params == n->count - 1;
}

/*
 * Whether a lambda may be a loop: the value of a definition that is never
 * assigned and that the program only calls. Its one call from outside runs
 * its body in place, and its calls in tail position of that body jump back.
 */
static bool may_loop(const lambda *l) {
  return scheme__compiler_optimizes && l->self != NULL && !l->self->not_loop &&
         !l->rest;
}

typedef struct {
  node *node;
  lambda *scope; /* the innermost lambda around it */
  /* The outermost closure or loop whose result it gives, or NULL. */
  lambda *tail_upto;
} analysis_task;

typedef struct {
  analysis_task *tasks;
  size_t count;
  size_t cap;
  /* A lambda turned out not to be a loop, or a variable to name one. */
  bool demoted;
  scheme_gc *gc;
  scheme__budget *budget; /* its tasks are work */
} analysis;

static scheme_status push_analysis(analysis *a, node *n, lambda *scope,
                                   lambda *tail_upto) {
  if (n == NULL)
    return SCHEME_OK;
  if (a->count == a->cap &&
      !grow(a->gc, (void **)&a->tasks, &a->cap, sizeof(*a->tasks), 64))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  a->tasks[a->count++] = (analysis_task){n, scope, tail_upto};
  return SCHEME_OK;
}

static void demote(analysis *a, binding *b) {
  b->not_loop = true;
  a->demoted = true;
}

/* Whether the position is within the body of l, in tail position. */
static bool is_tail_of(const analysis_task *t, const lambda *l) {
  if (t->tail_upto == NULL)
    return false;
  for (const lambda *s = t->scope; s != NULL; s = s->parent) {
    if (s == l)
      return true;
    if (s == t->tail_upto || s->home == s)
      return false;
  }
  return false;
}

static bool is_within(const lambda *scope, const lambda *l) {
  for (; scope != NULL; scope = scope->parent) {
    if (scope == l)
      return true;
  }
  return false;
}

/*
 * Notes that a closure refers to b. The closures between it and the one
 * that runs the body of b's lambda keep b among their free variables.
 */
static scheme_status refer(scheme_gc *gc, lambda *scope, binding *b) {
  lambda *home = b->owner->home;
  bool crosses =
      scheme__compiler_optimizes ? scope->home != home : scope != b->owner;
  if (crosses)
    b->captured = true;
  for (lambda *l = scope->home; l != home; l = l->parent->home) {
    for (size_t k = 0; k < l->free_count; k++) {
      /* The closures further out have it as well. */
      if (l->free[k] == b)
        return SCHEME_OK;
    }
    if (l->free_count == l->free_cap &&
        !grow(gc, (void **)&l->free, &l->free_cap, sizeof(*l->free), 4))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    l->free[l->free_count++] = b;
  }
  return SCHEME_OK;
}

/* A call of a variable that may name a loop. */
static scheme_status analyze_loop_call(analysis *a, const analysis_task *t) {
  node *n = t->node;
  binding *b = n->items[0]->binding;
  lambda *l = b->value;
  if (n->count - 1 != l->params) {
    demote(a, b);
  } else if (is_tail_of(t, l)) {
    n->loop = LOOP_JUMP;
  } else if (!l->entered && t->scope->home == b->owner->home &&
             !is_within(t->scope, l)) {
    n->loop = LOOP_ENTER;
    l->entered = true;
    l->home = t->scope->home;
  } else {
    demote(a, b);
  }
  scheme_status s = SCHEME_OK;
  if (n->loop == LOOP_NONE) {
    for (size_t k = n->count; s == SCHEME_OK && k-- > 0;)
      s = push_analysis(a, n->items[k], t->scope, NULL);
    return s;
  }
  n->lambda = l;
  if (n->loop == LOOP_ENTER)
    s = push_analysis(a, l->body, l, t->tail_upto != NULL ? t->tail_upto : l);
  for (size_t k = n->count; s == SCHEME_OK && k-- > 1;)
    s = push_analysis(a, n->items[k], t->scope, NULL);
  return s;
}

/* One pass of analyze(), in the order of evaluation. */
static scheme_status analyze_pass(analysis *a, lambda *top) {
  top->home = top;
  scheme_status s = push_analysis(a, top->body, top, top);
  while (s == SCHEME_OK && a->count > 0 &&
         (s = scheme__budget_due(a->budget)) == SCHEME_OK) {
    scheme__budget_work(a->budget, 1);
    analysis_task t = a->tasks[--a->count];
    node *n = t.node;
    n->self = false;
    n->loop = LOOP_NONE;
    switch (n->kind) {
    case NODE_LOCAL: {
      binding *b = n->binding;
      b->referred = true;
      if (b->value != NULL && may_loop(b->value))
        demote(a, b);
      else if (scheme__compiler_optimizes && t.scope->home->self == b &&
               !b->assigned)
        n->self = true;
      else
        s = refer(a->gc, t.scope, b);
      continue;
    }
    case NODE_SET_LOCAL: {
      binding *b = n->binding;
      if (b->defined && !b->assigned && n->items[0]->kind == NODE_LAMBDA &&
          b->value == NULL) {
        b->value = n->items[0]->lambda;
        b->value->self = b;
        /* Earlier references took it for no loop; the next pass knows. */
        if (b->referred)
          a->demoted = true;
      }
      s = refer(a->gc, t.scope, b);
      /* The body of a loop is analyzed where it is entered. */
      if (s == SCHEME_OK && (b->value == NULL || !may_loop(b->value)))
        s = push_analysis(a, n->items[0], t.scope, NULL);
      continue;
    }
    case NODE_LAMBDA:
      n->lambda->home = n->lambda;
      s = push_analysis(a, n->lambda->body, n->lambda, n->lambda);
      continue;
    case NODE_IF:
      for (size_t k = 3; s == SCHEME_OK && k-- > 1;)
        s = push_analysis(a, n->items[k], t.scope, t.tail_upto);
      if (s == SCHEME_OK)
        s = push_analysis(a, n->items[0], t.scope, NULL);
      continue;
    case NODE_SEQUENCE:
      for (size_t k = n->count; s == SCHEME_OK && k-- > 0;)
        s = push_analysis(a, n->items[k], t.scope,
                          k + 1 == n->count ? t.tail_upto : NULL);
      continue;
    case NODE_CALL: {
      node *f = n->items[0];
      if (is_let(n)) {
        lambda *l = f->lambda;
        l->home = t.scope->home;
        s = push_analysis(a, l->body, l, t.tail_upto);
        for (size_t k = n->count; s == SCHEME_OK && k-- > 1;)
          s = push_analysis(a, n->items[k], t.scope, NULL);
        continue;
      }
      if (f->kind == NODE_LOCAL && f->binding->value != NULL &&
          may_loop(f->binding->value)) {
        s = analyze_loop_call(a, &t);
        continue;
      }
      break;
    }
    default:
      break;
    }
    for (size_t k = n->count; s == SCHEME_OK && k-- > 0;)
      s = push_analysis(a, n->items[k], t.scope, NULL);
  }
  return s;
}

/*
 * Finds the free variables of each closure, the variables that closures
 * capture, and the loops. A lambda called in place runs in the closure
 * around it, and so does a loop. Within the value of a definition that is
 * never assigned, the variable refers to the running closure. Passes repeat
 * until none finds that a lambda it took for a loop is none.
 */
static scheme_status analyze(compiler *c, lambda *top) {
  analysis a = {NULL, 0, 0, true, c->gc, scheme__gc_budget(c->gc)};
  scheme_status s = SCHEME_OK;
  while (s == SCHEME_OK && a.demoted) {
    a.demoted = false;
    a.count = 0;
    for (lambda *l = c->lambdas; l != NULL; l = l->next_allocated) {
      l->free_count = 0;
      l->entered = false;
      l->home = NULL;
      for (binding *b = l->bindings; b != NULL; b = b->next) {
        b->captured = false;
        b->referred = false;
      }
    }
    s = analyze_pass(&a, top);
    for (lambda *l = c->lambdas; s == SCHEME_OK && l != NULL;
         l = l->next_allocated) {
      if (may_loop(l) && !l->entered)
        demote(&a, l->self);
    }
  }
  scheme__gc_temp_free(a.tasks);
  return s;
}

/* Code generation. */

static scheme_status new_builder(compiler *c, lambda *l, builder **out) {
  if (c->builder_count == c->builder_cap &&
      !grow(c->gc, (void **)&c->builders, &c->builder_cap, sizeof(*c->builders),
            16))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  builder *b = scheme__gc_temp_malloc(c->gc, sizeof(*b));
  if (b == NULL)
    return SCHEME_ERROR_OUT_OF_MEMORY;
  *b = (builder){0};
  b->constant_index = idmap_new_counted(scheme__gc_counter(c->gc));
  if (b->constant_index == NULL) {
    scheme__gc_temp_free(b);
    return SCHEME_ERROR_OUT_OF_MEMORY;
  }
  b->gc = c->gc;
  b->lambda = l;
  b->root = (scheme__gc_root){NULL, 0, NULL};
  scheme__gc_push_root(c->gc, &b->root);
  c->builders[c->builder_count++] = b;
  *out = b;
  return SCHEME_OK;
}

/* Releases the innermost builder. */
static void drop_builder(compiler *c) {
  builder *b = c->builders[--c->builder_count];
  scheme__gc_pop_root(c->gc, &b->root);
  idmap_free(b->constant_index);
  scheme__gc_temp_free(b->code);
  scheme__gc_temp_free(b->constants);
  scheme__gc_temp_free(b->lines);
  scheme__gc_temp_free(b);
}

static scheme_status emit_word(builder *b, uint32_t word) {
  if (b->length >= SCHEME__OPERAND_MAX)
    return SCHEME_ERROR_RESTRICTION;
  if (b->length == b->code_cap &&
      !grow(b->gc, (void **)&b->code, &b->code_cap, sizeof(*b->code), 64))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  b->code[b->length++] = word;
  return SCHEME_OK;
}

/* Emits an instruction that changes the stack depth by delta. */
static scheme_status emit(builder *b, scheme__opcode op, size_t operand,
                          long delta) {
  if (operand > SCHEME__OPERAND_MAX)
    return SCHEME_ERROR_RESTRICTION;
  if (delta < 0) {
    assert(b->depth >= (size_t)-delta);
    b->depth -= (size_t)-delta;
  } else {
    b->depth += (size_t)delta;
    if (b->depth > b->max_depth)
      b->max_depth = b->depth;
  }
  return emit_word(b, scheme__instruction(op, (uint32_t)operand));
}

static void patch(builder *b, size_t at, size_t target) {
  b->code[at] =
      scheme__instruction(scheme__opcode_of(b->code[at]), (uint32_t)target);
}

static scheme_status add_constant(builder *b, scheme_value v, size_t *index);

/* Notes where the instruction at pc comes from, if it is known. */
static scheme_status mark_position_at(builder *b, place p, size_t pc) {
  if (p.line == 0)
    return SCHEME_OK;
  /* The name of the file, as a symbol, which the table shares. */
  size_t len = p.file != NULL ? strlen(p.file) : 0;
  if (p.file != b->file && p.file != NULL &&
      unicode_is_valid_utf8((const uint8_t *)p.file, len)) {
    scheme_value name;
    if (!scheme_intern_utf8(b->gc, (const uint8_t *)p.file, len, &name))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_status s = add_constant(b, name, &b->file_index);
    if (s != SCHEME_OK)
      return s;
    b->file = p.file;
  }
  if (b->line_count == b->line_cap &&
      !grow(b->gc, (void **)&b->lines, &b->line_cap, sizeof(*b->lines), 16))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  b->lines[b->line_count++] = (scheme__line){
      (uint32_t)pc, p.line < UINT32_MAX ? (uint32_t)p.line : UINT32_MAX,
      p.column < UINT32_MAX ? (uint32_t)p.column : UINT32_MAX,
      p.file != NULL && p.file == b->file ? (uint32_t)b->file_index
                                          : SCHEME__NO_FILE};
  return SCHEME_OK;
}

/* Notes where the next instruction comes from, if it is known. */
static scheme_status mark_position(builder *b, place p) {
  return mark_position_at(b, p, b->length);
}

static scheme_status add_constant(builder *b, scheme_value v, size_t *index) {
  uintptr_t found;
  if (idmap_get(b->constant_index, v, &found)) {
    *index = found - 1;
    return SCHEME_OK;
  }
  size_t n = b->root.count;
  if (n >= SCHEME__OPERAND_MAX)
    return SCHEME_ERROR_RESTRICTION;
  if (n == b->constant_cap) {
    if (!grow(b->gc, (void **)&b->constants, &b->constant_cap,
              sizeof(*b->constants), 16))
      return SCHEME_ERROR_OUT_OF_MEMORY;
    b->root.values = b->constants;
  }
  if (!idmap_put(b->constant_index, v, n + 1))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  b->constants[n] = v;
  b->root.count = n + 1;
  *index = n;
  return SCHEME_OK;
}

static scheme_status emit_constant(builder *b, scheme_value v) {
  size_t k;
  scheme_status s = add_constant(b, v, &k);
  return s != SCHEME_OK ? s : emit(b, SCHEME__OP_CONST, k, 1);
}

/* Leaves the value on the stack, drops it, or returns it. */
static scheme_status finish(builder *b, context ctx) {
  switch (ctx) {
  case CONTEXT_EFFECT:
    return emit(b, SCHEME__OP_POP, 0, -1);
  case CONTEXT_TAIL:
    return emit(b, SCHEME__OP_RETURN, 0, -1);
  case CONTEXT_VALUE:
    break;
  }
  return SCHEME_OK;
}

/* The unspecified value of assignments and one-armed conditionals. */
static scheme_status finish_unspecified(builder *b, context ctx) {
  if (ctx == CONTEXT_EFFECT)
    return SCHEME_OK;
  scheme_status s = emit_constant(b, scheme_unspecified());
  return s != SCHEME_OK ? s : finish(b, ctx);
}

/* Pushes where the variable lives: its slot, or the closure's copy. */
static scheme_status emit_location(builder *b, const binding *v) {
  if (v->owner == b->lambda)
    return emit(b, SCHEME__OP_LOCAL, v->slot, 1);
  for (size_t k = 0; k < b->lambda->free_count; k++) {
    if (b->lambda->free[k] == v)
      return emit(b, SCHEME__OP_FREE, k, 1);
  }
  assert(!"free variable not captured");
  /* Not a syntax error, which would need a message from the compiler. */
  return SCHEME_ERROR_RESTRICTION;
}

static scheme_status emit_load(builder *b, const binding *v, place position) {
  size_t name;
  scheme_status s;
  if (is_boxed(v)) {
    if ((s = emit_location(b, v)) != SCHEME_OK ||
        (s = add_constant(b, v->name, &name)) != SCHEME_OK ||
        (s = mark_position(b, position)) != SCHEME_OK)
      return s;
    return emit(b, SCHEME__OP_UNBOX, name, 0);
  }
  if (v->owner == b->lambda && v->defined) {
    if ((s = add_constant(b, v->name, &name)) != SCHEME_OK ||
        (s = mark_position(b, position)) != SCHEME_OK ||
        (s = emit(b, SCHEME__OP_LOCAL_CHECKED, v->slot, 1)) != SCHEME_OK)
      return s;
    return emit_word(b, (uint32_t)name);
  }
  return emit_location(b, v);
}

/*
 * The instruction that does a call inline, or -1: the operator is a global
 * variable that holds a standard procedure that has one, for as many
 * arguments.
 */
static int inline_op(const node *n) {
  const node *f = n->items[0];
  if (f->kind != NODE_GLOBAL)
    return -1;
  scheme_value v = scheme__cell_of(f->value)->value;
  if (scheme_type_of(v) != SCHEME_TYPE_PRIMITIVE)
    return -1;
  int op = scheme__primitive_of(v)->op;
  return op >= 0 && scheme__inline_argc((scheme__opcode)op) == n->count - 1
             ? op
             : -1;
}

/* Whether an inline call takes its second argument as a constant. */
static bool has_constant_operand(const node *n) {
  return scheme__has_constant_variant((scheme__opcode)inline_op(n)) &&
         n->items[2]->kind == NODE_CONST;
}

static scheme_status push_gen(compiler *c, gen_kind kind, node *n, builder *b,
                              context ctx) {
  if (c->gen_count == c->gen_cap &&
      !grow(c->gc, (void **)&c->gen_tasks, &c->gen_cap, sizeof(*c->gen_tasks),
            64))
    return SCHEME_ERROR_OUT_OF_MEMORY;
  c->gen_tasks[c->gen_count++] = (gen_task){kind, n, b, ctx};
  return SCHEME_OK;
}

/*
 * Moves the arguments into the slots of l's variables from first on, and
 * boxes the variables that need it. The other slots hold no value yet:
 * entering a frame, also by a call of the procedure to itself, clears all
 * of them; within a loop, they are cleared here.
 */
static scheme_status bind_variables(builder *b, const lambda *l, size_t first) {
  size_t params = l->params;
  scheme_status s = SCHEME_OK;
  for (size_t k = params; s == SCHEME_OK && k-- > 0;)
    s = emit(b, SCHEME__OP_SET_LOCAL, first + k, -1);
  for (binding *v = l->bindings; v != NULL && s == SCHEME_OK; v = v->next) {
    if (!scheme_is_false(v->macro))
      continue;
    bool param = v->slot < first + params;
    if (is_boxed(v))
      s = emit(b, param ? SCHEME__OP_BOX_LOCAL : SCHEME__OP_NEW_BOX, v->slot,
               0);
    else if (!param && b->loops > 0 && v->defined &&
             (v->value == NULL || !may_loop(v->value)))
      s = emit(b, SCHEME__OP_CLEAR_LOCAL, v->slot, 0);
  }
  return s;
}

/* Gives l's variables slots of the frame from n->jump on. */
static scheme_status place_variables(node *n, builder *b, lambda *l) {
  lambda *frame = b->lambda;
  size_t first = frame->slots;
  if (l->slots > SCHEME__OPERAND_MAX - first)
    return SCHEME_ERROR_RESTRICTION;
  for (binding *v = l->bindings; v != NULL; v = v->next) {
    if (scheme_is_false(v->macro)) {
      v->owner = frame;
      v->slot += first;
    }
  }
  frame->slots += l->slots;
  n->jump = first;
  return SCHEME_OK;
}

/*
 * Generates the call that enters a loop: its variables become slots of the
 * frame, and its body runs in place, in the context of the call.
 */
static scheme_status gen_loop_start(compiler *c, node *n, builder *b,
                                    context ctx) {
  lambda *l = n->lambda;
  scheme_status s = place_variables(n, b, l);
  if (s == SCHEME_OK)
    s = push_gen(c, GEN_LOOP_END, n, b, ctx);
  if (s == SCHEME_OK)
    s = push_gen(c, GEN_EXPRESSION, l->body, b, ctx);
  if (s == SCHEME_OK)
    s = push_gen(c, GEN_LOOP_HEAD, n, b, ctx);
  for (size_t k = n->count; s == SCHEME_OK && k-- > 1;)
    s = push_gen(c, GEN_EXPRESSION, n->items[k], b, CONTEXT_VALUE);
  return s;
}

/* A jump back to the head of a loop, with the arguments on the stack. */
static scheme_status gen_loop_jump(const gen_task *t) {
  builder *b = t->builder;
  lambda *l = t->node->lambda;
  scheme_status s = emit(b, SCHEME__OP_LOOP, l->head, -(long)l->params);
  /* What follows is not reached, but counts on the value. */
  if (s == SCHEME_OK && t->context == CONTEXT_VALUE)
    b->depth++;
  return s;
}

/*
 * Generates a call of a lambda expression without a closure: its variables
 * become slots of the frame it is called in, which runs its body.
 */
static scheme_status gen_let_start(compiler *c, node *n, builder *b,
                                   context ctx) {
  lambda *l = n->items[0]->lambda;
  scheme_status s = place_variables(n, b, l);
  if (s == SCHEME_OK)
    s = push_gen(c, GEN_EXPRESSION, l->body, b, ctx);
  if (s == SCHEME_OK)
    s = push_gen(c, GEN_LET_BIND, n, b, ctx);
  for (size_t k = n->count; s == SCHEME_OK && k-- > 1;)
    s = push_gen(c, GEN_EXPRESSION, n->items[k], b, CONTEXT_VALUE);
  return s;
}

static scheme_status gen_lambda_start(compiler *c, node *n, builder *b,
                                      context ctx) {
  lambda *l = n->lambda;
  builder *inner;
  scheme_status s = new_builder(c, l, &inner);
  if (s != SCHEME_OK)
    return s;
  size_t params = l->params + (l->rest ? 1 : 0);
  for (binding *v = l->bindings; v != NULL && s == SCHEME_OK; v = v->next) {
    if (is_boxed(v))
      s = emit(inner,
               v->slot < params ? SCHEME__OP_BOX_LOCAL : SCHEME__OP_NEW_BOX,
               v->slot, 0);
  }
  if (s == SCHEME_OK)
    s = push_gen(c, GEN_LAMBDA_DONE, n, b, ctx);
  if (s == SCHEME_OK)
    s = push_gen(c, GEN_EXPRESSION, l->body, inner, CONTEXT_TAIL);
  return s;
}

/* Turns the innermost builder into a code object and releases it. */
static scheme_status finish_code(compiler *c, scheme_value *out) {
  builder *b = c->builders[c->builder_count - 1];
  lambda *l = b->lambda;
  size_t params = l->params + (l->rest ? 1 : 0);
  scheme__code_template t = {b->code,           b->length,    b->lines,
                             b->line_count,     b->constants, b->root.count,
                             l->name,           l->params,    l->rest,
                             l->slots - params, b->max_depth};
  bool ok = scheme__make_code(c->gc, &t, out);
  drop_builder(c);
  return status_of(ok);
}

static scheme_status gen_lambda_done(compiler *c, const gen_task *t) {
  scheme_value code;
  scheme_status s = finish_code(c, &code);
  if (s != SCHEME_OK)
    return s;
  builder *b = t->builder;
  lambda *l = t->node->lambda;
  if (l->free_count == 0) {
    scheme_value closure;
    SCHEME_GC_PROTECT(c->gc, code);
    bool ok = scheme__make_closure(c->gc, code, 0, &closure);
    SCHEME_GC_UNPROTECT(c->gc, code);
    if (!ok)
      return SCHEME_ERROR_OUT_OF_MEMORY;
    s = emit_constant(b, closure);
    return s != SCHEME_OK ? s : finish(b, t->context);
  }
  size_t k;
  if ((s = add_constant(b, code, &k)) != SCHEME_OK)
    return s;
  for (size_t i = 0; i < l->free_count; i++) {
    if ((s = emit_location(b, l->free[i])) != SCHEME_OK)
      return s;
  }
  if ((s = emit(b, SCHEME__OP_MAKE_CLOSURE, k, 1 - (long)l->free_count)) !=
          SCHEME_OK ||
      (s = emit_word(b, (uint32_t)l->free_count)) != SCHEME_OK)
    return s;
  return finish(b, t->context);
}

static scheme_status gen_expression(compiler *c, const gen_task *t) {
  node *n = t->node;
  builder *b = t->builder;
  context ctx = t->context;
  scheme_status s = SCHEME_OK;
  switch (n->kind) {
  case NODE_CONST:
    if (ctx == CONTEXT_EFFECT)
      return SCHEME_OK;
    s = emit_constant(b, n->value);
    return s != SCHEME_OK ? s : finish(b, ctx);
  case NODE_LOCAL:
    if (n->self)
      s = ctx == CONTEXT_EFFECT ? SCHEME_OK : emit(b, SCHEME__OP_SELF, 0, 1);
    else
      s = emit_load(b, n->binding, n->position);
    return s != SCHEME_OK ? s : finish(b, ctx);
  case NODE_GLOBAL: {
    size_t k;
    if ((s = add_constant(b, n->value, &k)) != SCHEME_OK ||
        (s = mark_position(b, n->position)) != SCHEME_OK ||
        (s = emit(b, SCHEME__OP_GLOBAL, k, 1)) != SCHEME_OK)
      return s;
    return finish(b, ctx);
  }
  case NODE_SET_LOCAL:
    /* A loop needs no closure. */
    if (n->binding->value != NULL && may_loop(n->binding->value))
      return finish_unspecified(b, ctx);
    if (is_boxed(n->binding) && (s = emit_location(b, n->binding)) != SCHEME_OK)
      return s;
    /* Fall through. */
  case NODE_SET_GLOBAL:
  case NODE_DEFINE_GLOBAL:
    if ((s = push_gen(c, GEN_SET_DONE, n, b, ctx)) != SCHEME_OK)
      return s;
    return push_gen(c, GEN_EXPRESSION, n->items[0], b, CONTEXT_VALUE);
  case NODE_IF:
    if ((s = push_gen(c, GEN_IF_DONE, n, b, ctx)) != SCHEME_OK)
      return s;
    if (n->items[2] != NULL &&
        (s = push_gen(c, GEN_EXPRESSION, n->items[2], b, ctx)) != SCHEME_OK)
      return s;
    if ((s = push_gen(c, GEN_IF_CONSEQUENT_DONE, n, b, ctx)) != SCHEME_OK ||
        (s = push_gen(c, GEN_EXPRESSION, n->items[1], b, ctx)) != SCHEME_OK ||
        (s = push_gen(c, GEN_IF_TEST_DONE, n, b, ctx)) != SCHEME_OK)
      return s;
    return push_gen(c, GEN_EXPRESSION, n->items[0], b, CONTEXT_VALUE);
  case NODE_SEQUENCE:
    for (size_t k = n->count; k-- > 0;) {
      context item = k + 1 == n->count ? ctx : CONTEXT_EFFECT;
      if ((s = push_gen(c, GEN_EXPRESSION, n->items[k], b, item)) != SCHEME_OK)
        return s;
    }
    return SCHEME_OK;
  case NODE_CALL:
    if (n->loop == LOOP_ENTER)
      return gen_loop_start(c, n, b, ctx);
    if (n->loop == LOOP_JUMP) {
      if ((s = push_gen(c, GEN_LOOP_JUMP, n, b, ctx)) != SCHEME_OK)
        return s;
      for (size_t k = n->count; k-- > 1;) {
        if ((s = push_gen(c, GEN_EXPRESSION, n->items[k], b, CONTEXT_VALUE)) !=
            SCHEME_OK)
          return s;
      }
      return SCHEME_OK;
    }
    if (is_let(n))
      return gen_let_start(c, n, b, ctx);
    if (inline_op(n) >= 0) {
      if ((s = push_gen(c, GEN_INLINE_DONE, n, b, ctx)) != SCHEME_OK)
        return s;
      /* A constant operand goes into the instruction. */
      size_t last = has_constant_operand(n) ? n->count - 1 : n->count;
      for (size_t k = last; k-- > 1;) {
        if ((s = push_gen(c, GEN_EXPRESSION, n->items[k], b, CONTEXT_VALUE)) !=
            SCHEME_OK)
          return s;
      }
      return SCHEME_OK;
    }
    if (ctx != CONTEXT_TAIL &&
        (s = emit(b, SCHEME__OP_FRAME, 0, 3)) != SCHEME_OK)
      return s;
    if ((s = push_gen(c, GEN_CALL_DONE, n, b, ctx)) != SCHEME_OK)
      return s;
    for (size_t k = n->count; k-- > 0;) {
      if ((s = push_gen(c, GEN_EXPRESSION, n->items[k], b, CONTEXT_VALUE)) !=
          SCHEME_OK)
        return s;
    }
    return SCHEME_OK;
  case NODE_LAMBDA:
    return gen_lambda_start(c, n, b, ctx);
  }
  return SCHEME_OK;
}

static scheme_status gen_set_done(const gen_task *t) {
  node *n = t->node;
  builder *b = t->builder;
  scheme_status s;
  size_t k;
  switch (n->kind) {
  case NODE_SET_LOCAL:
    s = is_boxed(n->binding)
            ? emit(b, SCHEME__OP_SET_BOX, 0, -2)
            : emit(b, SCHEME__OP_SET_LOCAL, n->binding->slot, -1);
    break;
  case NODE_SET_GLOBAL:
    if ((s = add_constant(b, n->value, &k)) == SCHEME_OK &&
        (s = mark_position(b, n->position)) == SCHEME_OK)
      s = emit(b, SCHEME__OP_SET_GLOBAL, k, -1);
    break;
  default:
    if ((s = add_constant(b, n->value, &k)) == SCHEME_OK)
      s = emit(b, SCHEME__OP_DEFINE_GLOBAL, k, -1);
    break;
  }
  return s != SCHEME_OK ? s : finish_unspecified(b, t->context);
}

static scheme_status gen_step(compiler *c, const gen_task *t) {
  node *n = t->node;
  builder *b = t->builder;
  scheme_status s;
  switch (t->kind) {
  case GEN_EXPRESSION:
    return gen_expression(c, t);
  case GEN_IF_TEST_DONE:
    n->jump = b->length;
    s = emit(b, SCHEME__OP_JUMP_IF_FALSE, 0, -1);
    n->depth = b->depth;
    return s;
  case GEN_IF_CONSEQUENT_DONE: {
    size_t test_jump = n->jump;
    if (t->context != CONTEXT_TAIL) {
      n->jump = b->length;
      if ((s = emit(b, SCHEME__OP_JUMP, 0, 0)) != SCHEME_OK)
        return s;
    }
    patch(b, test_jump, b->length);
    b->depth = n->depth;
    if (n->items[2] == NULL)
      return finish_unspecified(b, t->context);
    return SCHEME_OK;
  }
  case GEN_IF_DONE:
    if (t->context != CONTEXT_TAIL)
      patch(b, n->jump, b->length);
    return SCHEME_OK;
  case GEN_SET_DONE:
    return gen_set_done(t);
  case GEN_CALL_DONE: {
    size_t argc = n->count - 1;
    if ((s = mark_position(b, n->position)) != SCHEME_OK)
      return s;
    if (t->context == CONTEXT_TAIL)
      return emit(b, SCHEME__OP_TAIL_CALL, argc, -(long)argc - 1);
    s = emit(b, SCHEME__OP_CALL, argc, -(long)argc - 3);
    if (s == SCHEME_OK && t->context == CONTEXT_EFFECT)
      s = emit(b, SCHEME__OP_POP, 0, -1);
    return s;
  }
  case GEN_INLINE_DONE: {
    size_t argc = n->count - 1, k;
    if ((s = add_constant(b, n->items[0]->value, &k)) != SCHEME_OK ||
        (s = mark_position(b, n->position)) != SCHEME_OK)
      return s;
    bool constant = has_constant_operand(n);
    size_t on_stack = constant ? argc - 1 : argc;
    /* Room for the constant and for calling the variable instead. */
    if (b->depth + 1 + SCHEME__INLINE_EXTRA > b->max_depth)
      b->max_depth = b->depth + 1 + SCHEME__INLINE_EXTRA;
    scheme__opcode op = (scheme__opcode)inline_op(n);
    if (constant)
      op = op - SCHEME__OP_ADD + SCHEME__OP_ADD_K;
    size_t procedure, operand = 0;
    if ((s = add_constant(b, scheme__cell_of(n->items[0]->value)->value,
                          &procedure)) != SCHEME_OK ||
        (constant &&
         (s = add_constant(b, n->items[2]->value, &operand)) != SCHEME_OK) ||
        (s = emit(b, op, k, 1 - (long)on_stack)) != SCHEME_OK ||
        (s = emit_word(b, (uint32_t)procedure)) != SCHEME_OK ||
        (constant && (s = emit_word(b, (uint32_t)operand)) != SCHEME_OK))
      return s;
    /*
     * Calling the variable instead returns past the words after the
     * instruction, so that the last of them tells the call's position.
     */
    if ((s = mark_position_at(b, n->position, b->length - 1)) != SCHEME_OK)
      return s;
    return finish(b, t->context);
  }
  case GEN_LET_BIND:
    return bind_variables(b, n->items[0]->lambda, n->jump);
  case GEN_LOOP_HEAD:
    b->loops++;
    if ((s = emit(b, SCHEME__OP_ITERATE, 0, 0)) != SCHEME_OK)
      return s;
    n->lambda->head = b->length;
    return bind_variables(b, n->lambda, n->jump);
  case GEN_LOOP_END:
    b->loops--;
    return SCHEME_OK;
  case GEN_LOOP_JUMP:
    return gen_loop_jump(t);
  case GEN_LAMBDA_DONE:
    return gen_lambda_done(c, t);
  }
  return SCHEME_OK;
}

static scheme_status generate(compiler *c, lambda *top, scheme_value *out) {
  builder *b;
  scheme_status s = new_builder(c, top, &b);
  if (s == SCHEME_OK)
    s = push_gen(c, GEN_EXPRESSION, top->body, b, CONTEXT_TAIL);
  while (s == SCHEME_OK && c->gen_count > 0) {
    gen_task t = c->gen_tasks[--c->gen_count];
    s = gen_step(c, &t);
  }
  scheme_value code = scheme_false();
  if (s == SCHEME_OK)
    s = finish_code(c, &code);
  if (s == SCHEME_OK) {
    SCHEME_GC_PROTECT(c->gc, code);
    s = status_of(scheme__make_closure(c->gc, code, 0, out));
    SCHEME_GC_UNPROTECT(c->gc, code);
  }
  return s;
}

scheme_status scheme_compile(scheme_gc *gc, scheme_value env, scheme_value form,
                             const scheme_source_map *map, scheme_value *out,
                             scheme_syntax_error *error) {
  compiler c;
  memset(&c, 0, sizeof(c));
  /* The compiler keeps values in structures of its own. */
  scheme__gc_inhibit(gc);
  c.gc = gc;
  c.env = env;
  c.map = map;
  c.error = error;
  for (int k = 0; k < SYMBOL_COUNT; k++)
    c.symbols[k] = scheme_false();
  c.system = scheme__environment_of(env)->system;
  if (scheme_is_false(c.system))
    c.system = env;

  SCHEME_GC_PROTECT(gc, form);
  SCHEME_GC_PROTECT(gc, env);
  scheme__gc_root symbol_root = {c.symbols, SYMBOL_COUNT, NULL};
  scheme__gc_push_root(gc, &symbol_root);
  scheme__rooted_init(gc, &c.keep);

  scheme_status s = SCHEME_OK;
  for (int k = 0; k < SYMBOL_COUNT && s == SCHEME_OK; k++) {
    const char *name = SYMBOLS[k];
    s = status_of(scheme_intern_utf8(gc, (const uint8_t *)name, strlen(name),
                                     &c.symbols[k]));
  }
  if (s == SCHEME_OK)
    s = kcons(&c, scheme_false(), scheme_false(), &c.token);

  lambda *top = NULL;
  if (s == SCHEME_OK) {
    /* #t names a top-level form for traces. */
    top = new_lambda(&c, NULL, scheme_true());
    if (top == NULL)
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  if (s == SCHEME_OK) {
    place position = NO_POSITION;
    find_in(map, form, false, &position);
    s = parse(&c, form, position, top);
  }
  if (s == SCHEME_OK)
    s = analyze(&c, top);
  if (s == SCHEME_OK)
    s = generate(&c, top, out);
  /* A failed compilation leaves the environments as they were. */
  if (s != SCHEME_OK)
    undo_changes(&c);

  while (c.builder_count > 0)
    drop_builder(&c);
  scheme__rooted_release(gc, &c.keep);
  scheme__gc_pop_root(gc, &symbol_root);
  SCHEME_GC_UNPROTECT(gc, env);
  SCHEME_GC_UNPROTECT(gc, form);

  for (lambda *l = c.lambdas; l != NULL; l = l->next_allocated)
    scheme__gc_temp_free(l->free);
  while (c.arena != NULL) {
    arena_chunk *next = c.arena->next;
    scheme__gc_release(gc, c.arena, sizeof(*c.arena) + c.arena->cap);
    c.arena = next;
  }
  while (c.files != NULL) {
    source_file *next = c.files->next;
    scheme_source_map_free(c.files->map);
    free(c.files);
    c.files = next;
  }
  scheme__gc_temp_free(c.parse_tasks);
  scheme__gc_temp_free(c.gen_tasks);
  scheme__gc_temp_free(c.builders);
  scheme__gc_temp_free(c.changes);
  scheme__gc_allow(gc);
  return s;
}
