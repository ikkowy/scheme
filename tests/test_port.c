#include "check.h"
#include "bytevector.h"
#include "reader.h"
#include "str.h"
#include "symbol.h"

#include <stdlib.h>

static scheme_gc *gc;

static scheme_value input(const char *text)
{
    scheme_value port = scheme_false();
    CHECK_EQ_INT(scheme_open_input_utf8(gc, (const uint8_t *)text,
                                        strlen(text), &port),
                 SCHEME_OK);
    return port;
}

/* Compares a string with UTF-8 text. */
static bool string_is(scheme_value s, const char *expected)
{
    if (!scheme_is_string(s))
        return false;
    size_t len = scheme_string_utf8_length(s);
    uint8_t *buf = malloc(len + 1);
    scheme_string_to_utf8(s, buf);
    bool same = len == strlen(expected) && memcmp(buf, expected, len) == 0;
    free(buf);
    return same;
}

static bool char_is(scheme_value v, unicode_codepoint cp)
{
    return scheme_is_char(v) && scheme_char_value(v) == cp;
}

static void test_read_char(void)
{
    scheme_value p = input("a\xCE\xBB\xFF" "b\xE2\x82");
    scheme_value c;
    CHECK_EQ_INT(scheme_peek_char(gc, p, &c), SCHEME_OK);
    CHECK(char_is(c, 'a'));
    CHECK_EQ_INT(scheme_read_char(gc, p, &c), SCHEME_OK);
    CHECK(char_is(c, 'a'));
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 0x3BB));
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 0xFFFD));
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 'b'));
    /* A truncated sequence at the end: one replacement per byte. */
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 0xFFFD));
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 0xFFFD));
    CHECK_EQ_INT(scheme_read_char(gc, p, &c), SCHEME_OK);
    CHECK(scheme_is_eof(c));
    CHECK_EQ_INT(scheme_peek_char(gc, p, &c), SCHEME_OK);
    CHECK(scheme_is_eof(c));
}

static void test_read_line(void)
{
    scheme_value p = input("one\ntwo\r\nthree\rfour\n\nfive");
    const char *lines[] = { "one", "two", "three", "four", "", "five" };
    scheme_value s;
    for (size_t i = 0; i < 6; i++) {
        CHECK_EQ_INT(scheme_read_line(gc, p, &s), SCHEME_OK);
        CHECK(string_is(s, lines[i]));
    }
    CHECK_EQ_INT(scheme_read_line(gc, p, &s), SCHEME_OK);
    CHECK(scheme_is_eof(s));
}

static void test_read_string(void)
{
    scheme_value p = input("\xCE\xBB" "bcde");
    scheme_value s;
    CHECK_EQ_INT(scheme_read_string(gc, p, 0, &s), SCHEME_OK);
    CHECK(string_is(s, ""));
    CHECK_EQ_INT(scheme_read_string(gc, p, 2, &s), SCHEME_OK);
    CHECK(string_is(s, "\xCE\xBB" "b"));
    CHECK_EQ_INT(scheme_read_string(gc, p, 10, &s), SCHEME_OK);
    CHECK(string_is(s, "cde"));
    CHECK_EQ_INT(scheme_read_string(gc, p, 1, &s), SCHEME_OK);
    CHECK(scheme_is_eof(s));
    bool ready = false;
    CHECK_EQ_INT(scheme_char_ready(gc, p, &ready), SCHEME_OK);
    CHECK(ready);
}

