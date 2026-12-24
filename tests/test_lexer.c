#include "check.h"
#include "lexer.h"

enum { MAX_TOKENS = 128, MAX_TEXT = 64 };

/* Tokens with a copy of their text, which lives only as long as the lexer. */
typedef struct {
    scheme_token tokens[MAX_TOKENS];
    char texts[MAX_TOKENS][MAX_TEXT];
    size_t count;
} token_list;

/* Feeds the input in chunks of the given size, then finishes, collecting
 * all tokens up to EOF. SCHEME_TOKEN_INCOMPLETE is not recorded. */
static void lex_chunked(const char *input, size_t len, size_t chunk,
                        token_list *out)
{
    scheme_lexer *lx = scheme_lexer_new();
    size_t fed = 0;
    out->count = 0;

    for (;;) {
        scheme_token tok = scheme_lexer_next(lx);
        if (tok.type == SCHEME_TOKEN_INCOMPLETE) {
            CHECK(fed <= len);
            if (fed == len) {
                scheme_lexer_finish(lx);
            } else {
                size_t n = len - fed < chunk ? len - fed : chunk;
                CHECK(scheme_lexer_feed(lx, (const uint8_t *)input + fed, n));
                fed += n;
            }
            continue;
        }
        if (out->count < MAX_TOKENS) {
            CHECK(tok.text_len < MAX_TEXT);
            if (tok.text_len < MAX_TEXT)
                scheme_lexer_text(lx, &tok,
                                  (uint8_t *)out->texts[out->count]);
            out->tokens[out->count++] = tok;
        }
        if (tok.type == SCHEME_TOKEN_EOF)
            break;
    }
    scheme_lexer_free(lx);
}

static void lex(const char *input, token_list *out)
{
    lex_chunked(input, strlen(input), strlen(input) + 1, out);
}

/* Checks that the tokens do not depend on how the input is split. */
static void check_chunking(const char *input)
{
    token_list whole, split;
    size_t len = strlen(input);
    lex(input, &whole);

    for (size_t chunk = 1; chunk <= len; chunk++) {
        lex_chunked(input, len, chunk, &split);
        bool same = split.count == whole.count;
        for (size_t i = 0; same && i < whole.count; i++) {
            const scheme_token *a = &whole.tokens[i], *b = &split.tokens[i];
            same = a->type == b->type
                   && a->start.line == b->start.line
                   && a->start.column == b->start.column
                   && a->text_len == b->text_len
                   && memcmp(whole.texts[i], split.texts[i], a->text_len) == 0
                   && memcmp(&a->value, &b->value, sizeof(a->value)) == 0;
        }
        CHECK(same);
    }
}

static void check_error(const scheme_token *tok, scheme_lexer_error error,
                        size_t line, size_t column)
{
    CHECK_EQ_INT(tok->type, SCHEME_TOKEN_ERROR);
    CHECK_EQ_INT(tok->value.error, error);
    CHECK_EQ_INT(tok->start.line, line);
    CHECK_EQ_INT(tok->start.column, column);
}

static void check_only_eof(const char *input)
{
    token_list t;
    lex(input, &t);
    CHECK_EQ_INT(t.count, 1);
    CHECK_EQ_INT(t.tokens[0].type, SCHEME_TOKEN_EOF);
}

static void test_empty(void)
{
    scheme_lexer *lx = scheme_lexer_new();
    CHECK(lx != NULL);
    CHECK_EQ_INT(scheme_lexer_next(lx).type, SCHEME_TOKEN_INCOMPLETE);
    scheme_lexer_finish(lx);
    CHECK_EQ_INT(scheme_lexer_next(lx).type, SCHEME_TOKEN_EOF);
    CHECK_EQ_INT(scheme_lexer_next(lx).type, SCHEME_TOKEN_EOF);
    scheme_lexer_free(lx);
    scheme_lexer_free(NULL);
}

