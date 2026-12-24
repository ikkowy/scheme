/* REPL that, for now, reads data and writes them back. */

#include "lineedit.h"
#include "printer.h"
#include "reader.h"

#include <locale.h>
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

static const char *status_message(scheme_status s)
{
    switch (s) {
    case SCHEME_OK:
        return "ok";
    case SCHEME_ERROR_OUT_OF_MEMORY:
        return "out of memory";
    case SCHEME_ERROR_WRONG_TYPE:
        return "wrong type";
    case SCHEME_ERROR_OUT_OF_RANGE:
        return "out of range";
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
        return "syntax error";
    }
    return "unknown error";
}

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

static int repl(scheme_gc *gc, console *con)
{
    scheme_value in, out;
    if (scheme_make_port(gc, &CONSOLE_OPS, con, SCHEME_PORT_INPUT, &in)
        != SCHEME_OK) {
        fputs("out of memory\n", stderr);
        return EXIT_FAILURE;
    }
    SCHEME_GC_PROTECT(gc, in);
    if (scheme_make_file_port(gc, stdout, SCHEME_PORT_OUTPUT, false, &out)
        != SCHEME_OK) {
        fputs("out of memory\n", stderr);
        SCHEME_GC_UNPROTECT(gc, in);
        return EXIT_FAILURE;
    }
    SCHEME_GC_PROTECT(gc, out);

    int result = EXIT_SUCCESS;
    for (;;) {
        con->continued = false;
        scheme_value datum;
        scheme_read_error error;
        scheme_status s = scheme_read(gc, in, NULL, &datum, &error);
        if (s == SCHEME_ERROR_READ) {
            fprintf(stderr, "%zu:%zu: %s\n", error.position.line,
                    error.position.column, scheme_read_error_message(&error));
            skip_line(gc, in);
            continue;
        }
        if (s == SCHEME_OK && scheme_is_eof(datum))
            break;
        if (s == SCHEME_OK)
            s = scheme_write(gc, datum, out, SCHEME_WRITE);
        if (s == SCHEME_OK)
            s = scheme_newline(gc, out);
        if (s == SCHEME_OK)
            s = scheme_flush_output_port(gc, out);
        if (s != SCHEME_OK) {
            fprintf(stderr, "%s\n", status_message(s));
            result = EXIT_FAILURE;
            break;
        }
    }
    if (scheme_newline(gc, out) == SCHEME_OK)
        scheme_flush_output_port(gc, out);

    SCHEME_GC_UNPROTECT(gc, out);
    SCHEME_GC_UNPROTECT(gc, in);
    return result;
}

int main(void)
{
    setlocale(LC_CTYPE, "");

    scheme_gc *gc = scheme_gc_new();
    if (gc == NULL) {
        fputs("out of memory\n", stderr);
        return EXIT_FAILURE;
    }
    console con = { NULL, 0, 0, false };
    int result = repl(gc, &con);
    scheme_gc_free(gc);
    return result;
}