static void test_binary_input(void)
{
    scheme_value bv;
    CHECK(scheme_make_bytevector(gc, 5, 0, &bv));
    for (size_t i = 0; i < 5; i++)
        scheme_bytevector_u8_set(bv, i, (uint8_t)(i * 50 + 1));
    scheme_value p;
    CHECK_EQ_INT(scheme_open_input_bytevector(gc, bv, &p), SCHEME_OK);
    CHECK(scheme_is_binary_port(p) && scheme_is_input_port(p));

    scheme_value v;
    CHECK_EQ_INT(scheme_peek_u8(gc, p, &v), SCHEME_OK);
    CHECK_EQ_INT(scheme_fixnum_value(v), 1);
    CHECK_EQ_INT(scheme_read_u8(gc, p, &v), SCHEME_OK);
    CHECK_EQ_INT(scheme_fixnum_value(v), 1);

    CHECK_EQ_INT(scheme_read_bytevector(gc, p, 2, &v), SCHEME_OK);
    CHECK(scheme_is_bytevector(v) && scheme_bytevector_length(v) == 2);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(v, 0), 51);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(v, 1), 101);

    scheme_value into;
    CHECK(scheme_make_bytevector(gc, 4, 9, &into));
    scheme_value n;
    CHECK_EQ_INT(scheme_read_bytevector_into(gc, p, into, 1, 4, &n),
                 SCHEME_OK);
    CHECK_EQ_INT(scheme_fixnum_value(n), 2);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(into, 0), 9);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(into, 1), 151);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(into, 2), 201);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(into, 3), 9);
    CHECK_EQ_INT(scheme_read_bytevector_into(gc, p, into, 0, 4, &n),
                 SCHEME_OK);
    CHECK(scheme_is_eof(n));
    CHECK_EQ_INT(scheme_read_bytevector_into(gc, p, into, 2, 2, &n),
                 SCHEME_OK);
    CHECK_EQ_INT(scheme_fixnum_value(n), 0);
    CHECK_EQ_INT(scheme_read_bytevector_into(gc, p, into, 3, 5, &n),
                 SCHEME_ERROR_OUT_OF_RANGE);

    CHECK_EQ_INT(scheme_read_bytevector(gc, p, 3, &v), SCHEME_OK);
    CHECK(scheme_is_eof(v));
    CHECK_EQ_INT(scheme_read_bytevector(gc, p, 0, &v), SCHEME_OK);
    CHECK(scheme_is_bytevector(v) && scheme_bytevector_length(v) == 0);
    CHECK_EQ_INT(scheme_read_u8(gc, p, &v), SCHEME_OK);
    CHECK(scheme_is_eof(v));
    bool ready = false;
    CHECK_EQ_INT(scheme_u8_ready(gc, p, &ready), SCHEME_OK);
    CHECK(ready);
}

static void test_kinds(void)
{
    scheme_value text = input("x");
    scheme_value v;
    CHECK_EQ_INT(scheme_read_u8(gc, text, &v), SCHEME_ERROR_WRONG_TYPE);
    CHECK_EQ_INT(scheme_write_char(gc, text, 'a'), SCHEME_ERROR_WRONG_TYPE);
    CHECK_EQ_INT(scheme_read_char(gc, scheme_false(), &v),
                 SCHEME_ERROR_WRONG_TYPE);
    CHECK(scheme_is_textual_port(text) && !scheme_is_binary_port(text));
    CHECK(!scheme_is_port(scheme_make_fixnum(3)));

    scheme_value out;
    CHECK_EQ_INT(scheme_open_output_bytevector(gc, &out), SCHEME_OK);
    CHECK_EQ_INT(scheme_write_char(gc, out, 'a'), SCHEME_ERROR_WRONG_TYPE);
    CHECK_EQ_INT(scheme_get_output_string(gc, out, &v),
                 SCHEME_ERROR_WRONG_TYPE);
    CHECK_EQ_INT(scheme_get_output_bytevector(gc, text, &v),
                 SCHEME_ERROR_WRONG_TYPE);

    CHECK(scheme_is_input_port_open(text));
    CHECK_EQ_INT(scheme_close_port(gc, text), SCHEME_OK);
    CHECK(!scheme_is_input_port_open(text));
    CHECK_EQ_INT(scheme_close_port(gc, text), SCHEME_OK);
    CHECK_EQ_INT(scheme_read_char(gc, text, &v), SCHEME_ERROR_CLOSED_PORT);
    CHECK_EQ_INT(scheme_read(gc, text, NULL, &v, NULL),
                 SCHEME_ERROR_CLOSED_PORT);
    CHECK_EQ_INT(scheme_read(gc, out, NULL, &v, NULL),
                 SCHEME_ERROR_WRONG_TYPE);
}