static void test_atmosphere(void)
{
    check_only_eof(" \t\n\r\n");
    check_only_eof("; a comment\n");
    check_only_eof("; a comment at the end");
    check_only_eof("#| block |#");
    check_only_eof("#| outer #| inner |# still outer |#");
    check_only_eof("#|| |#");
    check_only_eof("#| a | b # c |#");
    check_only_eof(" ; one\n#| two |# ; three\n\n");
}

/* Pieces that may continue must wait for more input. */
static void test_incomplete(void)
{
    static const char *const inputs[] = {
        " ", "; comment", "#", "#| open", "#| ends with |", "\xC3",
    };
    for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++) {
        scheme_lexer *lx = scheme_lexer_new();
        scheme_lexer_feed(lx, (const uint8_t *)inputs[i], strlen(inputs[i]));
        CHECK_EQ_INT(scheme_lexer_next(lx).type, SCHEME_TOKEN_INCOMPLETE);
        scheme_lexer_free(lx);
    }
}

static bool pending_after(const char *input)
{
    scheme_lexer *lx = scheme_lexer_new();
    scheme_lexer_feed(lx, (const uint8_t *)input, strlen(input));
    CHECK_EQ_INT(scheme_lexer_next(lx).type, SCHEME_TOKEN_INCOMPLETE);
    bool pending = scheme_lexer_has_pending_input(lx);
    scheme_lexer_free(lx);
    return pending;
}

static void test_pending_input(void)
{
    CHECK(!pending_after(""));
    CHECK(!pending_after(" \n"));
    CHECK(!pending_after("; done\n"));
    CHECK(pending_after("; open"));
    CHECK(pending_after("#| open\n"));
    CHECK(pending_after("\xC3"));
}

static void test_positions(void)
{
    token_list t;

    lex("\n\r\n\r  \xFF", &t);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_INVALID_UTF8, 4, 3);

    /* Columns count code points: "é" is one column. */
    lex("#| éé |#\xFF", &t);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_INVALID_UTF8, 1, 9);

    lex("\t\xFF", &t);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_INVALID_UTF8, 1, 2);
}

/* CR LF split across two chunks still counts as one line ending. */
static void test_split_crlf(void)
{
    scheme_lexer *lx = scheme_lexer_new();
    scheme_lexer_feed(lx, (const uint8_t *)"\r", 1);
    CHECK_EQ_INT(scheme_lexer_next(lx).type, SCHEME_TOKEN_INCOMPLETE);
    scheme_lexer_feed(lx, (const uint8_t *)"\n\xFF", 2);
    scheme_lexer_finish(lx);
    scheme_token tok = scheme_lexer_next(lx);
    check_error(&tok, SCHEME_LEXER_ERROR_INVALID_UTF8, 2, 1);
    scheme_lexer_free(lx);
}

static void test_bom(void)
{
    token_list t;

    lex("\xEF\xBB\xBF\xFF", &t);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_INVALID_UTF8, 1, 1);

    check_only_eof("\xEF\xBB\xBF");
    check_chunking("\xEF\xBB\xBF \xFF");

    /* A truncated BOM at the end of input is invalid UTF-8. */
    lex("\xEF\xBB", &t);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_INVALID_UTF8, 1, 1);
}

static void test_invalid_utf8(void)
{
    token_list t;

    lex("\xFF \xC3", &t);
    CHECK_EQ_INT(t.count, 3);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_INVALID_UTF8, 1, 1);
    check_error(&t.tokens[1], SCHEME_LEXER_ERROR_INVALID_UTF8, 1, 3);
    CHECK_EQ_INT(t.tokens[2].type, SCHEME_TOKEN_EOF);

    /* Invalid bytes inside a comment: one error, the comment is skipped. */
    lex("; a\xFF b\xFF\n#| \xFF |#", &t);
    CHECK_EQ_INT(t.count, 3);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_INVALID_UTF8, 1, 4);
    check_error(&t.tokens[1], SCHEME_LEXER_ERROR_INVALID_UTF8, 2, 4);
    CHECK_EQ_INT(t.tokens[2].type, SCHEME_TOKEN_EOF);
}

