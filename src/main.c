/* The interpreter: runs a program file, or reads, evaluates and prints. */

#include "error_object.h"
#include "lineedit.h"
#include "printer.h"
#include "vm.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Console input: lines from the line editor, handed out in pieces. */
typedef struct {
    char *line;
    size_t len;
    size_t pos;
    bool continued;
} console;

static bool console_read(void *state, uint8_t *buf, size_t cap,
                         size_t *count)
{
    console *c = state;
    if (c->line == NULL) {
        size_t len;
        char *line = lineedit_read(c->continued ? "... " : "> ", &len);
        if (line == NULL) {
            *count = 0;
            return true;
        }
        if (len > 0)
            lineedit_add_history(line);
        /* The newline goes where the editor's terminating NUL was. */
        line[len] = '\n';
        c->line = line;
        c->len = len + 1;
        c->pos = 0;
        c->continued = true;
    }
    size_t n = c->len - c->pos;
    if (n > cap)
        n = cap;
    memcpy(buf, c->line + c->pos, n);
    c->pos += n;
    if (c->pos == c->len) {
        free(c->line);
        c->line = NULL;
    }
    *count = n;
    return true;
}

static void console_close(void *state)
{
    free(((console *)state)->line);
}

static const scheme_port_ops CONSOLE_OPS = { console_read, NULL, NULL,
                                             console_close };

/* Drops what is left of the current input line. */
static void skip_line(scheme_gc *gc, scheme_value in)
{
    for (;;) {
        bool ready;
        scheme_value c;
        if (scheme_char_ready(gc, in, &ready) != SCHEME_OK || !ready
            || scheme_read_char(gc, in, &c) != SCHEME_OK
            || !scheme_is_char(c) || scheme_char_value(c) == '\n')
            return;
    }
}

static scheme_status print_position(scheme_gc *gc, scheme_value port,
                                    scheme_lexer_position p)
{
    if (p.line == 0)
        return SCHEME_OK;
    char text[64];
    int n = snprintf(text, sizeof(text), "%zu:%zu: ", p.line, p.column);
    return scheme_write_utf8(gc, port, (const uint8_t *)text, (size_t)n);
}

static scheme_status print_text(scheme_gc *gc, scheme_value port,
                                const char *text)
{
    return scheme_write_utf8(gc, port, (const uint8_t *)text, strlen(text));
}

static scheme_status print_syntax_error(scheme_gc *gc, scheme_value port,
                                        const scheme_syntax_error *e)
{
    scheme_status s = print_position(gc, port, e->position);
    if (s == SCHEME_OK)
        s = print_text(gc, port, "syntax error: ");
    if (s == SCHEME_OK)
        s = print_text(gc, port, e->message);
    if (s == SCHEME_OK)
        s = print_text(gc, port, ": ");
    if (s == SCHEME_OK)
        s = scheme_write(gc, e->form, port, SCHEME_WRITE);
    return s;
}

static scheme_status print_raised(scheme_gc *gc, scheme_value port,
                                  scheme_value obj)
{
    if (!scheme_is_error_object(obj)) {
        scheme_status s = print_text(gc, port, "uncaught exception: ");
        return s != SCHEME_OK ? s : scheme_write(gc, obj, port, SCHEME_WRITE);
    }
    scheme_status s =
        print_position(gc, port, scheme_error_object_position(obj));
    if (s == SCHEME_OK)
        s = print_text(gc, port, "error: ");
    if (s == SCHEME_OK)
        s = scheme_write(gc, scheme_error_object_message(obj), port,
                         SCHEME_DISPLAY);
    scheme_value l = scheme_error_object_irritants(obj);
    for (; s == SCHEME_OK && scheme_is_pair(l); l = scheme_cdr(l)) {
        s = print_text(gc, port, " ");
        if (s == SCHEME_OK)
            s = scheme_write(gc, scheme_car(l), port, SCHEME_WRITE);
    }
    return s;
}

static scheme_status print_result(scheme_gc *gc, scheme_value port,
                                  scheme_value result)
{
    scheme_status s = SCHEME_OK;
    size_t n = scheme_vm_value_count(result);
    for (size_t k = 0; k < n && s == SCHEME_OK; k++) {
        scheme_value v = scheme_vm_value(result, k);
        if (n == 1 && scheme_is_unspecified(v))
            break;
        s = scheme_write(gc, v, port, SCHEME_WRITE);
        if (s == SCHEME_OK)
            s = scheme_newline(gc, port);
    }
    return s;
}

/* How forms come in: typed at the console, or from a program file. */
typedef struct {
    scheme_gc *gc;
    scheme_vm *vm;
    scheme_value in;
    scheme_value out;
    scheme_value err;
    const char *file;           /* NULL for the console */
} session;

/*
 * Reads and evaluates one form, printing its result at the console;
 * false at the end of input. *failed tells if the form went wrong.
 */
