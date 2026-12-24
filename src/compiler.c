#include "compiler.h"

#include "bytecode.h"
#include "environment.h"
#include "idmap.h"
#include "procedure.h"
#include "str.h"
#include "symbol.h"
#include "syntax.h"
#include "vector.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/*
 * The compiler works in two passes. The first turns the form into a tree of
 * nodes and resolves every variable, which tells which local variables are
 * captured by closures or assigned. The second generates the code. Both use
 * explicit stacks of tasks instead of recursion.
 */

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
    bool assigned;              /* by set! */
    bool defined;               /* by an internal definition */
    bool captured;              /* referred to by an inner lambda */
    scheme_value macro;         /* a macro, or #f for a variable */
    struct binding *next;       /* in the owner, the newest first */
} binding;

struct lambda {
    lambda *parent;
    lambda *next_allocated;
    binding *bindings;
    size_t params;
    bool rest;
    size_t slots;
    binding **free;             /* in the order of the closure's slots */
    size_t free_count;
    size_t free_cap;
    scheme_value name;
    struct node *body;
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

typedef struct node {
    node_kind kind;
    scheme_lexer_position position;
    scheme_value value;         /* the constant, or the global's cell */
    binding *binding;
    lambda *lambda;
    /* The value of an assignment; test, consequent and alternative; the
     * expressions of a sequence; operator and operands. */
    struct node **items;
    size_t count;
    /* Code generation: a jump to patch, and the stack depth to restore. */
    size_t jump;
    size_t depth;
} node;

enum {
    KEY_QUOTE, KEY_LAMBDA, KEY_IF, KEY_SET, KEY_DEFINE, KEY_BEGIN,
    KEY_DEFINE_SYNTAX, KEY_LET_SYNTAX, KEY_LETREC_SYNTAX, KEY_SYNTAX_RULES,
    KEY_SYNTAX_ERROR, KEY_LET, KEY_LET_STAR, KEY_LETREC, KEY_LETREC_STAR,
    KEY_COND, KEY_CASE, KEY_AND, KEY_OR, KEY_WHEN, KEY_UNLESS, KEY_DO,
    KEY_QUASIQUOTE, KEY_COUNT,
    /* Auxiliary syntax, which is not a keyword of its own. */
    SYM_ELSE = KEY_COUNT, SYM_ARROW, SYM_UNQUOTE, SYM_UNQUOTE_SPLICING,
    SYMBOL_COUNT,
    /* What head_of() returns for a macro use. */
    HEAD_MACRO = SYMBOL_COUNT
};

static const char *const SYMBOLS[SYMBOL_COUNT] = {
    "quote", "lambda", "if", "set!", "define", "begin", "define-syntax",
    "let-syntax", "letrec-syntax", "syntax-rules", "syntax-error", "let",
    "let*", "letrec", "letrec*", "cond", "case", "and", "or", "when",
    "unless", "do", "quasiquote", "else", "=>", "unquote", "unquote-splicing"
};

typedef enum { PARSE_EXPRESSION, PARSE_TOPLEVEL, PARSE_BODY } parse_kind;

typedef struct {
    parse_kind kind;
    scheme_value form;
    scheme_lexer_position position;
    lambda *scope;
    node **dest;
    scheme_value name;          /* for a lambda, the variable it defines */
} parse_task;

typedef enum { CONTEXT_VALUE, CONTEXT_EFFECT, CONTEXT_TAIL } context;

typedef struct {
    lambda *lambda;
    uint32_t *code;
    size_t length;
    size_t code_cap;
    scheme_value *constants;
    size_t constant_cap;
    scheme__gc_root root;       /* over the constants */
    idmap *constant_index;      /* constant to index plus one */
    scheme__line *lines;
    size_t line_count;
    size_t line_cap;
    size_t depth;
    size_t max_depth;
} builder;

typedef enum {
    GEN_EXPRESSION,
    GEN_IF_TEST_DONE,
    GEN_IF_CONSEQUENT_DONE,
    GEN_IF_DONE,
    GEN_SET_DONE,
    GEN_CALL_DONE,
    GEN_LAMBDA_DONE
} gen_kind;

typedef struct {
    gen_kind kind;
    node *node;
    builder *builder;
    context context;
    builder *inner;
} gen_task;

typedef struct {
    scheme_gc *gc;
    scheme_value env;
    const scheme_source_map *map;
    scheme_syntax_error *error;
    scheme_value symbols[SYMBOL_COUNT];
    scheme_value system;        /* where core identifiers refer to */
    scheme_value token;         /* identifies this compilation */
    scheme__rooted keep;        /* what the compilation creates */
    arena_chunk *arena;
    lambda *lambdas;

    parse_task *parse_tasks;
    size_t parse_count;
    size_t parse_cap;

    gen_task *gen_tasks;
    size_t gen_count;
    size_t gen_cap;
    builder **builders;         /* live builders, innermost last */
    size_t builder_count;
    size_t builder_cap;
} compiler;

static const scheme_lexer_position NO_POSITION = { 0, 0 };

static scheme_status status_of(bool ok)
{
    return ok ? SCHEME_OK : SCHEME_ERROR_OUT_OF_MEMORY;
}

/* Doubles the capacity of an array of items of the given size. */
static bool grow(void **items, size_t *cap, size_t size, size_t initial)
{
    size_t n = *cap != 0 ? *cap * 2 : initial;
    if (n > SIZE_MAX / size)
        return false;
    void *p = realloc(*items, n * size);
    if (p == NULL)
        return false;
    *items = p;
    *cap = n;
    return true;
}

/* Zeroed memory that lives until the compilation ends. */
static void *allocate(compiler *c, size_t size)
{
    size_t align = sizeof(max_align_t);
    if (size > SIZE_MAX - align)
        return NULL;
    size = (size + align - 1) / align * align;
    arena_chunk *chunk = c->arena;
    if (chunk == NULL || chunk->cap - chunk->used < size) {
        size_t cap = size > 65536 ? size : 65536;
        chunk = malloc(sizeof(*chunk) + cap);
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
                                  scheme_value form,
                                  scheme_lexer_position position)
{
    if (c->error != NULL) {
        scheme_value datum;
        if (scheme__syntax_to_datum(c->gc, &c->keep, form, &datum)
            != SCHEME_OK)
            datum = form;
        c->error->message = message;
        c->error->form = datum;
        c->error->position = position;
    }
    return SCHEME_ERROR_SYNTAX;
}

/* Where the car of a pair was read, or the fallback, as in expansions. */
static scheme_lexer_position car_position(const compiler *c,
                                          scheme_value pair,
                                          scheme_lexer_position fallback)
{
    scheme_lexer_position p;
    if (c->map != NULL && scheme_source_map_find_car(c->map, pair, &p))
        return p;
    return fallback;
}

/* The length of a proper list; false for other values. */
static bool list_length(scheme_value v, size_t *out)
{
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
    return scheme_is_empty_list(v);
}

static scheme_value second(scheme_value list)
{
    return scheme_car(scheme_cdr(list));
}

static binding *lookup(lambda *scope, scheme_value name)
{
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
    scheme_value symbol;        /* the global name */
    scheme_value env;           /* the environment it is global in */
    scheme_value macro;         /* a macro, or #f */
    int keyword;                /* a keyword, or -1 */
} denotation;

/*
 * Resolves an identifier in a scope and global environment. A renamed
 * identifier that is not bound as such refers to what its original
 * identifier refers to where the macro that inserted it was defined.
 */
static void resolve_in(const compiler *c, lambda *scope, scheme_value env,
                       scheme_value id, denotation *d)
{
    for (;;) {
        binding *b = lookup(scope, id);
        if (b != NULL) {
            *d = (denotation){ b, scheme_false(), env, b->macro, -1 };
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
    *d = (denotation){ NULL, id, env, scheme_false(), -1 };
    for (int k = 0; k < KEY_COUNT; k++) {
        if (scheme_is_eq(id, c->symbols[k])) {
            d->keyword = k;
            return;
        }
    }
    scheme_value cell;
    if (scheme__environment_find(env, id, &cell)
        && scheme__is_macro(scheme__cell_of(cell)->value))
        d->macro = scheme__cell_of(cell)->value;
}

static void resolve(const compiler *c, lambda *scope, scheme_value id,
                    denotation *d)
{
    resolve_in(c, scope, c->env, id, d);
}

/*
 * The keyword a form starts with, or HEAD_MACRO with *macro set for a
 * macro use; -1 for other forms.
 */
static int head_of(const compiler *c, lambda *scope, scheme_value form,
                   scheme_value *macro)
{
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

static int keyword_of(const compiler *c, lambda *scope, scheme_value form)
{
    scheme_value macro = scheme_false();
    int k = head_of(c, scope, form, &macro);
    return k == HEAD_MACRO ? -1 : k;
}

/* Whether an identifier is free and has the given name, such as else. */
static bool is_aux(const compiler *c, lambda *scope, scheme_value id,
                   int which)
{
    if (!scheme__is_identifier(id))
        return false;
    denotation d;
    resolve(c, scope, id, &d);
    return d.binding == NULL && scheme_is_eq(d.symbol, c->symbols[which]);
}

static int keyword_index(const compiler *c, scheme_value symbol)
{
    for (int k = 0; k < KEY_COUNT; k++) {
        if (scheme_is_eq(symbol, c->symbols[k]))
            return k;
    }
    return -1;
}

/* Whether the binding belongs to scope or a lambda around it. */
static bool is_visible(lambda *scope, const binding *b)
{
    for (lambda *l = scope; l != NULL; l = l->parent) {
        if (l == b->owner)
            return true;
    }
    return false;
}

/* Records that scope refers to b, which may belong to an outer lambda. */
static scheme_status capture(lambda *scope, binding *b)
{
    for (lambda *l = scope; l != b->owner; l = l->parent) {
        b->captured = true;
        for (size_t k = 0; k < l->free_count; k++) {
            /* The lambdas further out have it as well. */
            if (l->free[k] == b)
                return SCHEME_OK;
        }
        if (l->free_count == l->free_cap
            && !grow((void **)&l->free, &l->free_cap, sizeof(*l->free), 4))
            return SCHEME_ERROR_OUT_OF_MEMORY;
        l->free[l->free_count++] = b;
    }
    return SCHEME_OK;
}

/*
 * Continuations copy the stack, so a variable that set! assigns lives in a
 * box: resuming a continuation must not restore its old value. Closures
 * copy captured variables, so those that are defined later need boxes, too.
 */
static bool is_boxed(const binding *b)
{
    return b->assigned || (b->captured && b->defined);
}

static node *new_node(compiler *c, node_kind kind,
                      scheme_lexer_position position, size_t count)
{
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

static lambda *new_lambda(compiler *c, lambda *parent, scheme_value name)
{
    lambda *l = allocate(c, sizeof(*l));
    if (l == NULL)
        return NULL;
    l->parent = parent;
    l->name = scheme__is_identifier(name) ? scheme__identifier_symbol(name)
                                          : name;
    l->next_allocated = c->lambdas;
    c->lambdas = l;
    return l;
}

static binding *add_binding(compiler *c, lambda *l, scheme_value name)
{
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
                                  scheme_value macro)
{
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

static scheme_status push_parse(compiler *c, parse_kind kind,
                                scheme_value form,
                                scheme_lexer_position position,
                                lambda *scope, node **dest,
                                scheme_value name)
{
    if (c->parse_count == c->parse_cap
        && !grow((void **)&c->parse_tasks, &c->parse_cap,
                 sizeof(*c->parse_tasks), 64))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    c->parse_tasks[c->parse_count++] =
        (parse_task){ kind, form, position, scope, dest, name };
    return SCHEME_OK;
}

typedef struct {
    scheme_value *items;
    size_t depth;
    size_t cap;
} value_stack;

/* Marks v immutable and schedules its elements, unless it is marked. */
static bool visit_constant(value_stack *st, scheme_value v)
{
    if (!scheme__is_object(v) || scheme_is_immutable(v))
        return true;
    scheme_set_immutable(v);
    if (!scheme_is_pair(v) && !scheme_is_vector(v))
        return true;
    if (st->depth == st->cap
        && !grow((void **)&st->items, &st->cap, sizeof(*st->items), 64))
        return false;
    st->items[st->depth++] = v;
    return true;
}

/* Makes a literal constant immutable, together with everything in it. */
static scheme_status make_immutable(scheme_value datum)
{
    value_stack st = { NULL, 0, 0 };
    bool ok = visit_constant(&st, datum);
    while (ok && st.depth > 0) {
        scheme_value v = st.items[--st.depth];
        if (scheme_is_pair(v)) {
            ok = visit_constant(&st, scheme_car(v))
                 && visit_constant(&st, scheme_cdr(v));
        } else {
            for (size_t k = 0; ok && k < scheme_vector_length(v); k++)
                ok = visit_constant(&st, scheme_vector_ref(v, k));
        }
    }
    free(st.items);
    return status_of(ok);
}

/*
 * Creates a lambda node for the given formals and body, and schedules the
 * body for parsing.
 */
static scheme_status parse_lambda(compiler *c, lambda *scope,
                                  scheme_value formals, scheme_value body,
                                  scheme_value name, scheme_value form,
                                  scheme_lexer_position position,
                                  node **dest)
{
    lambda *l = new_lambda(c, scope, name);
    node *n = new_node(c, NODE_LAMBDA, position, 0);
    if (l == NULL || n == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    n->lambda = l;

    scheme_value f = formals;
    for (; scheme_is_pair(f); f = scheme_cdr(f)) {
        scheme_value param = scheme_car(f);
        if (!scheme__is_identifier(param))
            return syntax_error(c, "parameter is not an identifier", form,
                                position);
        for (binding *b = l->bindings; b != NULL; b = b->next) {
            if (scheme_is_eq(b->name, param))
                return syntax_error(c, "duplicate parameter", form,
                                    position);
        }
        if (add_binding(c, l, param) == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        l->params++;
        if (l->params > SCHEME__OPERAND_MAX)
            return SCHEME_ERROR_RESTRICTION;
    }
    if (scheme__is_identifier(f)) {
        for (binding *b = l->bindings; b != NULL; b = b->next) {
            if (scheme_is_eq(b->name, f))
                return syntax_error(c, "duplicate parameter", form,
                                    position);
        }
        if (add_binding(c, l, f) == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        l->rest = true;
    } else if (!scheme_is_empty_list(f)) {
        return syntax_error(c, "parameter is not an identifier", form,
                            position);
    }
    *dest = n;
    return push_parse(c, PARSE_BODY, body, position, l, &l->body,
                      scheme_false());
}

/*
 * Checks the shape of a definition. Sets *name, and either *value to the
 * expression, or *formals and *body for the procedure form.
 */
static scheme_status parse_definition(compiler *c, scheme_value form,
                                      scheme_lexer_position position,
                                      scheme_value *name, scheme_value *value,
                                      scheme_value *formals,
                                      scheme_value *body, bool *procedure)
{
    size_t length;
    if (!list_length(form, &length) || length < 3)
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
    if (!scheme_is_pair(target)
        || !scheme__is_identifier(scheme_car(target)))
        return syntax_error(c, "bad definition", form, position);
    *name = scheme_car(target);
    *formals = scheme_cdr(target);
    *body = scheme_cdr(scheme_cdr(form));
    *procedure = true;
    return SCHEME_OK;
}

static scheme_status parse_global_definition(compiler *c,
                                             const parse_task *t)
{
    scheme_value name, value = scheme_false(), formals = scheme_false();
    scheme_value body = scheme_false();
    bool procedure;
    scheme_status s = parse_definition(c, t->form, t->position, &name,
                                       &value, &formals, &body, &procedure);
    if (s != SCHEME_OK)
        return s;
    scheme_value symbol = scheme__identifier_symbol(name);
    if (keyword_index(c, symbol) >= 0)
        return syntax_error(c, "cannot define a keyword", t->form,
                            t->position);
    node *n = new_node(c, NODE_DEFINE_GLOBAL, t->position, 1);
    if (n == NULL || !scheme__environment_cell(c->gc, c->env, symbol,
                                               &n->value))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    *t->dest = n;
    if (procedure)
        return parse_lambda(c, t->scope, formals, body, name, t->form,
                            t->position, &n->items[0]);
    scheme_value rest = scheme_cdr(scheme_cdr(t->form));
    return push_parse(c, PARSE_EXPRESSION, value,
                      car_position(c, rest, t->position), t->scope,
                      &n->items[0], name);
}

/* Schedules the elements of a list, each into its own item of n. */
static scheme_status parse_items(compiler *c, parse_kind kind,
                                 scheme_value list, lambda *scope, node *n,
                                 size_t first, scheme_lexer_position fallback)
{
    /* Pushed last to first, so that they are parsed in order. */
    size_t count = 0;
    for (scheme_value l = list; scheme_is_pair(l); l = scheme_cdr(l))
        count++;
    size_t base = c->parse_count;
    for (size_t k = 0; k < count; k++) {
        scheme_status s = push_parse(c, kind, scheme_car(list),
                                     car_position(c, list, fallback), scope,
                                     &n->items[first + k], scheme_false());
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

static scheme_status parse_variable(compiler *c, const parse_task *t)
{
    denotation d;
    resolve(c, t->scope, t->form, &d);
    if (d.keyword >= 0 || !scheme_is_false(d.macro))
        return syntax_error(c, "keyword used as an expression", t->form,
                            t->position);
    if (d.binding != NULL) {
        if (!is_visible(t->scope, d.binding))
            return syntax_error(c, "identifier used out of its scope",
                                t->form, t->position);
        node *n = new_node(c, NODE_LOCAL, t->position, 0);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        n->binding = d.binding;
        *t->dest = n;
        return capture(t->scope, d.binding);
    }
    node *n = new_node(c, NODE_GLOBAL, t->position, 0);
    if (n == NULL
        || !scheme__environment_cell(c->gc, d.env, d.symbol, &n->value))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    *t->dest = n;
    return SCHEME_OK;
}

static scheme_status parse_assignment(compiler *c, const parse_task *t)
{
    size_t length;
    if (!list_length(t->form, &length) || length != 3
        || !scheme__is_identifier(second(t->form)))
        return syntax_error(c, "bad assignment", t->form, t->position);
    denotation d;
    resolve(c, t->scope, second(t->form), &d);
    if (d.keyword >= 0 || !scheme_is_false(d.macro))
        return syntax_error(c, "cannot assign a keyword", t->form,
                            t->position);
    node *n;
    if (d.binding != NULL) {
        if (!is_visible(t->scope, d.binding))
            return syntax_error(c, "identifier used out of its scope",
                                t->form, t->position);
        n = new_node(c, NODE_SET_LOCAL, t->position, 1);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        n->binding = d.binding;
        d.binding->assigned = true;
        scheme_status s = capture(t->scope, d.binding);
        if (s != SCHEME_OK)
            return s;
    } else {
        n = new_node(c, NODE_SET_GLOBAL, t->position, 1);
        if (n == NULL
            || !scheme__environment_cell(c->gc, d.env, d.symbol,
                                         &n->value))
            return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    *t->dest = n;
    scheme_value rest = scheme_cdr(scheme_cdr(t->form));
    return push_parse(c, PARSE_EXPRESSION, scheme_car(rest),
                      car_position(c, rest, t->position), t->scope,
                      &n->items[0], scheme_false());
}

/* Building forms. Whatever they consist of must be reachable. */

static scheme_status keep(compiler *c, scheme_value v)
{
    return status_of(scheme__rooted_push(&c->keep, v));
}

static scheme_status kcons(compiler *c, scheme_value a, scheme_value d,
                           scheme_value *out)
{
    if (!scheme_make_pair(c->gc, a, d, out))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return keep(c, *out);
}

/* A list of n items ending in tail. */
static scheme_status klist_tail(compiler *c, scheme_value *out, size_t n,
                                const scheme_value *items, scheme_value tail)
{
    scheme_status s = SCHEME_OK;
    for (size_t k = n; s == SCHEME_OK && k-- > 0;)
        s = kcons(c, items[k], tail, &tail);
    *out = tail;
    return s;
}

#define ITEMS(...) (const scheme_value[]){ __VA_ARGS__ }
#define COUNT(...) (sizeof(ITEMS(__VA_ARGS__)) / sizeof(scheme_value))
#define LIST(c, out, ...)                                                  \
    klist_tail(c, out, COUNT(__VA_ARGS__), ITEMS(__VA_ARGS__),             \
               scheme_empty_list())
#define LIST_TAIL(c, out, tail, ...)                                       \
    klist_tail(c, out, COUNT(__VA_ARGS__), ITEMS(__VA_ARGS__), tail)

/*
 * An identifier for a name of the standard environment that the program
 * cannot shadow or redefine. Each is a new identifier, so that it can name
 * a temporary variable, too.
 */
static scheme_status core_named(compiler *c, const char *name,
                                scheme_value *out)
{
    scheme_value symbol;
    if (!scheme_intern_utf8(c->gc, (const uint8_t *)name, strlen(name),
                            &symbol)
        || !scheme__make_identifier(c->gc, symbol, c->system, scheme_false(),
                                    NULL, out))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    return keep(c, *out);
}

static scheme_status core(compiler *c, int which, scheme_value *out)
{
    return core_named(c, SYMBOLS[which], out);
}

/* (if #f #f), which yields the unspecified value. */
static scheme_status unspecified_form(compiler *c, scheme_value *out)
{
    scheme_value if_id;
    scheme_status s = core(c, KEY_IF, &if_id);
    return s != SCHEME_OK ? s
                          : LIST(c, out, if_id, scheme_false(),
                                 scheme_false());
}

/* The elements of a proper list in a malloc'd array. */
static scheme_status list_items(scheme_value list, scheme_value **out,
                                size_t *count)
{
    size_t n;
    if (!list_length(list, &n))
        return SCHEME_ERROR_SYNTAX;
    scheme_value *items = malloc((n > 0 ? n : 1) * sizeof(*items));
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
                                    scheme_value bindings,
                                    const char *message, scheme_value *vars,
                                    scheme_value *inits)
{
    scheme_value *items;
    size_t n;
    scheme_status s = list_items(bindings, &items, &n);
    if (s == SCHEME_ERROR_SYNTAX)
        return syntax_error(c, message, t->form, t->position);
    if (s != SCHEME_OK)
        return s;
    *vars = *inits = scheme_empty_list();
    for (size_t k = n; s == SCHEME_OK && k-- > 0;) {
        size_t m;
        scheme_value b = items[k];
        if (!list_length(b, &m) || m != 2
            || !scheme__is_identifier(scheme_car(b))) {
            s = syntax_error(c, message, b,
                             car_position(c, b, t->position));
            break;
        }
        s = kcons(c, scheme_car(b), *vars, vars);
        if (s == SCHEME_OK)
            s = kcons(c, second(b), *inits, inits);
    }
    free(items);
    return s;
}

/* (let bindings body ...) and (let name bindings body ...). */
static scheme_status rewrite_let(compiler *c, const parse_task *t,
                                 scheme_value *out)
{
    size_t length;
    if (!list_length(t->form, &length) || length < 3)
        return syntax_error(c, "bad let", t->form, t->position);
    scheme_value rest = scheme_cdr(t->form), name = scheme_false();
    if (scheme__is_identifier(scheme_car(rest))) {
        if (length < 4)
            return syntax_error(c, "bad let", t->form, t->position);
        name = scheme_car(rest);
        rest = scheme_cdr(rest);
    }
    scheme_value vars, inits, lambda_id, fn;
    scheme_status s = split_bindings(c, t, scheme_car(rest), "bad let",
                                     &vars, &inits);
    if (s == SCHEME_OK)
        s = core(c, KEY_LAMBDA, &lambda_id);
    if (s == SCHEME_OK)
        s = LIST_TAIL(c, &fn, scheme_cdr(rest), lambda_id, vars);
    if (s != SCHEME_OK || scheme_is_false(name))
        return s != SCHEME_OK ? s : kcons(c, fn, inits, out);
    /* ((letrec ((name (lambda vars body ...))) name) init ...) */
    scheme_value letrec_id, binding, loop;
    s = core(c, KEY_LETREC, &letrec_id);
    if (s == SCHEME_OK)
        s = LIST(c, &binding, name, fn);
    if (s == SCHEME_OK)
        s = LIST(c, &binding, binding);
    if (s == SCHEME_OK)
        s = LIST(c, &loop, letrec_id, binding, name);
    return s != SCHEME_OK ? s : kcons(c, loop, inits, out);
}

static scheme_status rewrite_let_star(compiler *c, const parse_task *t,
                                      scheme_value *out)
{
    size_t length, n;
    if (!list_length(t->form, &length) || length < 3
        || !list_length(second(t->form), &n))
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
                                    scheme_value *out)
{
    size_t length;
    if (!list_length(t->form, &length) || length < 3)
        return syntax_error(c, "bad letrec", t->form, t->position);
    scheme_value vars, inits, define_id, lambda_id, let_id, body;
    scheme_status s = split_bindings(c, t, second(t->form), "bad letrec",
                                     &vars, &inits);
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
        s = list_items(vars, &defs, &n);
    for (size_t k = 0; s == SCHEME_OK && k < n; k++, inits = scheme_cdr(inits))
        s = LIST(c, &defs[k], define_id, defs[k], scheme_car(inits));
    if (s == SCHEME_OK)
        s = klist_tail(c, &body, n, defs, body);
    free(defs);
    if (s == SCHEME_OK)
        s = LIST_TAIL(c, &body, body, lambda_id, scheme_empty_list());
    return s != SCHEME_OK ? s : LIST(c, out, body);
}

/* (let ((temp value)) (if temp (receiver temp) otherwise)) */
static scheme_status arrow_form(compiler *c, scheme_value value,
                                scheme_value receiver,
                                scheme_value otherwise, scheme_value *out)
{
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
                                  scheme_value *out)
{
    scheme_value *clauses, result, if_id, begin_id, or_id;
    size_t n;
    scheme_status s = list_items(scheme_cdr(t->form), &clauses, &n);
    if (s == SCHEME_ERROR_SYNTAX || (s == SCHEME_OK && n == 0)) {
        if (s == SCHEME_OK)
            free(clauses);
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
        if (!list_length(clause, &m) || m == 0) {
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
                s = arrow_form(c, test, second(scheme_cdr(clause)), result,
                               &result);
        } else if (m == 1) {
            s = LIST(c, &result, or_id, test, result);
        } else {
            s = kcons(c, begin_id, scheme_cdr(clause), &body);
            if (s == SCHEME_OK)
                s = LIST(c, &result, if_id, test, body, result);
        }
    }
    free(clauses);
    if (s == SCHEME_OK)
        *out = result;
    return s;
}

static scheme_status rewrite_case(compiler *c, const parse_task *t,
                                  scheme_value *out)
{
    size_t length;
    if (!list_length(t->form, &length) || length < 2)
        return syntax_error(c, "bad case", t->form, t->position);
    scheme_value *clauses, result, key, if_id, begin_id, quote_id, memv_id;
    size_t n;
    scheme_status s = list_items(scheme_cdr(scheme_cdr(t->form)), &clauses,
                                 &n);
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
        if (!list_length(clause, &m) || m < 2) {
            s = syntax_error(c, "bad case clause", clause, t->position);
            break;
        }
        bool is_else = is_aux(c, t->scope, scheme_car(clause), SYM_ELSE);
        if ((is_else && k + 1 != n)
            || (!is_else && !list_length(scheme_car(clause), &d))) {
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
    free(clauses);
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
                                   int keyword, scheme_value *out)
{
    size_t length;
    if (!list_length(t->form, &length)
        || ((keyword == KEY_WHEN || keyword == KEY_UNLESS) && length < 3))
        return syntax_error(c, keyword == KEY_AND  ? "bad and"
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
                              : LIST(c, out, if_id, scheme_car(args), none,
                                     body);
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
                                scheme_value *out)
{
    size_t length, m;
    if (!list_length(t->form, &length) || length < 3
        || !list_length(second(t->form), &m)
        || !list_length(second(scheme_cdr(t->form)), &m) || m == 0)
        return syntax_error(c, "bad do", t->form, t->position);
    scheme_value *specs;
    size_t n;
    scheme_status s = list_items(second(t->form), &specs, &n);
    if (s != SCHEME_OK)
        return s;
    scheme_value loop, bindings = scheme_empty_list();
    scheme_value steps = scheme_empty_list();
    s = core_named(c, "loop", &loop);
    for (size_t k = n; s == SCHEME_OK && k-- > 0;) {
        scheme_value spec = specs[k], binding;
        if (!list_length(spec, &m) || m < 2 || m > 3
            || !scheme__is_identifier(scheme_car(spec))) {
            s = syntax_error(c, "bad do", spec, t->position);
            break;
        }
        scheme_value step = m == 3 ? second(scheme_cdr(spec))
                                   : scheme_car(spec);
        s = LIST(c, &binding, scheme_car(spec), second(spec));
        if (s == SCHEME_OK)
            s = kcons(c, binding, bindings, &bindings);
        if (s == SCHEME_OK)
            s = kcons(c, step, steps, &steps);
    }
    free(specs);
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
        s = list_items(commands, &cmds, &n);
    if (s == SCHEME_OK)
        s = klist_tail(c, &again, n, cmds, again);
    free(cmds);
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

static bool push_qq(quasi *q, qq_kind kind, scheme_value x, size_t depth)
{
    if (q->count == q->cap
        && !grow((void **)&q->tasks, &q->cap, sizeof(*q->tasks), 32))
        return false;
    q->tasks[q->count++] = (qq_task){ kind, x, depth };
    return true;
}

static bool is_quoted(const quasi *q, scheme_value v)
{
    return scheme_is_pair(v) && scheme_is_eq(scheme_car(v), q->quote_id);
}

/* Whether form is (keyword x) for the keyword or auxiliary name. */
static bool is_tagged(const quasi *q, scheme_value form, int which)
{
    size_t n;
    if (!scheme_is_pair(form) || !list_length(form, &n) || n != 2)
        return false;
    scheme_value head = scheme_car(form);
    if (which < KEY_COUNT)
        return keyword_of(q->c, q->scope, form) == which;
    return is_aux(q->c, q->scope, head, which);
}

static scheme_status qq_push_value(quasi *q, scheme_value v)
{
    return status_of(scheme__rooted_push(&q->values, v));
}

static scheme_value qq_pop(quasi *q)
{
    return q->values.root.values[--q->values.root.count];
}

/* A form that yields x as a constant. */
static scheme_status qq_quote(quasi *q, scheme_value x, scheme_value *out)
{
    return LIST(q->c, out, q->quote_id, x);
}

static scheme_status qq_step(quasi *q, qq_task t)
{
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
                scheme_vector_set(form, k, scheme_car(list));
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
        if (s == SCHEME_OK && !(push_qq(q, QQ_VECTOR, x, t.depth)
                                && push_qq(q, QQ_EXPAND, list, t.depth)))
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
        ok = push_qq(q, QQ_LIST, c->symbols[SYM_UNQUOTE], 0)
             && push_qq(q, QQ_EXPAND, second(x), t.depth - 1);
    } else if (is_tagged(q, x, KEY_QUASIQUOTE)) {
        ok = push_qq(q, QQ_LIST, c->symbols[KEY_QUASIQUOTE], 0)
             && push_qq(q, QQ_EXPAND, second(x), t.depth + 1);
    } else if (is_tagged(q, head, SYM_UNQUOTE_SPLICING)) {
        if (t.depth == 1) {
            ok = push_qq(q, QQ_APPEND, second(head), 0)
                 && push_qq(q, QQ_EXPAND, scheme_cdr(x), t.depth);
        } else {
            ok = push_qq(q, QQ_CONS, x, 0)
                 && push_qq(q, QQ_EXPAND, scheme_cdr(x), t.depth)
                 && push_qq(q, QQ_LIST, c->symbols[SYM_UNQUOTE_SPLICING], 0)
                 && push_qq(q, QQ_EXPAND, second(head), t.depth - 1);
        }
    } else {
        ok = push_qq(q, QQ_CONS, x, 0)
             && push_qq(q, QQ_EXPAND, scheme_cdr(x), t.depth)
             && push_qq(q, QQ_EXPAND, head, t.depth);
    }
    return status_of(ok);
}

static scheme_status rewrite_quasiquote(compiler *c, const parse_task *t,
                                        scheme_value *out)
{
    size_t length;
    if (!list_length(t->form, &length) || length != 2)
        return syntax_error(c, "bad quasiquotation", t->form, t->position);
    quasi q = { c, t->scope, NULL, 0, 0, { { NULL, 0, NULL }, 0 },
                scheme_false() };
    scheme__rooted_init(c->gc, &q.values);
    scheme_status s = core(c, KEY_QUOTE, &q.quote_id);
    if (s == SCHEME_OK && !push_qq(&q, QQ_EXPAND, second(t->form), 1))
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    while (s == SCHEME_OK && q.count > 0) {
        qq_task task = q.tasks[--q.count];
        s = qq_step(&q, task);
    }
    if (s == SCHEME_OK)
        s = keep(c, *out = q.values.root.values[0]);
    free(q.tasks);
    scheme__rooted_release(c->gc, &q.values);
    return s;
}

/* Rewrites a derived form into simpler ones. */
static scheme_status rewrite(compiler *c, const parse_task *t, int keyword,
                             scheme_value *out)
{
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
    default:
        return rewrite_logic(c, t, keyword, out);
    }
}

/* Macros. */

typedef struct {
    compiler *c;
    lambda *scope;
} use_site;

static bool is_same_binding(void *context, scheme_value id,
                            scheme_value macro, scheme_value literal)
{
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
                            scheme_value form,
                            scheme_lexer_position position,
                            scheme_value *out)
{
    use_site u = { c, scope };
    scheme__expander e = { c->gc, &c->keep, is_same_binding, &u, NULL,
                           scheme_false() };
    scheme_status s = scheme__expand(&e, macro, form, out);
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
                                scheme_lexer_position position,
                                scheme_value *out)
{
    scheme_value macro = scheme_false();
    if (head_of(c, use, spec, &macro) != KEY_SYNTAX_RULES)
        return syntax_error(c, "bad macro transformer", spec, position);
    use_site u = { c, use };
    scheme__expander e = { c->gc, &c->keep, is_same_binding, &u, NULL,
                           scheme_false() };
    scheme_status s = scheme__make_syntax_rules(
        &e, spec, scheme__identifier_symbol(name), c->env,
        scope != NULL ? c->token : scheme_false(), scope, out);
    if (s == SCHEME_ERROR_SYNTAX)
        return syntax_error(c, e.message, e.culprit, position);
    return s;
}

/* Checks (define-syntax name spec). */
static bool is_syntax_definition(scheme_value form)
{
    size_t length;
    return list_length(form, &length) && length == 3
           && scheme__is_identifier(second(form));
}

static scheme_status parse_global_syntax(compiler *c, const parse_task *t)
{
    if (!is_syntax_definition(t->form))
        return syntax_error(c, "bad syntax definition", t->form,
                            t->position);
    scheme_value name = second(t->form), macro, cell;
    scheme_value symbol = scheme__identifier_symbol(name);
    if (keyword_index(c, symbol) >= 0)
        return syntax_error(c, "cannot define a keyword", t->form,
                            t->position);
    scheme_value spec = second(scheme_cdr(t->form));
    scheme_status s = make_macro(c, t->scope, NULL, name, spec,
                                 t->position, &macro);
    if (s != SCHEME_OK)
        return s;
    if (!scheme__environment_cell(c->gc, c->env, symbol, &cell))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme__cell_of(cell)->value = macro;
    node *n = new_node(c, NODE_CONST, t->position, 0);
    if (n == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    n->value = scheme_unspecified();
    *t->dest = n;
    return SCHEME_OK;
}

/* Defines a macro of a body, visible in all of the body. */
static scheme_status define_local_syntax(compiler *c, lambda *l,
                                         scheme_value form,
                                         scheme_lexer_position position)
{
    if (!is_syntax_definition(form))
        return syntax_error(c, "bad syntax definition", form, position);
    scheme_value macro;
    scheme_status s = make_macro(c, l, l, second(form),
                                 second(scheme_cdr(form)), position, &macro);
    if (s == SCHEME_OK && add_macro_binding(c, l, second(form), macro) == NULL)
        s = SCHEME_ERROR_OUT_OF_MEMORY;
    return s;
}

/*
 * (let-syntax ((name spec) ...) body ...) becomes a call of a lambda
 * without parameters whose body sees the macros.
 */
static scheme_status parse_syntax_binding(compiler *c, const parse_task *t,
                                          bool recursive)
{
    size_t length, n;
    if (!list_length(t->form, &length) || length < 3
        || !list_length(second(t->form), &n))
        return syntax_error(c, recursive ? "bad letrec-syntax"
                                         : "bad let-syntax",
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
    for (scheme_value b = second(t->form);
         s == SCHEME_OK && scheme_is_pair(b); b = scheme_cdr(b)) {
        scheme_value spec = scheme_car(b), macro;
        size_t m;
        if (!list_length(spec, &m) || m != 2
            || !scheme__is_identifier(scheme_car(spec)))
            return syntax_error(c, "bad syntax binding", spec,
                                t->position);
        for (binding *other = l->bindings; other != NULL;
             other = other->next) {
            if (scheme_is_eq(other->name, scheme_car(spec)))
                return syntax_error(c, "duplicate definition", spec,
                                    t->position);
        }
        s = make_macro(c, scope, scope, scheme_car(spec), second(spec),
                       t->position, &macro);
        if (s == SCHEME_OK
            && add_macro_binding(c, l, scheme_car(spec), macro) == NULL)
            s = SCHEME_ERROR_OUT_OF_MEMORY;
    }
    if (s != SCHEME_OK)
        return s;
    *t->dest = call;
    return push_parse(c, PARSE_BODY, scheme_cdr(scheme_cdr(t->form)),
                      t->position, l, &l->body, scheme_false());
}

/* (syntax-error message irritant ...) reports an error at expansion. */
static scheme_status user_syntax_error(compiler *c, const parse_task *t)
{
    size_t length;
    if (!list_length(t->form, &length) || length < 2
        || !scheme_is_string(second(t->form)))
        return syntax_error(c, "bad syntax-error", t->form, t->position);
    scheme_value irritants = scheme_cdr(scheme_cdr(t->form));
    scheme_status s = syntax_error(
        c, "", scheme_is_empty_list(irritants) ? t->form : irritants,
        t->position);
    if (c->error == NULL)
        return s;
    scheme_value message = second(t->form);
    size_t len = scheme_string_utf8_length(message);
    uint8_t *text = malloc(len + 1);
    if (text == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_string_to_utf8(message, text);
    /* Truncated at the start of a character if it is too long. */
    size_t n = len < sizeof(c->error->text) ? len
                                            : sizeof(c->error->text) - 1;
    while (n < len && n > 0 && (text[n] & 0xC0) == 0x80)
        n--;
    memcpy(c->error->text, text, n);
    c->error->text[n] = '\0';
    free(text);
    c->error->message = c->error->text;
    return s;
}

/* A constant, without the renamings macros leave in it. */
static scheme_status parse_constant(compiler *c, const parse_task *t,
                                    scheme_value datum)
{
    node *n = new_node(c, NODE_CONST, t->position, 0);
    if (n == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_status s = scheme__syntax_to_datum(c->gc, &c->keep, datum,
                                              &n->value);
    if (s != SCHEME_OK)
        return s;
    *t->dest = n;
    return make_immutable(n->value);
}

static scheme_status parse_expression(compiler *c, const parse_task *task)
{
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
        bool proper = list_length(form, &length);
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
                return syntax_error(c, "bad lambda expression", form,
                                    t->position);
            return parse_lambda(c, t->scope, second(form),
                                scheme_cdr(scheme_cdr(form)), t->name, form,
                                t->position, t->dest);
        case KEY_IF: {
            if (!proper || length < 3 || length > 4)
                return syntax_error(c, "bad conditional", form,
                                    t->position);
            node *n = new_node(c, NODE_IF, t->position, 3);
            if (n == NULL)
                return SCHEME_ERROR_OUT_OF_MEMORY;
            *t->dest = n;
            return parse_items(c, PARSE_EXPRESSION, scheme_cdr(form),
                               t->scope, n, 0, t->position);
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
            return parse_items(c, PARSE_EXPRESSION, scheme_cdr(form),
                               t->scope, n, 0, t->position);
        }
        case KEY_LET_SYNTAX:
        case KEY_LETREC_SYNTAX:
            return parse_syntax_binding(c, t, keyword == KEY_LETREC_SYNTAX);
        case KEY_SYNTAX_RULES:
            return syntax_error(c, "syntax-rules outside of a macro "
                                   "definition", form, t->position);
        case KEY_SYNTAX_ERROR:
            return user_syntax_error(c, t);
        case -1: {
            if (!proper)
                return syntax_error(c, "bad combination", form,
                                    t->position);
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

static scheme_status parse_toplevel(compiler *c, const parse_task *task)
{
    parse_task copy = *task;
    for (;;) {
        scheme_value macro = scheme_false();
        switch (head_of(c, copy.scope, copy.form, &macro)) {
        case HEAD_MACRO: {
            scheme_status s = expand(c, copy.scope, macro, copy.form,
                                     copy.position, &copy.form);
            if (s != SCHEME_OK)
                return s;
            continue;
        }
        case KEY_DEFINE:
            return parse_global_definition(c, &copy);
        case KEY_DEFINE_SYNTAX:
            return parse_global_syntax(c, &copy);
        case KEY_BEGIN: {
            size_t length;
            if (!list_length(copy.form, &length))
                return syntax_error(c, "bad sequence", copy.form,
                                    copy.position);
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
            return parse_items(c, PARSE_TOPLEVEL, scheme_cdr(copy.form),
                               copy.scope, n, 0, copy.position);
        }
        default:
            return parse_expression(c, &copy);
        }
    }
}

typedef struct {
    scheme_value form;
    scheme_lexer_position position;
    binding *binding;           /* the variable a definition defines */
} body_form;

/* Binds the name of a definition or macro definition in a body. */
static scheme_status define_in_body(compiler *c, lambda *l, int keyword,
                                    scheme_value form,
                                    scheme_lexer_position position,
                                    binding *first_local, binding **out)
{
    scheme_value name, value, formals, body;
    bool procedure;
    scheme_status s = SCHEME_OK;
    if (keyword == KEY_DEFINE)
        s = parse_definition(c, form, position, &name, &value, &formals,
                             &body, &procedure);
    else if (!is_syntax_definition(form))
        s = syntax_error(c, "bad syntax definition", form, position);
    else
        name = second(form);
    if (s != SCHEME_OK)
        return s;
    for (binding *b = l->bindings; b != first_local; b = b->next) {
        if (scheme_is_eq(b->name, name))
            return syntax_error(c, "duplicate definition", form, position);
    }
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
                                  size_t *definitions)
{
    lambda *l = t->scope;
    binding *first_local = l->bindings;
    body_form *out = NULL;
    size_t n = 0, cap = 0, defined = 0;
    scheme_value *pending = NULL;  /* the rest of each enclosing list */
    size_t depth = 0, pending_cap = 0;
    scheme_value list = t->form;
    scheme_status s = SCHEME_OK;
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
        scheme_lexer_position position =
            car_position(c, list, t->position);
        list = scheme_cdr(list);
        int keyword = -1;
        while (s == SCHEME_OK
               && (keyword = head_of(c, l, form, &macro)) == HEAD_MACRO)
            s = expand(c, l, macro, form, position, &form);
        if (s != SCHEME_OK)
            break;
        if (keyword == KEY_BEGIN) {
            if (depth == pending_cap
                && !grow((void **)&pending, &pending_cap, sizeof(*pending),
                         8)) {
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
                s = syntax_error(c, "definition after expression", form,
                                 position);
                break;
            }
            s = define_in_body(c, l, keyword, form, position, first_local,
                               &b);
            if (s != SCHEME_OK || b == NULL)
                continue;
            defined++;
        }
        if (n == cap && !grow((void **)&out, &cap, sizeof(*out), 16)) {
            s = SCHEME_ERROR_OUT_OF_MEMORY;
            break;
        }
        out[n++] = (body_form){ form, position, b };
    }
    free(pending);
    if (s != SCHEME_OK) {
        free(out);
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
static scheme_status parse_body(compiler *c, const parse_task *t)
{
    body_form *forms;
    size_t count, definitions;
    scheme_status s = flatten_body(c, t, &forms, &count, &definitions);
    if (s != SCHEME_OK)
        return s;
    lambda *l = t->scope;
    if (definitions == count)
        s = syntax_error(c, "body without expression", t->form,
                         t->position);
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
        parse_definition(c, form, forms[k].position, &name, &value,
                         &formals, &body, &procedure);
        node *n = new_node(c, NODE_SET_LOCAL, forms[k].position, 1);
        if (n == NULL) {
            s = SCHEME_ERROR_OUT_OF_MEMORY;
            break;
        }
        n->binding = forms[k].binding;
        seq->items[k] = n;
        if (procedure) {
            s = parse_lambda(c, l, formals, body, name, form,
                             forms[k].position, &n->items[0]);
        } else {
            scheme_value rest = scheme_cdr(scheme_cdr(form));
            s = push_parse(c, PARSE_EXPRESSION, value,
                           car_position(c, rest, forms[k].position), l,
                           &n->items[0], name);
        }
    }
    free(forms);
    if (s == SCHEME_OK)
        *t->dest = seq;
    return s;
}

static scheme_status parse(compiler *c, scheme_value form,
                           scheme_lexer_position position, lambda *top)
{
    scheme_status s = push_parse(c, PARSE_TOPLEVEL, form, position, top,
                                 &top->body, scheme_false());
    while (s == SCHEME_OK && c->parse_count > 0) {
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
        }
    }
    return s;
}

/* Code generation. */

static scheme_status new_builder(compiler *c, lambda *l, builder **out)
{
    if (c->builder_count == c->builder_cap
        && !grow((void **)&c->builders, &c->builder_cap,
                 sizeof(*c->builders), 16))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    builder *b = calloc(1, sizeof(*b));
    if (b == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    b->constant_index = idmap_new();
    if (b->constant_index == NULL) {
        free(b);
        return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    b->lambda = l;
    b->root = (scheme__gc_root){ NULL, 0, NULL };
    scheme__gc_push_root(c->gc, &b->root);
    c->builders[c->builder_count++] = b;
    *out = b;
    return SCHEME_OK;
}

/* Releases the innermost builder. */
static void drop_builder(compiler *c)
{
    builder *b = c->builders[--c->builder_count];
    scheme__gc_pop_root(c->gc, &b->root);
    idmap_free(b->constant_index);
    free(b->code);
    free(b->constants);
    free(b->lines);
    free(b);
}

static scheme_status emit_word(builder *b, uint32_t word)
{
    if (b->length >= SCHEME__OPERAND_MAX)
        return SCHEME_ERROR_RESTRICTION;
    if (b->length == b->code_cap
        && !grow((void **)&b->code, &b->code_cap, sizeof(*b->code), 64))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    b->code[b->length++] = word;
    return SCHEME_OK;
}

/* Emits an instruction that changes the stack depth by delta. */
static scheme_status emit(builder *b, scheme__opcode op, size_t operand,
                          long delta)
{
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

static void patch(builder *b, size_t at, size_t target)
{
    b->code[at] = scheme__instruction(scheme__opcode_of(b->code[at]),
                                      (uint32_t)target);
}

/* Notes where the next instruction comes from, if it is known. */
static scheme_status mark_position(builder *b, scheme_lexer_position p)
{
    if (p.line == 0)
        return SCHEME_OK;
    if (b->line_count == b->line_cap
        && !grow((void **)&b->lines, &b->line_cap, sizeof(*b->lines), 16))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    b->lines[b->line_count++] = (scheme__line){
        (uint32_t)b->length,
        p.line < UINT32_MAX ? (uint32_t)p.line : UINT32_MAX,
        p.column < UINT32_MAX ? (uint32_t)p.column : UINT32_MAX
    };
    return SCHEME_OK;
}

static scheme_status add_constant(builder *b, scheme_value v, size_t *index)
{
    uintptr_t found;
    if (idmap_get(b->constant_index, v, &found)) {
        *index = found - 1;
        return SCHEME_OK;
    }
    size_t n = b->root.count;
    if (n >= SCHEME__OPERAND_MAX)
        return SCHEME_ERROR_RESTRICTION;
    if (n == b->constant_cap) {
        if (!grow((void **)&b->constants, &b->constant_cap,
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

static scheme_status emit_constant(builder *b, scheme_value v)
{
    size_t k;
    scheme_status s = add_constant(b, v, &k);
    return s != SCHEME_OK ? s : emit(b, SCHEME__OP_CONST, k, 1);
}

/* Leaves the value on the stack, drops it, or returns it. */
static scheme_status finish(builder *b, context ctx)
{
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
static scheme_status finish_unspecified(builder *b, context ctx)
{
    if (ctx == CONTEXT_EFFECT)
        return SCHEME_OK;
    scheme_status s = emit_constant(b, scheme_unspecified());
    return s != SCHEME_OK ? s : finish(b, ctx);
}

/* Pushes where the variable lives: its slot, or the closure's copy. */
static scheme_status emit_location(builder *b, const binding *v)
{
    if (v->owner == b->lambda)
        return emit(b, SCHEME__OP_LOCAL, v->slot, 1);
    for (size_t k = 0; k < b->lambda->free_count; k++) {
        if (b->lambda->free[k] == v)
            return emit(b, SCHEME__OP_FREE, k, 1);
    }
    assert(!"free variable not captured");
    return SCHEME_ERROR_SYNTAX;
}

static scheme_status emit_load(builder *b, const binding *v,
                               scheme_lexer_position position)
{
    size_t name;
    scheme_status s;
    if (is_boxed(v)) {
        if ((s = emit_location(b, v)) != SCHEME_OK
            || (s = add_constant(b, v->name, &name)) != SCHEME_OK
            || (s = mark_position(b, position)) != SCHEME_OK)
            return s;
        return emit(b, SCHEME__OP_UNBOX, name, 0);
    }
    if (v->owner == b->lambda && v->defined) {
        if ((s = add_constant(b, v->name, &name)) != SCHEME_OK
            || (s = mark_position(b, position)) != SCHEME_OK
            || (s = emit(b, SCHEME__OP_LOCAL_CHECKED, v->slot, 1))
                   != SCHEME_OK)
            return s;
        return emit_word(b, (uint32_t)name);
    }
    return emit_location(b, v);
}

static scheme_status push_gen(compiler *c, gen_kind kind, node *n,
                              builder *b, context ctx, builder *inner)
{
    if (c->gen_count == c->gen_cap
        && !grow((void **)&c->gen_tasks, &c->gen_cap, sizeof(*c->gen_tasks),
                 64))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    c->gen_tasks[c->gen_count++] = (gen_task){ kind, n, b, ctx, inner };
    return SCHEME_OK;
}

static scheme_status gen_lambda_start(compiler *c, node *n, builder *b,
                                      context ctx)
{
    lambda *l = n->lambda;
    builder *inner;
    scheme_status s = new_builder(c, l, &inner);
    if (s != SCHEME_OK)
        return s;
    size_t params = l->params + (l->rest ? 1 : 0);
    for (binding *v = l->bindings; v != NULL && s == SCHEME_OK;
         v = v->next) {
        if (is_boxed(v))
            s = emit(inner,
                     v->slot < params ? SCHEME__OP_BOX_LOCAL
                                      : SCHEME__OP_NEW_BOX,
                     v->slot, 0);
    }
    if (s == SCHEME_OK)
        s = push_gen(c, GEN_LAMBDA_DONE, n, b, ctx, inner);
    if (s == SCHEME_OK)
        s = push_gen(c, GEN_EXPRESSION, l->body, inner, CONTEXT_TAIL, NULL);
    return s;
}

/* Turns the innermost builder into a code object and releases it. */
static scheme_status finish_code(compiler *c, scheme_value *out)
{
    builder *b = c->builders[c->builder_count - 1];
    lambda *l = b->lambda;
    size_t params = l->params + (l->rest ? 1 : 0);
    scheme__code_template t = {
        b->code, b->length, b->lines, b->line_count, b->constants,
        b->root.count, l->name, l->params, l->rest, l->slots - params,
        b->max_depth
    };
    bool ok = scheme__make_code(c->gc, &t, out);
    drop_builder(c);
    return status_of(ok);
}

static scheme_status gen_lambda_done(compiler *c, const gen_task *t)
{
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
    if ((s = emit(b, SCHEME__OP_MAKE_CLOSURE, k, 1 - (long)l->free_count))
            != SCHEME_OK
        || (s = emit_word(b, (uint32_t)l->free_count)) != SCHEME_OK)
        return s;
    return finish(b, t->context);
}

static scheme_status gen_expression(compiler *c, const gen_task *t)
{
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
        s = emit_load(b, n->binding, n->position);
        return s != SCHEME_OK ? s : finish(b, ctx);
    case NODE_GLOBAL: {
        size_t k;
        if ((s = add_constant(b, n->value, &k)) != SCHEME_OK
            || (s = mark_position(b, n->position)) != SCHEME_OK
            || (s = emit(b, SCHEME__OP_GLOBAL, k, 1)) != SCHEME_OK)
            return s;
        return finish(b, ctx);
    }
    case NODE_SET_LOCAL:
        if (is_boxed(n->binding)
            && (s = emit_location(b, n->binding)) != SCHEME_OK)
            return s;
        /* Fall through. */
    case NODE_SET_GLOBAL:
    case NODE_DEFINE_GLOBAL:
        if ((s = push_gen(c, GEN_SET_DONE, n, b, ctx, NULL)) != SCHEME_OK)
            return s;
        return push_gen(c, GEN_EXPRESSION, n->items[0], b, CONTEXT_VALUE,
                        NULL);
    case NODE_IF:
        if ((s = push_gen(c, GEN_IF_DONE, n, b, ctx, NULL)) != SCHEME_OK)
            return s;
        if (n->items[2] != NULL
            && (s = push_gen(c, GEN_EXPRESSION, n->items[2], b, ctx, NULL))
                   != SCHEME_OK)
            return s;
        if ((s = push_gen(c, GEN_IF_CONSEQUENT_DONE, n, b, ctx, NULL))
                != SCHEME_OK
            || (s = push_gen(c, GEN_EXPRESSION, n->items[1], b, ctx, NULL))
                   != SCHEME_OK
            || (s = push_gen(c, GEN_IF_TEST_DONE, n, b, ctx, NULL))
                   != SCHEME_OK)
            return s;
        return push_gen(c, GEN_EXPRESSION, n->items[0], b, CONTEXT_VALUE,
                        NULL);
    case NODE_SEQUENCE:
        for (size_t k = n->count; k-- > 0;) {
            context item = k + 1 == n->count ? ctx : CONTEXT_EFFECT;
            if ((s = push_gen(c, GEN_EXPRESSION, n->items[k], b, item,
                              NULL)) != SCHEME_OK)
                return s;
        }
        return SCHEME_OK;
    case NODE_CALL:
        if (ctx != CONTEXT_TAIL
            && (s = emit(b, SCHEME__OP_FRAME, 0, 3)) != SCHEME_OK)
            return s;
        if ((s = push_gen(c, GEN_CALL_DONE, n, b, ctx, NULL)) != SCHEME_OK)
            return s;
        for (size_t k = n->count; k-- > 0;) {
            if ((s = push_gen(c, GEN_EXPRESSION, n->items[k], b,
                              CONTEXT_VALUE, NULL)) != SCHEME_OK)
                return s;
        }
        return SCHEME_OK;
    case NODE_LAMBDA:
        return gen_lambda_start(c, n, b, ctx);
    }
    return SCHEME_OK;
}

static scheme_status gen_set_done(const gen_task *t)
{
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
        if ((s = add_constant(b, n->value, &k)) == SCHEME_OK
            && (s = mark_position(b, n->position)) == SCHEME_OK)
            s = emit(b, SCHEME__OP_SET_GLOBAL, k, -1);
        break;
    default:
        if ((s = add_constant(b, n->value, &k)) == SCHEME_OK)
            s = emit(b, SCHEME__OP_DEFINE_GLOBAL, k, -1);
        break;
    }
    return s != SCHEME_OK ? s : finish_unspecified(b, t->context);
}

static scheme_status gen_step(compiler *c, const gen_task *t)
{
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
    case GEN_LAMBDA_DONE:
        return gen_lambda_done(c, t);
    }
    return SCHEME_OK;
}

static scheme_status generate(compiler *c, lambda *top, scheme_value *out)
{
    builder *b;
    scheme_status s = new_builder(c, top, &b);
    if (s == SCHEME_OK)
        s = push_gen(c, GEN_EXPRESSION, top->body, b, CONTEXT_TAIL, NULL);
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

scheme_status scheme_compile(scheme_gc *gc, scheme_value env,
                             scheme_value form, const scheme_source_map *map,
                             scheme_value *out, scheme_syntax_error *error)
{
    compiler c;
    memset(&c, 0, sizeof(c));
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
    scheme__gc_root symbol_root = { c.symbols, SYMBOL_COUNT, NULL };
    scheme__gc_push_root(gc, &symbol_root);
    scheme__rooted_init(gc, &c.keep);

    scheme_status s = SCHEME_OK;
    for (int k = 0; k < SYMBOL_COUNT && s == SCHEME_OK; k++) {
        const char *name = SYMBOLS[k];
        s = status_of(scheme_intern_utf8(gc, (const uint8_t *)name,
                                         strlen(name), &c.symbols[k]));
    }
    if (s == SCHEME_OK)
        s = kcons(&c, scheme_false(), scheme_false(), &c.token);

    lambda *top = NULL;
    if (s == SCHEME_OK) {
        top = new_lambda(&c, NULL, scheme_false());
        if (top == NULL)
            s = SCHEME_ERROR_OUT_OF_MEMORY;
    }
    if (s == SCHEME_OK) {
        scheme_lexer_position position = NO_POSITION;
        if (map != NULL)
            scheme_source_map_find(map, form, &position);
        s = parse(&c, form, position, top);
    }
    if (s == SCHEME_OK)
        s = generate(&c, top, out);

    while (c.builder_count > 0)
        drop_builder(&c);
    scheme__rooted_release(gc, &c.keep);
    scheme__gc_pop_root(gc, &symbol_root);
    SCHEME_GC_UNPROTECT(gc, env);
    SCHEME_GC_UNPROTECT(gc, form);

    for (lambda *l = c.lambdas; l != NULL; l = l->next_allocated)
        free(l->free);
    while (c.arena != NULL) {
        arena_chunk *next = c.arena->next;
        free(c.arena);
        c.arena = next;
    }
    free(c.parse_tasks);
    free(c.gen_tasks);
    free(c.builders);
    return s;
}