static void test_output(void)
{
    scheme_value out;
    CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
    SCHEME_GC_PROTECT(gc, out);
    scheme_value s;
    CHECK(scheme_make_string_utf8(gc, (const uint8_t *)"h\xCE\xBBllo", 6,
                                  &s));
    CHECK_EQ_INT(scheme_write_char(gc, out, 0x1F600), SCHEME_OK);
    CHECK_EQ_INT(scheme_write_string(gc, out, s, 1, 4), SCHEME_OK);
    CHECK_EQ_INT(scheme_write_string(gc, out, s, 3, 6),
                 SCHEME_ERROR_OUT_OF_RANGE);
    CHECK_EQ_INT(scheme_write_utf8(gc, out, (const uint8_t *)"!", 1),
                 SCHEME_OK);
    CHECK_EQ_INT(scheme_newline(gc, out), SCHEME_OK);
    scheme_gc_collect(gc);
    CHECK_EQ_INT(scheme_get_output_string(gc, out, &s), SCHEME_OK);
    CHECK(string_is(s, "\xF0\x9F\x98\x80\xCE\xBBll!\n"));

    /* Large output grows the buffer. */
    for (int i = 0; i < 10000; i++)
        scheme_write_utf8(gc, out, (const uint8_t *)"0123456789", 10);
    CHECK_EQ_INT(scheme_get_output_string(gc, out, &s), SCHEME_OK);
    CHECK_EQ_INT(scheme_string_length(s), 100006);

    /* The output stays available after closing. */
    CHECK_EQ_INT(scheme_close_port(gc, out), SCHEME_OK);
    CHECK_EQ_INT(scheme_write_char(gc, out, 'x'), SCHEME_ERROR_CLOSED_PORT);
    CHECK_EQ_INT(scheme_flush_output_port(gc, out),
                 SCHEME_ERROR_CLOSED_PORT);
    CHECK_EQ_INT(scheme_get_output_string(gc, out, &s), SCHEME_OK);
    CHECK_EQ_INT(scheme_string_length(s), 100006);
    SCHEME_GC_UNPROTECT(gc, out);

    CHECK_EQ_INT(scheme_open_output_string(gc, &out), SCHEME_OK);
    CHECK_EQ_INT(scheme_get_output_string(gc, out, &s), SCHEME_OK);
    CHECK(string_is(s, ""));

    scheme_value bout, bv;
    CHECK_EQ_INT(scheme_open_output_bytevector(gc, &bout), SCHEME_OK);
    CHECK_EQ_INT(scheme_get_output_bytevector(gc, bout, &bv), SCHEME_OK);
    CHECK_EQ_INT(scheme_bytevector_length(bv), 0);

    CHECK_EQ_INT(scheme_open_output_bytevector(gc, &bout), SCHEME_OK);
    CHECK(scheme_make_bytevector(gc, 3, 7, &bv));
    CHECK_EQ_INT(scheme_write_u8(gc, bout, 200), SCHEME_OK);
    CHECK_EQ_INT(scheme_write_bytevector(gc, bout, bv, 1, 3), SCHEME_OK);
    CHECK_EQ_INT(scheme_write_bytevector(gc, bout, bv, 2, 1),
                 SCHEME_ERROR_OUT_OF_RANGE);
    CHECK_EQ_INT(scheme_get_output_bytevector(gc, bout, &bv), SCHEME_OK);
    CHECK_EQ_INT(scheme_bytevector_length(bv), 3);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(bv, 0), 200);
    CHECK_EQ_INT(scheme_bytevector_u8_ref(bv, 2), 7);
}

/* A source that hands out its text a few bytes at a time. */
typedef struct {
    const char *text;
    size_t pos;
    size_t step;
    bool fail;
    int closed;
    char sink[200000];
    size_t sink_len;
    int writes;
} source;

static bool source_read(void *state, uint8_t *buf, size_t cap,
                        size_t *count)
{
    source *s = state;
    if (s->fail)
        return false;
    size_t n = strlen(s->text + s->pos);
    if (n > s->step)
        n = s->step;
    if (n > cap)
        n = cap;
    memcpy(buf, s->text + s->pos, n);
    s->pos += n;
    *count = n;
    return true;
}