static void test_unterminated_comment(void)
{
    token_list t;
    lex("  #| never #| closed |#", &t);
    CHECK_EQ_INT(t.count, 2);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_UNTERMINATED_COMMENT, 1, 3);
    CHECK_EQ_INT(t.tokens[1].type, SCHEME_TOKEN_EOF);
}

/* Deep nesting must not recurse: 200000 levels would overflow the stack. */
static void test_deep_nesting(void)
{
    enum { DEPTH = 200000 };
    static char input[2 * DEPTH + 1];
    for (size_t i = 0; i < DEPTH; i++)
        memcpy(input + 2 * i, "#|", 2);

    token_list t;
    lex(input, &t);
    CHECK_EQ_INT(t.count, 2);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_UNTERMINATED_COMMENT, 1, 1);

    for (size_t i = 0; i < DEPTH; i++)
        memcpy(input + 2 * i, i < DEPTH / 2 ? "#|" : "|#", 2);
    check_only_eof(input);
}

typedef struct {
    scheme_token_type type;
    const char *text;   /* NULL: not checked */
} expected;

#define TOK(t) { SCHEME_TOKEN_##t, NULL }
#define TXT(t, s) { SCHEME_TOKEN_##t, s }
#define CHECK_TOKENS(input, ...)                                           \
    check_tokens((input), (const expected[]){ __VA_ARGS__ },               \
                 sizeof((const expected[]){ __VA_ARGS__ }) / sizeof(expected))

/* Checks the token types and texts; EOF is expected after them. */
static void check_tokens(const char *input, const expected *exp, size_t n)
{
    token_list t;
    lex(input, &t);
    CHECK_EQ_INT(t.count, n + 1);
    if (t.count != n + 1) {
        fprintf(stderr, "  input: %s\n", input);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        CHECK_EQ_INT(t.tokens[i].type, exp[i].type);
        if (exp[i].text != NULL)
            CHECK_EQ_BYTES(t.texts[i], t.tokens[i].text_len, exp[i].text);
    }
    CHECK_EQ_INT(t.tokens[n].type, SCHEME_TOKEN_EOF);
}

static void check_single_error(const char *input, scheme_lexer_error error)
{
    token_list t;
    lex(input, &t);
    CHECK_EQ_INT(t.count, 2);
    CHECK_EQ_INT(t.tokens[0].type, SCHEME_TOKEN_ERROR);
    CHECK_EQ_INT(t.tokens[0].value.error, error);
    if (t.count != 2 || t.tokens[0].type != SCHEME_TOKEN_ERROR
        || t.tokens[0].value.error != error)
        fprintf(stderr, "  input: %s\n", input);
}

static void test_punctuation(void)
{
    CHECK_TOKENS("( ) #( #u8( #U8( ' ` , ,@ . #;",
                 TOK(LPAREN), TOK(RPAREN), TOK(VECTOR_START),
                 TOK(BYTEVECTOR_START), TOK(BYTEVECTOR_START), TOK(QUOTE),
                 TOK(QUASIQUOTE), TOK(UNQUOTE), TOK(UNQUOTE_SPLICING),
                 TOK(DOT), TOK(DATUM_COMMENT));
    CHECK_TOKENS("'(a)`b ,c ,@d", TOK(QUOTE), TOK(LPAREN), TXT(IDENTIFIER, "a"),
                 TOK(RPAREN), TOK(QUASIQUOTE), TXT(IDENTIFIER, "b"),
                 TOK(UNQUOTE), TXT(IDENTIFIER, "c"), TOK(UNQUOTE_SPLICING),
                 TXT(IDENTIFIER, "d"));
    CHECK_TOKENS(", @", TOK(UNQUOTE), TXT(IDENTIFIER, "@"));
    CHECK_TOKENS("(a . b)", TOK(LPAREN), TXT(IDENTIFIER, "a"), TOK(DOT),
                 TXT(IDENTIFIER, "b"), TOK(RPAREN));

    token_list t;
    lex("[ ] { }", &t);
    CHECK_EQ_INT(t.count, 5);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_RESERVED_CHAR, 1, 1);
    check_error(&t.tokens[3], SCHEME_LEXER_ERROR_RESERVED_CHAR, 1, 7);
}