static bool step(const session *ss, scheme_status *status, bool *failed)
{
    scheme_gc *gc = ss->gc;
    scheme_value err = ss->err;
    scheme_source_map *map = scheme_source_map_new();
    if (map == NULL || (ss->file != NULL
                        && !scheme_source_map_set_name(map, ss->file))) {
        scheme_source_map_free(map);
        *status = SCHEME_ERROR_OUT_OF_MEMORY;
        return true;
    }
    scheme_value form = scheme_false(), result;
    scheme_read_error read_error;
    scheme_syntax_error syntax_error;
    bool more = true;
    *failed = false;
    SCHEME_GC_PROTECT(gc, form);
    scheme_status s = scheme_read(gc, ss->in, map, &form, &read_error);
    if (s == SCHEME_ERROR_READ) {
        *failed = true;
        s = print_position(gc, err, read_error.position);
        if (s == SCHEME_OK)
            s = print_text(gc, err,
                           scheme_read_error_message(&read_error));
        if (s == SCHEME_OK)
            s = scheme_newline(gc, err);
        if (ss->file == NULL)
            skip_line(gc, ss->in);
    } else if (s == SCHEME_OK && scheme_is_eof(form)) {
        more = false;
    } else if (s == SCHEME_OK) {
        s = scheme_vm_eval(ss->vm, form, map, &result, &syntax_error);
        *failed = s == SCHEME_ERROR_SYNTAX || s == SCHEME_ERROR_UNCAUGHT;
        if (s == SCHEME_OK && ss->file == NULL)
            s = print_result(gc, ss->out, result);
        else if (s == SCHEME_ERROR_SYNTAX
                 && (s = print_syntax_error(gc, err, &syntax_error))
                        == SCHEME_OK)
            s = scheme_newline(gc, err);
        else if (s == SCHEME_ERROR_UNCAUGHT
                 && (s = print_raised(gc, err, scheme_vm_raised(ss->vm)))
                        == SCHEME_OK)
            s = scheme_newline(gc, err);
    }
    SCHEME_GC_UNPROTECT(gc, form);
    scheme_source_map_free(map);
    *status = s;
    return more;
}

/* The current ports: input from the console or standard input. */
static scheme_status make_ports(scheme_gc *gc, console *con,
                                scheme_value ports[3])
{
    scheme_status s =
        con != NULL ? scheme_make_port(gc, &CONSOLE_OPS, con,
                                       SCHEME_PORT_INPUT, &ports[0])
                    : scheme_make_file_port(gc, stdin, SCHEME_PORT_INPUT,
                                            false, &ports[0]);
    if (s == SCHEME_OK)
        s = scheme_make_file_port(gc, stdout, SCHEME_PORT_OUTPUT, false,
                                  &ports[1]);
    if (s == SCHEME_OK)
        s = scheme_make_file_port(gc, stderr, SCHEME_PORT_OUTPUT, false,
                                  &ports[2]);
    return s;
}

/*
 * Runs the program in file, or the REPL at the console if it is NULL. The
 * command line starts with the program's name. The console must outlive
 * the collector, which closes the ports.
 */
static int run(scheme_gc *gc, console *con, const char *file, int argc,
               char **argv)
{
    scheme_value ports[4] = { scheme_false(), scheme_false(),
                              scheme_false(), scheme_false() };
    SCHEME_GC_PROTECT_ARRAY(gc, ports);
    scheme_vm *vm = NULL;
    scheme_status s = make_ports(gc, file == NULL ? con : NULL, ports);
    if (s == SCHEME_OK)
        s = scheme_vm_new(gc, ports[0], ports[1], ports[2], &vm);
    if (s == SCHEME_OK)
        s = scheme_vm_set_command_line(vm, argc, argv);
    if (s != SCHEME_OK) {
        fputs("cannot start the interpreter\n", stderr);
        scheme_vm_free(vm);
        SCHEME_GC_UNPROTECT(gc, ports);
        return EXIT_FAILURE;
    }
    if (file != NULL
        && scheme_open_file(gc, file, SCHEME_PORT_INPUT, &ports[3])
               != SCHEME_OK) {
        fprintf(stderr, "cannot open file \"%s\"\n", file);
        scheme_vm_free(vm);
        SCHEME_GC_UNPROTECT(gc, ports);
        return EXIT_FAILURE;
    }
    session ss = { gc, vm, file != NULL ? ports[3] : ports[0], ports[1],
                   ports[2], file };

    int result = EXIT_SUCCESS;
    for (;;) {
        con->continued = false;
        bool failed;
        bool more = step(&ss, &s, &failed);
        scheme_status flushed = scheme_flush_output_port(gc, ports[1]);
        if (flushed == SCHEME_OK)
            flushed = scheme_flush_output_port(gc, ports[2]);
        if (s == SCHEME_EXIT) {
            result = scheme_vm_exit_code(vm);
            break;
        }
        if (s == SCHEME_OK)
            s = flushed;
        if (s == SCHEME_ERROR_OUT_OF_MEMORY) {
            /* What remains of the heap may suffice for the next form. */
            fputs("out of memory\n", stderr);
            failed = true;
            s = SCHEME_OK;
        }
        if (s != SCHEME_OK) {
            fputs("cannot continue: input/output failed\n", stderr);
            result = EXIT_FAILURE;
            break;
        }
        /* A program stops at its first error. */
        if (failed && file != NULL) {
            result = EXIT_FAILURE;
            break;
        }
        if (!more)
            break;
    }
    if (file == NULL && s == SCHEME_OK
        && scheme_newline(gc, ports[1]) == SCHEME_OK)
        scheme_flush_output_port(gc, ports[1]);
    scheme_vm_free(vm);
    SCHEME_GC_UNPROTECT(gc, ports);
    return result;
}

int main(int argc, char **argv)
{
    setlocale(LC_CTYPE, "");

    scheme_gc *gc = scheme_gc_new();
    if (gc == NULL) {
        fputs("out of memory\n", stderr);
        return EXIT_FAILURE;
    }
    /* scheme file arg ... runs a program; scheme alone starts the REPL. */
    console con = { NULL, 0, 0, false };
    int result = argc > 1 ? run(gc, &con, argv[1], argc - 1, argv + 1)
                          : run(gc, &con, NULL, argc > 0 ? 1 : 0, argv);
    scheme_gc_free(gc);
    return result;
}