static bool source_write(void *state, const uint8_t *buf, size_t len)
{
    source *s = state;
    if (s->fail)
        return false;
    memcpy(s->sink + s->sink_len, buf, len);
    s->sink_len += len;
    s->writes++;
    return true;
}

static void source_close(void *state)
{
    ((source *)state)->closed++;
}

static const scheme_port_ops SOURCE_OPS = { source_read, source_write, NULL,
                                            source_close };

static source src;

static scheme_value source_port(const char *text, size_t step,
                                unsigned flags)
{
    /* Ports left over from earlier tests must not count. */
    scheme_gc_collect(gc);
    memset(&src, 0, sizeof(src));
    src.text = text;
    src.step = step;
    scheme_value p = scheme_false();
    CHECK_EQ_INT(scheme_make_port(gc, &SOURCE_OPS, &src, flags, &p),
                 SCHEME_OK);
    return p;
}

static void test_custom_input(void)
{
    scheme_value p = source_port("a\xCE\xBB\xE2\x82\xAC\n" "end", 1,
                                 SCHEME_PORT_INPUT);
    SCHEME_GC_PROTECT(gc, p);
    scheme_value c, s;
    bool ready = true;
    CHECK_EQ_INT(scheme_char_ready(gc, p, &ready), SCHEME_OK);
    CHECK(!ready);
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 'a'));
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 0x3BB));
    scheme_peek_char(gc, p, &c);
    CHECK(char_is(c, 0x20AC));
    CHECK_EQ_INT(scheme_read_line(gc, p, &s), SCHEME_OK);
    CHECK(string_is(s, "\xE2\x82\xAC"));
    CHECK_EQ_INT(scheme_read_line(gc, p, &s), SCHEME_OK);
    CHECK(string_is(s, "end"));
    CHECK_EQ_INT(scheme_read_char(gc, p, &c), SCHEME_OK);
    CHECK(scheme_is_eof(c));

    CHECK_EQ_INT(src.closed, 0);
    CHECK_EQ_INT(scheme_close_port(gc, p), SCHEME_OK);
    CHECK_EQ_INT(scheme_close_port(gc, p), SCHEME_OK);
    CHECK_EQ_INT(src.closed, 1);
    SCHEME_GC_UNPROTECT(gc, p);

    p = source_port("abc", 2, SCHEME_PORT_INPUT);
    src.fail = true;
    CHECK_EQ_INT(scheme_read_char(gc, p, &c), SCHEME_ERROR_IO);
    CHECK_EQ_INT(scheme_read(gc, p, NULL, &c, NULL), SCHEME_ERROR_IO);

    /* An unreachable port is closed when it is collected. */
    src.fail = false;
    scheme_gc_collect(gc);
    CHECK_EQ_INT(src.closed, 1);

    p = source_port("", 1, SCHEME_PORT_INPUT | SCHEME_PORT_BINARY);
    CHECK_EQ_INT(scheme_read_u8(gc, p, &c), SCHEME_OK);
    CHECK(scheme_is_eof(c));
}