static void test_strings(void)
{
    CHECK_TOKENS("\"hello\"", TXT(STRING, "hello"));
    CHECK_TOKENS("\"\"", TXT(STRING, ""));
    CHECK_TOKENS("\"two words\" \"x\"", TXT(STRING, "two words"),
                 TXT(STRING, "x"));
    CHECK_TOKENS("\"\\a\\b\\t\\n\\r\\\"\\\\\\|\"",
                 TXT(STRING, "\a\b\t\n\r\"\\|"));
    CHECK_TOKENS("\"\\x41;\\x3bb;\\X3BB;\"", TXT(STRING, "Aλλ"));
    CHECK_TOKENS("\"a\nb\"", TXT(STRING, "a\nb"));
    CHECK_TOKENS("\"a\\   \n   b\"", TXT(STRING, "ab"));
    CHECK_TOKENS("\"a\\\r\n\tb\"", TXT(STRING, "ab"));
    CHECK_TOKENS("\"a\\\rb\"", TXT(STRING, "ab"));
    CHECK_TOKENS("\"naïve\"", TXT(STRING, "naïve"));
    CHECK_TOKENS("\"a(b)c;d|e\"", TXT(STRING, "a(b)c;d|e"));

    token_list t;
    lex("\"\\x0;\"", &t);
    CHECK_EQ_INT(t.tokens[0].text_len, 1);
    CHECK(t.texts[0][0] == '\0');

    check_single_error("\"\\q\"", SCHEME_LEXER_ERROR_INVALID_ESCAPE);
    check_single_error("\"\\x;\"", SCHEME_LEXER_ERROR_INVALID_ESCAPE);
    check_single_error("\"\\x41\"", SCHEME_LEXER_ERROR_INVALID_ESCAPE);
    check_single_error("\"\\xD800;\"", SCHEME_LEXER_ERROR_INVALID_ESCAPE);
    check_single_error("\"\\x110000;\"", SCHEME_LEXER_ERROR_INVALID_ESCAPE);
    check_single_error("\"\\xFFFFFFFFFF;\"",
                       SCHEME_LEXER_ERROR_INVALID_ESCAPE);
    check_single_error("\"a\\ b\"", SCHEME_LEXER_ERROR_INVALID_ESCAPE);
    check_single_error("\"a\xFF\"", SCHEME_LEXER_ERROR_INVALID_UTF8);
    check_single_error("\"abc", SCHEME_LEXER_ERROR_UNTERMINATED_STRING);
    check_single_error("\"abc\\", SCHEME_LEXER_ERROR_UNTERMINATED_STRING);

    /* The string is read to its end before the error is reported. */
    lex("\"a\\qb c\" x", &t);
    CHECK_EQ_INT(t.count, 3);
    check_error(&t.tokens[0], SCHEME_LEXER_ERROR_INVALID_ESCAPE, 1, 1);
    CHECK_EQ_INT(t.tokens[1].type, SCHEME_TOKEN_IDENTIFIER);
    CHECK_EQ_INT(t.tokens[1].start.column, 10);
}

