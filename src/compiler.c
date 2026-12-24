#include "compiler.h"

#include "bytecode.h"
#include "environment.h"
#include "idmap.h"
#include "procedure.h"
#include "symbol.h"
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

enum { KEY_QUOTE, KEY_LAMBDA, KEY_IF, KEY_SET, KEY_DEFINE, KEY_BEGIN,
       KEY_COUNT };

static const char *const KEYWORDS[KEY_COUNT] = {
    "quote", "lambda", "if", "set!", "define", "begin"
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
    scheme_value keywords[KEY_COUNT];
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
        c->error->message = message;
        c->error->form = form;
        c->error->position = position;
    }
    return SCHEME_ERROR_SYNTAX;
}

static scheme_lexer_position car_position(const compiler *c,
                                          scheme_value pair)
{
    scheme_lexer_position p;
    if (c->map != NULL && scheme_source_map_find_car(c->map, pair, &p))
        return p;
    return NO_POSITION;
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

/* The keyword a form starts with, unless it is shadowed; -1 if none. */
static int keyword_of(const compiler *c, lambda *scope, scheme_value form)
{
    if (!scheme_is_pair(form))
        return -1;
    scheme_value head = scheme_car(form);
    if (!scheme_is_symbol(head))
        return -1;
    for (int k = 0; k < KEY_COUNT; k++) {
        if (scheme_is_eq(head, c->keywords[k]))
            return lookup(scope, head) == NULL ? k : -1;
    }
    return -1;
}

static bool is_keyword(const compiler *c, lambda *scope, scheme_value sym)
{
    for (int k = 0; k < KEY_COUNT; k++) {
        if (scheme_is_eq(sym, c->keywords[k]))
            return lookup(scope, sym) == NULL;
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
    l->name = name;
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
        if (!scheme_is_symbol(param))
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
    if (scheme_is_symbol(f)) {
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
    if (scheme_is_symbol(target)) {
        if (length != 3)
            return syntax_error(c, "bad definition", form, position);
        *name = target;
        *value = scheme_car(scheme_cdr(scheme_cdr(form)));
        *procedure = false;
        return SCHEME_OK;
    }
    if (!scheme_is_pair(target) || !scheme_is_symbol(scheme_car(target)))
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
    if (is_keyword(c, t->scope, name))
        return syntax_error(c, "cannot define a keyword", t->form,
                            t->position);
    node *n = new_node(c, NODE_DEFINE_GLOBAL, t->position, 1);
    if (n == NULL || !scheme__environment_cell(c->gc, c->env, name,
                                               &n->value))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    *t->dest = n;
    if (procedure)
        return parse_lambda(c, t->scope, formals, body, name, t->form,
                            t->position, &n->items[0]);
    scheme_value rest = scheme_cdr(scheme_cdr(t->form));
    return push_parse(c, PARSE_EXPRESSION, value, car_position(c, rest),
                      t->scope, &n->items[0], name);
}

/* Schedules the elements of a list, each into its own item of n. */
static scheme_status parse_items(compiler *c, parse_kind kind,
                                 scheme_value list, lambda *scope, node *n,
                                 size_t first)
{
    size_t k = first;
    for (; scheme_is_pair(list); list = scheme_cdr(list), k++) {
        scheme_status s = push_parse(c, kind, scheme_car(list),
                                     car_position(c, list), scope,
                                     &n->items[k], scheme_false());
        if (s != SCHEME_OK)
            return s;
    }
    return SCHEME_OK;
}

static scheme_status parse_variable(compiler *c, const parse_task *t)
{
    if (is_keyword(c, t->scope, t->form))
        return syntax_error(c, "keyword used as an expression", t->form,
                            t->position);
    binding *b = lookup(t->scope, t->form);
    if (b != NULL) {
        node *n = new_node(c, NODE_LOCAL, t->position, 0);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        n->binding = b;
        *t->dest = n;
        return capture(t->scope, b);
    }
    node *n = new_node(c, NODE_GLOBAL, t->position, 0);
    if (n == NULL
        || !scheme__environment_cell(c->gc, c->env, t->form, &n->value))
        return SCHEME_ERROR_OUT_OF_MEMORY;
    *t->dest = n;
    return SCHEME_OK;
}

static scheme_status parse_assignment(compiler *c, const parse_task *t)
{
    size_t length;
    if (!list_length(t->form, &length) || length != 3
        || !scheme_is_symbol(second(t->form)))
        return syntax_error(c, "bad assignment", t->form, t->position);
    scheme_value name = second(t->form);
    if (is_keyword(c, t->scope, name))
        return syntax_error(c, "cannot assign a keyword", t->form,
                            t->position);
    node *n;
    binding *b = lookup(t->scope, name);
    if (b != NULL) {
        n = new_node(c, NODE_SET_LOCAL, t->position, 1);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        n->binding = b;
        b->assigned = true;
        scheme_status s = capture(t->scope, b);
        if (s != SCHEME_OK)
            return s;
    } else {
        n = new_node(c, NODE_SET_GLOBAL, t->position, 1);
        if (n == NULL
            || !scheme__environment_cell(c->gc, c->env, name, &n->value))
            return SCHEME_ERROR_OUT_OF_MEMORY;
    }
    *t->dest = n;
    scheme_value rest = scheme_cdr(scheme_cdr(t->form));
    return push_parse(c, PARSE_EXPRESSION, scheme_car(rest),
                      car_position(c, rest), t->scope, &n->items[0],
                      scheme_false());
}

static scheme_status parse_expression(compiler *c, const parse_task *t)
{
    scheme_value form = t->form;
    if (scheme_is_symbol(form))
        return parse_variable(c, t);
    if (scheme_is_empty_list(form))
        return syntax_error(c, "empty combination", form, t->position);
    if (!scheme_is_pair(form)) {
        node *n = new_node(c, NODE_CONST, t->position, 0);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        n->value = form;
        *t->dest = n;
        return make_immutable(form);
    }

    size_t length;
    bool proper = list_length(form, &length);
    switch (keyword_of(c, t->scope, form)) {
    case KEY_QUOTE: {
        if (!proper || length != 2)
            return syntax_error(c, "bad quotation", form, t->position);
        node *n = new_node(c, NODE_CONST, t->position, 0);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        n->value = second(form);
        *t->dest = n;
        return make_immutable(n->value);
    }
    case KEY_LAMBDA:
        if (!proper || length < 3)
            return syntax_error(c, "bad lambda expression", form,
                                t->position);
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
        return parse_items(c, PARSE_EXPRESSION, scheme_cdr(form), t->scope,
                           n, 0);
    }
    case KEY_SET:
        return parse_assignment(c, t);
    case KEY_DEFINE:
        return syntax_error(c, "definition in expression context", form,
                            t->position);
    case KEY_BEGIN: {
        if (!proper || length < 2)
            return syntax_error(c, "bad sequence", form, t->position);
        node *n = new_node(c, NODE_SEQUENCE, t->position, length - 1);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        *t->dest = n;
        return parse_items(c, PARSE_EXPRESSION, scheme_cdr(form), t->scope,
                           n, 0);
    }
    default: {
        if (!proper)
            return syntax_error(c, "bad combination", form, t->position);
        if (length - 1 > SCHEME__OPERAND_MAX)
            return SCHEME_ERROR_RESTRICTION;
        node *n = new_node(c, NODE_CALL, t->position, length);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        *t->dest = n;
        return parse_items(c, PARSE_EXPRESSION, form, t->scope, n, 0);
    }
    }
}

static scheme_status parse_toplevel(compiler *c, parse_task *t)
{
    switch (keyword_of(c, t->scope, t->form)) {
    case KEY_DEFINE:
        return parse_global_definition(c, t);
    case KEY_BEGIN: {
        size_t length;
        if (!list_length(t->form, &length))
            return syntax_error(c, "bad sequence", t->form, t->position);
        node *n;
        if (length == 1) {
            n = new_node(c, NODE_CONST, t->position, 0);
            if (n == NULL)
                return SCHEME_ERROR_OUT_OF_MEMORY;
            n->value = scheme_unspecified();
            *t->dest = n;
            return SCHEME_OK;
        }
        n = new_node(c, NODE_SEQUENCE, t->position, length - 1);
        if (n == NULL)
            return SCHEME_ERROR_OUT_OF_MEMORY;
        *t->dest = n;
        return parse_items(c, PARSE_TOPLEVEL, scheme_cdr(t->form), t->scope,
                           n, 0);
    }
    default:
        return parse_expression(c, t);
    }
}

typedef struct {
    scheme_value form;
    scheme_lexer_position position;
} body_form;

/*
 * Flattens a body, splicing the forms of begin into it. *forms is
 * malloc'd.
 */
static scheme_status flatten_body(compiler *c, const parse_task *t,
                                  body_form **forms, size_t *count)
{
    body_form *out = NULL;
    size_t n = 0, cap = 0;
    scheme_value *pending = NULL;  /* the rest of each enclosing list */
    size_t depth = 0, pending_cap = 0;
    scheme_value list = t->form;
    scheme_status s = SCHEME_OK;
    for (;;) {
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
        scheme_value form = scheme_car(list);
        scheme_lexer_position position = car_position(c, list);
        list = scheme_cdr(list);
        if (keyword_of(c, t->scope, form) == KEY_BEGIN) {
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
        if (n == cap && !grow((void **)&out, &cap, sizeof(*out), 16)) {
            s = SCHEME_ERROR_OUT_OF_MEMORY;
            break;
        }
        out[n++] = (body_form){ form, position };
    }
    free(pending);
    if (s != SCHEME_OK) {
        free(out);
        return s;
    }
    *forms = out;
    *count = n;
    return SCHEME_OK;
}

/*
 * A body: internal definitions, then expressions. The definitions become
 * local variables of the lambda, assigned in order.
 */
static scheme_status parse_body(compiler *c, const parse_task *t)
{
    body_form *forms;
    size_t count;
    scheme_status s = flatten_body(c, t, &forms, &count);
    if (s != SCHEME_OK)
        return s;

    lambda *l = t->scope;
    size_t definitions = 0;
    for (size_t k = 0; k < count && s == SCHEME_OK; k++) {
        if (keyword_of(c, l, forms[k].form) != KEY_DEFINE)
            continue;
        if (k != definitions) {
            s = syntax_error(c, "definition after expression", forms[k].form,
                             forms[k].position);
            break;
        }
        definitions++;
    }
    if (s == SCHEME_OK && definitions == count)
        s = syntax_error(c, "body without expression", t->form,
                         t->position);

    node *seq = NULL;
    if (s == SCHEME_OK) {
        seq = new_node(c, NODE_SEQUENCE, t->position, count);
        if (seq == NULL)
            s = SCHEME_ERROR_OUT_OF_MEMORY;
    }

    /* Every name is bound before any expression is parsed. */
    binding *first_local = l->bindings;
    for (size_t k = 0; k < definitions && s == SCHEME_OK; k++) {
        scheme_value name, value = scheme_false(), formals = scheme_false();
        scheme_value body = scheme_false();
        bool procedure;
        s = parse_definition(c, forms[k].form, forms[k].position, &name,
                             &value, &formals, &body, &procedure);
        if (s != SCHEME_OK)
            break;
        for (binding *b = l->bindings; b != first_local; b = b->next) {
            if (scheme_is_eq(b->name, name)) {
                s = syntax_error(c, "duplicate definition", forms[k].form,
                                 forms[k].position);
                break;
            }
        }
        if (s != SCHEME_OK)
            break;
        binding *b = add_binding(c, l, name);
        node *n = new_node(c, NODE_SET_LOCAL, forms[k].position, 1);
        if (b == NULL || n == NULL) {
            s = SCHEME_ERROR_OUT_OF_MEMORY;
            break;
        }
        if (l->slots > SCHEME__OPERAND_MAX) {
            s = SCHEME_ERROR_RESTRICTION;
            break;
        }
        b->defined = true;
        n->binding = b;
        seq->items[k] = n;
    }

    for (size_t k = 0; k < count && s == SCHEME_OK; k++) {
        scheme_value form = forms[k].form;
        if (k >= definitions) {
            s = push_parse(c, PARSE_EXPRESSION, form, forms[k].position, l,
                           &seq->items[k], scheme_false());
            continue;
        }
        scheme_value name, value = scheme_false(), formals = scheme_false();
        scheme_value body = scheme_false();
        bool procedure;
        parse_definition(c, form, forms[k].position, &name, &value,
                         &formals, &body, &procedure);
        node *n = seq->items[k];
        if (procedure) {
            s = parse_lambda(c, l, formals, body, name, form,
                             forms[k].position, &n->items[0]);
        } else {
            scheme_value rest = scheme_cdr(scheme_cdr(form));
            s = push_parse(c, PARSE_EXPRESSION, value,
                           car_position(c, rest), l, &n->items[0], name);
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
    for (int k = 0; k < KEY_COUNT; k++)
        c.keywords[k] = scheme_false();

    SCHEME_GC_PROTECT(gc, form);
    SCHEME_GC_PROTECT(gc, env);
    scheme__gc_root keyword_root = { c.keywords, KEY_COUNT, NULL };
    scheme__gc_push_root(gc, &keyword_root);

    scheme_status s = SCHEME_OK;
    for (int k = 0; k < KEY_COUNT && s == SCHEME_OK; k++) {
        const char *name = KEYWORDS[k];
        s = status_of(scheme_intern_utf8(gc, (const uint8_t *)name,
                                         strlen(name), &c.keywords[k]));
    }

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
    scheme__gc_pop_root(gc, &keyword_root);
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