static void test_custom_output(void)
{
    scheme_value p = source_port("", 1, SCHEME_PORT_OUTPUT);
    SCHEME_GC_PROTECT(gc, p);
    CHECK_EQ_INT(scheme_write_utf8(gc, p, (const uint8_t *)"abc", 3),
                 SCHEME_OK);
    CHECK_EQ_INT(src.sink_len, 0);
    CHECK_EQ_INT(scheme_flush_output_port(gc, p), SCHEME_OK);
    CHECK_EQ_INT(src.sink_len, 3);
    CHECK_EQ_INT(scheme_flush_output_port(gc, p), SCHEME_OK);
    CHECK_EQ_INT(src.writes, 1);

    /* Output beyond the buffer is passed on, in order. */
    static char big[150000];
    for (size_t i = 0; i < sizeof(big); i++)
        big[i] = (char)('a' + i % 26);
    CHECK_EQ_INT(scheme_write_char(gc, p, 'x'), SCHEME_OK);
    CHECK_EQ_INT(scheme_write_utf8(gc, p, (const uint8_t *)big,
                                   sizeof(big)),
                 SCHEME_OK);
    for (int i = 0; i < 5000; i++)
        CHECK_EQ_INT(scheme_write_char(gc, p, 'y'), SCHEME_OK);
    CHECK(src.sink_len > 3);
    CHECK_EQ_INT(scheme_close_port(gc, p), SCHEME_OK);
    CHECK_EQ_INT(src.closed, 1);
    CHECK_EQ_INT(src.sink_len, 3 + 1 + sizeof(big) + 5000);
    CHECK(memcmp(src.sink, "abcx", 4) == 0);
    CHECK(memcmp(src.sink + 4, big, sizeof(big)) == 0);
    CHECK(src.sink[src.sink_len - 1] == 'y');
    SCHEME_GC_UNPROTECT(gc, p);

    p = source_port("", 1, SCHEME_PORT_OUTPUT);
    scheme_write_char(gc, p, 'a');
    src.fail = true;
    CHECK_EQ_INT(scheme_flush_output_port(gc, p), SCHEME_ERROR_IO);
    CHECK_EQ_INT(scheme_close_port(gc, p), SCHEME_ERROR_IO);
    CHECK_EQ_INT(src.closed, 1);

    /* Collecting an open output port flushes it. */
    p = source_port("", 1, SCHEME_PORT_OUTPUT);
    scheme_write_utf8(gc, p, (const uint8_t *)"left", 4);
    scheme_gc_collect(gc);
    CHECK_EQ_INT(src.closed, 1);
    CHECK_EQ_BYTES(src.sink, src.sink_len, "left");
}

static void test_files(void)
{
    scheme_value p;
    CHECK_EQ_INT(scheme_open_file(gc, "/nonexistent/dir/file",
                                  SCHEME_PORT_INPUT, &p),
                 SCHEME_ERROR_FILE);

    FILE *f = tmpfile();
    CHECK(f != NULL);
    if (f == NULL)
        return;
    CHECK_EQ_INT(scheme_make_file_port(gc, f, SCHEME_PORT_OUTPUT, false, &p),
                 SCHEME_OK);
    scheme_write_utf8(gc, p, (const uint8_t *)"(a b) c\n", 8);
    CHECK_EQ_INT(scheme_close_port(gc, p), SCHEME_OK);
    rewind(f);
    CHECK_EQ_INT(scheme_make_file_port(gc, f, SCHEME_PORT_INPUT, true, &p),
                 SCHEME_OK);
    SCHEME_GC_PROTECT(gc, p);
    scheme_value d, c;
    CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_pair(d));
    CHECK_EQ_INT(scheme_read_char(gc, p, &c), SCHEME_OK);
    CHECK(char_is(c, ' '));
    CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_symbol(d));
    CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_eof(d));
    CHECK_EQ_INT(scheme_close_port(gc, p), SCHEME_OK);
    SCHEME_GC_UNPROTECT(gc, p);
}

/* The datum and the characters after it, for every chunk size. */
static void test_read_then_chars(void)
{
    static const char text[] = "(a \"b\" #(1 2)) ;c\n x\xCE\xBB";
    for (size_t step = 1; step <= sizeof(text); step++) {
        scheme_value p = source_port(text, step, SCHEME_PORT_INPUT);
        SCHEME_GC_PROTECT(gc, p);
        scheme_value d, c;
        CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
        CHECK(scheme_is_pair(d));
        const scheme__port *port = scheme__port_of(p);
        CHECK_EQ_INT(port->position.line, 1);
        CHECK_EQ_INT(port->position.column, 15);
        CHECK_EQ_INT(scheme_read_char(gc, p, &c), SCHEME_OK);
        CHECK(char_is(c, ' '));
        CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
        CHECK(scheme_is_symbol(d));
        CHECK_EQ_INT(port->position.line, 2);
        CHECK_EQ_INT(port->position.column, 4);
        CHECK_EQ_INT(scheme_read_char(gc, p, &c), SCHEME_OK);
        CHECK(scheme_is_eof(c));
        SCHEME_GC_UNPROTECT(gc, p);
    }
}