static void test_vertical_line_identifiers(void)
{
    CHECK_TOKENS("|two words|", TXT(IDENTIFIER, "two words"));
    CHECK_TOKENS("|H\\x65;llo|", TXT(IDENTIFIER, "Hello"));
    CHECK_TOKENS("|\\t\\t|", TXT(IDENTIFIER, "\t\t"));
    CHECK_TOKENS("||", TXT(IDENTIFIER, ""));
    CHECK_TOKENS("|a\\|b|", TXT(IDENTIFIER, "a|b"));
    CHECK_TOKENS("|a\"b|", TXT(IDENTIFIER, "a\"b"));
    CHECK_TOKENS("|a|b", TXT(IDENTIFIER, "a"), TXT(IDENTIFIER, "b"));
    check_single_error("|abc", SCHEME_LEXER_ERROR_UNTERMINATED_IDENTIFIER);
    check_single_error("|a\\qb|", SCHEME_LEXER_ERROR_INVALID_ESCAPE);
}

static void test_identifiers(void)
{
    static const char *const valid[] = {
        "+", "-", "...", "+soup+", "<=?", "->string", "a34kTMNs", "lambda",
        "list->vector", "q", "V17a", "the-word-recursion-has-many-meanings",
        "@x", "+.a", "+..", "-@", "..a", "!$%&*/:<=>?^_~", "a+-.@1",
        "inf.0", "+inf.1", "λ", "x²", "a\u200Db", "\u200Da", "\u0301a",
        "a\u0903", "a\u0663",
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(*valid); i++)
        CHECK_TOKENS(valid[i], TXT(IDENTIFIER, valid[i]));

    static const char *const invalid[] = {
        "1+", "+1a", "-5x", "a'b", "a#b", "a[b", ".1a", "+.", "\\",
        "\u0903a", "\u20DDa", "\u0663a", "a\u200Eb", "\u00A0",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        check_single_error(invalid[i], SCHEME_LEXER_ERROR_INVALID_TOKEN);
}

static void test_numbers(void)
{
    static const char *const valid[] = {
        "0", "42", "-17", "+5", "1.5", ".5", "-.5", "1.", "1e10", "1E-3",
        "1.5e+2", ".5e1", "1/2", "-3/4", "#x1F", "#XfF", "#b101", "#o17",
        "#d99", "#e1.5", "#i3", "#x#e1F", "#e#x10", "#I#D1e2", "+inf.0",
        "-inf.0", "+nan.0", "-nan.0", "+INF.0", "+i", "-i", "1+2i", "1-2i",
        "1+i", "-2.5-3.5i", "+5i", "1@2", "-1.5@+2", "+inf.0i", "1+inf.0i",
        "-nan.0-inf.0i", "#x1+2i", "#b1/10", "1/2+3/4i",
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(*valid); i++)
        CHECK_TOKENS(valid[i], TXT(NUMBER, valid[i]));

    static const char *const invalid[] = {
        "1/", "1/2e3", "1e", "5i", "1..2", "1+2", "1++2i", "1+2i3", "1@",
        "1.5/2", "-", "+-1",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        token_list t;
        lex(invalid[i], &t);
        CHECK(t.tokens[0].type != SCHEME_TOKEN_NUMBER);
    }

    static const char *const invalid_prefixed[] = {
        "#b2", "#x1.5", "#e#e1", "#x#b1", "#xg", "#e", "#x", "#o8",
    };
    for (size_t i = 0;
         i < sizeof(invalid_prefixed) / sizeof(*invalid_prefixed); i++)
        check_single_error(invalid_prefixed[i],
                           SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX);
}

static void test_booleans(void)
{
    static const struct {
        const char *text;
        bool value;
    } cases[] = {
        { "#t", true },  { "#f", false },     { "#true", true },
        { "#false", false }, { "#T", true },  { "#TRUE", true },
        { "#False", false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        token_list t;
        lex(cases[i].text, &t);
        CHECK_EQ_INT(t.tokens[0].type, SCHEME_TOKEN_BOOLEAN);
        CHECK_EQ_INT(t.tokens[0].value.boolean, cases[i].value);
    }
    CHECK_TOKENS("#t(", TOK(BOOLEAN), TOK(LPAREN));
    check_single_error("#tru", SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX);
    check_single_error("#t1", SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX);
}

static void check_character(const char *input, unicode_codepoint value)
{
    token_list t;
    lex(input, &t);
    CHECK_EQ_INT(t.count, 2);
    CHECK_EQ_INT(t.tokens[0].type, SCHEME_TOKEN_CHARACTER);
    CHECK_EQ_INT(t.tokens[0].value.character, value);
}

static void test_characters(void)
{
    check_character("#\\a", 'a');
    check_character("#\\A", 'A');
    check_character("#\\(", '(');
    check_character("#\\)", ')');
    check_character("#\\;", ';');
    check_character("#\\ ", ' ');
    check_character("#\\x", 'x');
    check_character("#\\x41", 'A');
    check_character("#\\X41", 'A');
    check_character("#\\x3BB", 0x3BB);
    check_character("#\\x0", 0);
    check_character("#\\λ", 0x3BB);
    check_character("#\\alarm", 0x07);
    check_character("#\\backspace", 0x08);
    check_character("#\\delete", 0x7F);
    check_character("#\\escape", 0x1B);
    check_character("#\\newline", 0x0A);
    check_character("#\\null", 0x00);
    check_character("#\\return", 0x0D);
    check_character("#\\space", 0x20);
    check_character("#\\tab", 0x09);

    CHECK_TOKENS("#\\((", TOK(CHARACTER), TOK(LPAREN));
    CHECK_TOKENS("#\\  x", TOK(CHARACTER), TXT(IDENTIFIER, "x"));

    static const char *const invalid[] = {
        "#\\nonsense", "#\\Space", "#\\ab", "#\\xD800", "#\\x110000",
        "#\\xFFFFFFFFFF", "#\\xg", "#\\",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        check_single_error(invalid[i], SCHEME_LEXER_ERROR_INVALID_CHARACTER);
}

static void test_fold_case(void)
{
    CHECK_TOKENS("#!fold-case ABC Straße |XY| #!no-fold-case ABC",
                 TXT(IDENTIFIER, "abc"), TXT(IDENTIFIER, "strasse"),
                 TXT(IDENTIFIER, "XY"), TXT(IDENTIFIER, "ABC"));
    CHECK_TOKENS("#!FOLD-CASE X", TXT(IDENTIFIER, "x"));
    CHECK_TOKENS("#!fold-case(", TOK(LPAREN));
    CHECK_TOKENS("#!fold-case 1E5", TXT(NUMBER, "1E5"));

    token_list t;
    lex("#!fold-case #\\SPACE #\\A", &t);
    CHECK_EQ_INT(t.tokens[0].value.character, ' ');
    CHECK_EQ_INT(t.tokens[1].value.character, 'A');

    check_single_error("#!foo", SCHEME_LEXER_ERROR_INVALID_DIRECTIVE);
    check_single_error("#!fold-casex", SCHEME_LEXER_ERROR_INVALID_DIRECTIVE);
    check_single_error("#!", SCHEME_LEXER_ERROR_INVALID_DIRECTIVE);
}

static void test_labels(void)
{
    token_list t;
    lex("#0=(a . #0#) #12# #0=a", &t);
    CHECK_EQ_INT(t.tokens[0].type, SCHEME_TOKEN_LABEL_DEF);
    CHECK_EQ_INT(t.tokens[0].value.label, 0);
    CHECK_EQ_INT(t.tokens[4].type, SCHEME_TOKEN_LABEL_REF);
    CHECK_EQ_INT(t.tokens[4].value.label, 0);
    CHECK_EQ_INT(t.tokens[6].type, SCHEME_TOKEN_LABEL_REF);
    CHECK_EQ_INT(t.tokens[6].value.label, 12);
    CHECK_EQ_INT(t.tokens[7].type, SCHEME_TOKEN_LABEL_DEF);
    CHECK_EQ_INT(t.tokens[8].type, SCHEME_TOKEN_IDENTIFIER);

    check_single_error("#99999999999999999999999=",
                       SCHEME_LEXER_ERROR_INVALID_LABEL);
    check_single_error("#1x", SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX);
    check_single_error("#1", SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX);
}

static void test_hash_errors(void)
{
    check_single_error("#", SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX);
    check_single_error("#z", SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX);
    check_single_error("#u8", SCHEME_LEXER_ERROR_INVALID_HASH_SYNTAX);
    CHECK_TOKENS("#u9(", TOK(ERROR), TOK(LPAREN));
    check_single_error("#a\xFF", SCHEME_LEXER_ERROR_INVALID_UTF8);
}

static void test_form_feed(void)
{
    token_list t;
    lex("a\fb\f\n\fc", &t);
    CHECK_EQ_INT(t.count, 4);
    CHECK_EQ_INT(t.tokens[1].start.line, 1);
    CHECK_EQ_INT(t.tokens[1].start.column, 3);
    CHECK_EQ_INT(t.tokens[2].start.line, 2);
    CHECK_EQ_INT(t.tokens[2].start.column, 2);

    CHECK_TOKENS("#t\f#\\a\f", TOK(BOOLEAN), TOK(CHARACTER));
    check_single_error("\"a\\\f\nb\"", SCHEME_LEXER_ERROR_INVALID_ESCAPE);
}

static void test_error_recovery(void)
{
    CHECK_TOKENS("(foo 1+ bar)", TOK(LPAREN), TXT(IDENTIFIER, "foo"),
                 TOK(ERROR), TXT(IDENTIFIER, "bar"), TOK(RPAREN));
    CHECK_TOKENS("#zz(a)", TOK(ERROR), TOK(LPAREN), TXT(IDENTIFIER, "a"),
                 TOK(RPAREN));
    CHECK_TOKENS("a\xFF b", TOK(ERROR), TXT(IDENTIFIER, "b"));
}

static void test_clear_text(void)
{
    scheme_lexer *lx = scheme_lexer_new();
    scheme_lexer_feed(lx, (const uint8_t *)"abc def", 7);
    scheme_lexer_finish(lx);

    scheme_token first = scheme_lexer_next(lx);
    CHECK_EQ_INT(first.text_offset, 0);
    scheme_lexer_clear_text(lx);

    scheme_token second = scheme_lexer_next(lx);
    uint8_t text[3];
    CHECK_EQ_INT(second.text_offset, 0);
    CHECK_EQ_INT(second.text_len, 3);
    scheme_lexer_text(lx, &second, text);
    CHECK_EQ_BYTES(text, 3, "def");
    scheme_lexer_free(lx);
}

static void test_chunking(void)
{
    check_chunking(" ; comment\r\n#| a #| é |# b |#\t\xFF\n\r\xC3\xA9");
    check_chunking("#| unterminated é");
    check_chunking("(define (f x) `(a ,x ,@xs . b)) #(1 #u8(2 #0=(#0#))");
    check_chunking("\"a\\x41;b\\\r\n c\" |H\\x65;llo| #\\x3bb #\\space");
    check_chunking("#!fold-case ABC #!no-fold-case ABC #true -1.5e3 +i");
    check_chunking("1/2+3/4i #;(x) \"open\\q\" [ x' 1+ #\\ λ");
    check_chunking("\"unterminated é");
}

int main(void)
{
    test_empty();
    test_atmosphere();
    test_incomplete();
    test_pending_input();
    test_positions();
    test_split_crlf();
    test_bom();
    test_invalid_utf8();
    test_unterminated_comment();
    test_deep_nesting();
    test_punctuation();
    test_strings();
    test_vertical_line_identifiers();
    test_identifiers();
    test_numbers();
    test_booleans();
    test_characters();
    test_fold_case();
    test_labels();
    test_hash_errors();
    test_form_feed();
    test_error_recovery();
    test_clear_text();
    test_chunking();
    return CHECK_DONE();
}