/* Tokens longer than the buffer, arriving in pieces. */
static void test_long_tokens(void)
{
    enum { N = 200000 };
    char *text = malloc(2 * N + 16);
    size_t len = 0;
    text[len++] = '"';
    for (size_t i = 0; i < N; i++)
        len += (size_t)sprintf(text + len, i % 7 ? "a" : "\xCE\xBB");
    len += (size_t)sprintf(text + len, "\" sym");
    for (size_t step = 3000; step <= 9000; step += 6000) {
        scheme_value p = source_port(text, step, SCHEME_PORT_INPUT);
        SCHEME_GC_PROTECT(gc, p);
        scheme_value d, c;
        CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
        CHECK(scheme_is_string(d) && scheme_string_length(d) == N);
        CHECK(scheme_string_ref(d, 0) == 0x3BB);
        CHECK(scheme_string_ref(d, N - 1) == 'a');
        CHECK_EQ_INT(scheme__port_of(p)->position.column, N + 3);
        CHECK_EQ_INT(scheme_read_char(gc, p, &c), SCHEME_OK);
        CHECK(char_is(c, ' '));
        CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
        CHECK(scheme_is_symbol(d));
        SCHEME_GC_UNPROTECT(gc, p);
    }
    free(text);
}

/* Characters read by hand count toward the positions of data. */
static void test_positions(void)
{
    scheme_value p = input("\xEF\xBB\xBFxy\r\n\rz (w)");
    SCHEME_GC_PROTECT(gc, p);
    scheme_value c, d;
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 0xFEFF));
    scheme_read_char(gc, p, &c);
    CHECK(char_is(c, 'x'));
    scheme_source_map *map = scheme_source_map_new();
    CHECK_EQ_INT(scheme_read(gc, p, map, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_symbol(d));
    CHECK_EQ_INT(scheme_read(gc, p, map, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_symbol(d));
    CHECK_EQ_INT(scheme_read(gc, p, map, &d, NULL), SCHEME_OK);
    scheme_lexer_position pos = { 0, 0 };
    CHECK(scheme_source_map_find(map, d, &pos));
    CHECK_EQ_INT(pos.line, 3);
    CHECK_EQ_INT(pos.column, 3);
    scheme_source_map_free(map);
    SCHEME_GC_UNPROTECT(gc, p);

    /* A byte order mark is skipped only at the start of a stream. */
    scheme_value q = input("\xEF\xBB\xBF" "a \xEF\xBB\xBF");
    SCHEME_GC_PROTECT(gc, q);
    CHECK_EQ_INT(scheme_read(gc, q, NULL, &d, NULL), SCHEME_OK);
    CHECK(scheme_is_symbol(d));
    CHECK_EQ_INT(scheme__port_of(q)->position.column, 2);
    scheme_read_char(gc, q, &c);
    CHECK_EQ_INT(scheme_read(gc, q, NULL, &d, NULL), SCHEME_ERROR_READ);
    CHECK_EQ_INT(scheme__port_of(q)->position.column, 4);
    SCHEME_GC_UNPROTECT(gc, q);
}

static void test_fold_case(void)
{
    scheme_value p = input("#!fold-case ABC (DEF) #!no-fold-case GHI");
    SCHEME_GC_PROTECT(gc, p);
    scheme_value d;
    size_t len;
    CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
    CHECK_EQ_BYTES(scheme_symbol_name_utf8(d, &len), len, "abc");
    CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
    CHECK_EQ_BYTES(scheme_symbol_name_utf8(scheme_car(d), &len), len, "def");
    CHECK_EQ_INT(scheme_read(gc, p, NULL, &d, NULL), SCHEME_OK);
    CHECK_EQ_BYTES(scheme_symbol_name_utf8(d, &len), len, "GHI");
    SCHEME_GC_UNPROTECT(gc, p);
}

int main(void)
{
    gc = scheme_gc_new();
    test_read_char();
    test_read_line();
    test_read_string();
    test_binary_input();
    test_kinds();
    test_output();
    test_custom_input();
    test_custom_output();
    test_files();
    test_read_then_chars();
    test_long_tokens();
    test_positions();
    test_fold_case();
    scheme_gc_free(gc);
    return CHECK_DONE();
}
