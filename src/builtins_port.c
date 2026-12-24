/* Input and output. */

#include "builtins.h"

#include "bytevector.h"
#include "printer.h"
#include "reader.h"
#include "str.h"

#include <stdio.h>
#include <stdlib.h>

#define PRIMITIVE(name)                                                    \
    static scheme_status name(scheme_vm *vm, scheme_value *args,           \
                              size_t argc, scheme_value *result)

/* Blames the port at index for a failure that concerns it. */
static scheme_status port_status(scheme_vm *vm, scheme_status s,
                                 size_t index)
{
    if (s == SCHEME_ERROR_WRONG_TYPE || s == SCHEME_ERROR_CLOSED_PORT)
        return scheme__vm_bad_argument(vm, index, s);
    return s;
}

#define PREDICATE(name, test)                                              \
    PRIMITIVE(name)                                                        \
    {                                                                      \
        *result = scheme_make_boolean(test(args[0]));                      \
        return SCHEME_OK;                                                  \
    }

PREDICATE(p_port_p, scheme_is_port)
PREDICATE(p_input_port_p, scheme_is_input_port)
PREDICATE(p_output_port_p, scheme_is_output_port)
PREDICATE(p_textual_port_p, scheme_is_textual_port)
PREDICATE(p_binary_port_p, scheme_is_binary_port)
PREDICATE(p_eof_object_p, scheme_is_eof)

PRIMITIVE(p_input_port_open_p)
{
    scheme_status s = scheme__expect(vm, scheme_is_input_port(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_boolean(scheme_is_input_port_open(args[0]));
    return s;
}

PRIMITIVE(p_output_port_open_p)
{
    scheme_status s = scheme__expect(vm, scheme_is_output_port(args[0]), 0);
    if (s == SCHEME_OK)
        *result = scheme_make_boolean(scheme_is_output_port_open(args[0]));
    return s;
}

PRIMITIVE(p_eof_object)
{
    *result = scheme_eof();
    return SCHEME_OK;
}

PRIMITIVE(p_close_port)
{
    scheme_status s = scheme__expect(vm, scheme_is_port(args[0]), 0);
    return s != SCHEME_OK ? s
                          : scheme_close_port(scheme__vm_gc(vm), args[0]);
}

PRIMITIVE(p_close_input_port)
{
    scheme_status s = scheme__expect(vm, scheme_is_input_port(args[0]), 0);
    return s != SCHEME_OK ? s
                          : scheme_close_port(scheme__vm_gc(vm), args[0]);
}

PRIMITIVE(p_close_output_port)
{
    scheme_status s = scheme__expect(vm, scheme_is_output_port(args[0]), 0);
    return s != SCHEME_OK ? s
                          : scheme_close_port(scheme__vm_gc(vm), args[0]);
}

PRIMITIVE(p_open_input_string)
{
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    return s != SCHEME_OK ? s
                          : scheme_open_input_string(scheme__vm_gc(vm),
                                                     args[0], result);
}

PRIMITIVE(p_open_output_string)
{
    return scheme_open_output_string(scheme__vm_gc(vm), result);
}

PRIMITIVE(p_get_output_string)
{
    return port_status(
        vm, scheme_get_output_string(scheme__vm_gc(vm), args[0], result), 0);
}

PRIMITIVE(p_open_input_bytevector)
{
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    return s != SCHEME_OK ? s
                          : scheme_open_input_bytevector(scheme__vm_gc(vm),
                                                         args[0], result);
}

PRIMITIVE(p_open_output_bytevector)
{
    return scheme_open_output_bytevector(scheme__vm_gc(vm), result);
}

PRIMITIVE(p_get_output_bytevector)
{
    return port_status(vm,
                       scheme_get_output_bytevector(scheme__vm_gc(vm),
                                                    args[0], result),
                       0);
}

typedef scheme_status read_fn(scheme_gc *, scheme_value, scheme_value *);

/* Reads with fn from the optional port at index. */
static scheme_status read_with(scheme_vm *vm, scheme_value *args,
                               size_t argc, size_t index, read_fn *fn,
                               scheme_value *result)
{
    scheme_value port =
        scheme__port_argument(vm, args, argc, index, SCHEME__VM_INPUT);
    return port_status(vm, fn(scheme__vm_gc(vm), port, result), index);
}

PRIMITIVE(p_read_char)
{
    return read_with(vm, args, argc, 0, scheme_read_char, result);
}

PRIMITIVE(p_peek_char)
{
    return read_with(vm, args, argc, 0, scheme_peek_char, result);
}

PRIMITIVE(p_read_line)
{
    return read_with(vm, args, argc, 0, scheme_read_line, result);
}

PRIMITIVE(p_read_u8)
{
    return read_with(vm, args, argc, 0, scheme_read_u8, result);
}

PRIMITIVE(p_peek_u8)
{
    return read_with(vm, args, argc, 0, scheme_peek_u8, result);
}

typedef scheme_status ready_fn(scheme_gc *, scheme_value, bool *);

static scheme_status ready_with(scheme_vm *vm, scheme_value *args,
                                size_t argc, ready_fn *fn,
                                scheme_value *result)
{
    scheme_value port =
        scheme__port_argument(vm, args, argc, 0, SCHEME__VM_INPUT);
    bool ready = false;
    scheme_status s = port_status(vm, fn(scheme__vm_gc(vm), port, &ready),
                                  0);
    *result = scheme_make_boolean(ready);
    return s;
}

PRIMITIVE(p_char_ready_p)
{
    return ready_with(vm, args, argc, scheme_char_ready, result);
}

PRIMITIVE(p_u8_ready_p)
{
    return ready_with(vm, args, argc, scheme_u8_ready, result);
}

PRIMITIVE(p_read_string)
{
    size_t k;
    scheme_status s = scheme__index(vm, args, 0, SIZE_MAX, &k);
    if (s != SCHEME_OK)
        return s;
    scheme_value port =
        scheme__port_argument(vm, args, argc, 1, SCHEME__VM_INPUT);
    return port_status(
        vm, scheme_read_string(scheme__vm_gc(vm), port, k, result), 1);
}

PRIMITIVE(p_read_bytevector)
{
    size_t k;
    scheme_status s = scheme__index(vm, args, 0, SIZE_MAX, &k);
    if (s != SCHEME_OK)
        return s;
    scheme_value port =
        scheme__port_argument(vm, args, argc, 1, SCHEME__VM_INPUT);
    return port_status(
        vm, scheme_read_bytevector(scheme__vm_gc(vm), port, k, result), 1);
}

PRIMITIVE(p_read_bytevector_x)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__mutable(vm, args[0], 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 2,
                          scheme_bytevector_length(args[0]), &start, &end);
    if (s != SCHEME_OK)
        return s;
    scheme_value port =
        scheme__port_argument(vm, args, argc, 1, SCHEME__VM_INPUT);
    return port_status(vm,
                       scheme_read_bytevector_into(scheme__vm_gc(vm), port,
                                                   args[0], start, end,
                                                   result),
                       1);
}

PRIMITIVE(p_read)
{
    scheme_value port =
        scheme__port_argument(vm, args, argc, 0, SCHEME__VM_INPUT);
    scheme_read_error error;
    scheme_status s = scheme_read(scheme__vm_gc(vm), port, NULL, result,
                                  &error);
    if (s == SCHEME_ERROR_READ)
        return scheme__vm_fail(vm, s, "%u:%u: %s",
                               (unsigned)error.position.line,
                               (unsigned)error.position.column,
                               scheme_read_error_message(&error));
    return port_status(vm, s, 0);
}

PRIMITIVE(p_write_char)
{
    scheme_status s = scheme__expect(vm, scheme_is_char(args[0]), 0);
    if (s != SCHEME_OK)
        return s;
    scheme_value port =
        scheme__port_argument(vm, args, argc, 1, SCHEME__VM_OUTPUT);
    return port_status(vm,
                       scheme_write_char(scheme__vm_gc(vm), port,
                                         scheme_char_value(args[0])),
                       1);
}

PRIMITIVE(p_write_string)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 2, scheme_string_length(args[0]),
                          &start, &end);
    if (s != SCHEME_OK)
        return s;
    scheme_value port =
        scheme__port_argument(vm, args, argc, 1, SCHEME__VM_OUTPUT);
    return port_status(vm,
                       scheme_write_string(scheme__vm_gc(vm), port, args[0],
                                           start, end),
                       1);
}

PRIMITIVE(p_write_u8)
{
    size_t b;
    scheme_status s = scheme__index(vm, args, 0, 255, &b);
    if (s != SCHEME_OK)
        return s;
    scheme_value port =
        scheme__port_argument(vm, args, argc, 1, SCHEME__VM_OUTPUT);
    return port_status(
        vm, scheme_write_u8(scheme__vm_gc(vm), port, (uint8_t)b), 1);
}

PRIMITIVE(p_write_bytevector)
{
    size_t start, end;
    scheme_status s = scheme__expect(vm, scheme_is_bytevector(args[0]), 0);
    if (s == SCHEME_OK)
        s = scheme__range(vm, args, argc, 2,
                          scheme_bytevector_length(args[0]), &start, &end);
    if (s != SCHEME_OK)
        return s;
    scheme_value port =
        scheme__port_argument(vm, args, argc, 1, SCHEME__VM_OUTPUT);
    return port_status(vm,
                       scheme_write_bytevector(scheme__vm_gc(vm), port,
                                               args[0], start, end),
                       1);
}

PRIMITIVE(p_newline)
{
    scheme_value port =
        scheme__port_argument(vm, args, argc, 0, SCHEME__VM_OUTPUT);
    return port_status(vm, scheme_newline(scheme__vm_gc(vm), port), 0);
}

PRIMITIVE(p_flush_output_port)
{
    scheme_value port =
        scheme__port_argument(vm, args, argc, 0, SCHEME__VM_OUTPUT);
    return port_status(vm, scheme_flush_output_port(scheme__vm_gc(vm), port),
                       0);
}

static scheme_status write_with(scheme_vm *vm, scheme_value *args,
                                size_t argc, scheme_write_style style)
{
    scheme_value port =
        scheme__port_argument(vm, args, argc, 1, SCHEME__VM_OUTPUT);
    return port_status(
        vm, scheme_write(scheme__vm_gc(vm), args[0], port, style), 1);
}

PRIMITIVE(p_write)
{
    return write_with(vm, args, argc, SCHEME_WRITE);
}

PRIMITIVE(p_write_shared)
{
    return write_with(vm, args, argc, SCHEME_WRITE_SHARED);
}

PRIMITIVE(p_write_simple)
{
    return write_with(vm, args, argc, SCHEME_WRITE_SIMPLE);
}

PRIMITIVE(p_display)
{
    return write_with(vm, args, argc, SCHEME_DISPLAY);
}

PRIMITIVE(p_current_input_port)
{
    *result = scheme__vm_get(vm, SCHEME__VM_INPUT);
    return SCHEME_OK;
}

PRIMITIVE(p_current_output_port)
{
    *result = scheme__vm_get(vm, SCHEME__VM_OUTPUT);
    return SCHEME_OK;
}

PRIMITIVE(p_current_error_port)
{
    *result = scheme__vm_get(vm, SCHEME__VM_ERROR);
    return SCHEME_OK;
}

static scheme_status set_port(scheme_vm *vm, scheme_value port,
                              scheme__vm_register r)
{
    bool ok = r == SCHEME__VM_INPUT ? scheme_is_input_port(port)
                                    : scheme_is_output_port(port);
    scheme_status s = scheme__expect(vm, ok, 0);
    if (s == SCHEME_OK)
        scheme__vm_set(vm, r, port);
    return s;
}

PRIMITIVE(p_set_current_input_port)
{
    return set_port(vm, args[0], SCHEME__VM_INPUT);
}

PRIMITIVE(p_set_current_output_port)
{
    return set_port(vm, args[0], SCHEME__VM_OUTPUT);
}

PRIMITIVE(p_set_current_error_port)
{
    return set_port(vm, args[0], SCHEME__VM_ERROR);
}

/* The file name at args[0] as a C string; *out is malloc'd. */
static scheme_status path_of(scheme_vm *vm, scheme_value *args, char **out)
{
    scheme_status s = scheme__expect(vm, scheme_is_string(args[0]), 0);
    if (s != SCHEME_OK)
        return s;
    size_t len = scheme_string_utf8_length(args[0]);
    char *path = malloc(len + 1);
    if (path == NULL)
        return SCHEME_ERROR_OUT_OF_MEMORY;
    scheme_string_to_utf8(args[0], (uint8_t *)path);
    path[len] = '\0';
    for (size_t k = 0; k < len; k++) {
        if (path[k] == '\0') {
            free(path);
            return scheme__vm_bad_argument(vm, 0, SCHEME_ERROR_OUT_OF_RANGE);
        }
    }
    *out = path;
    return SCHEME_OK;
}

static scheme_status open_file(scheme_vm *vm, scheme_value *args,
                               unsigned flags, scheme_value *result)
{
    char *path = NULL;
    scheme_status s = path_of(vm, args, &path);
    if (s != SCHEME_OK)
        return s;
    s = scheme_open_file(scheme__vm_gc(vm), path, flags, result);
    free(path);
    return s;
}

PRIMITIVE(p_open_input_file)
{
    return open_file(vm, args, SCHEME_PORT_INPUT, result);
}

PRIMITIVE(p_open_binary_input_file)
{
    return open_file(vm, args, SCHEME_PORT_INPUT | SCHEME_PORT_BINARY,
                     result);
}

PRIMITIVE(p_open_output_file)
{
    return open_file(vm, args, SCHEME_PORT_OUTPUT, result);
}

PRIMITIVE(p_open_binary_output_file)
{
    return open_file(vm, args, SCHEME_PORT_OUTPUT | SCHEME_PORT_BINARY,
                     result);
}

PRIMITIVE(p_file_exists_p)
{
    char *path = NULL;
    scheme_status s = path_of(vm, args, &path);
    if (s != SCHEME_OK)
        return s;
    FILE *file = fopen(path, "rb");
    free(path);
    *result = scheme_make_boolean(file != NULL);
    if (file != NULL)
        fclose(file);
    return SCHEME_OK;
}

PRIMITIVE(p_delete_file)
{
    char *path = NULL;
    scheme_status s = path_of(vm, args, &path);
    if (s != SCHEME_OK)
        return s;
    if (remove(path) != 0)
        s = scheme__vm_fail(vm, SCHEME_ERROR_FILE, "cannot delete file");
    free(path);
    return s;
}

#define ANY SCHEME_ANY_ARGS

const scheme__builtin scheme__port_builtins[] = {
    { "port?", p_port_p, 1, 1 },
    { "input-port?", p_input_port_p, 1, 1 },
    { "output-port?", p_output_port_p, 1, 1 },
    { "textual-port?", p_textual_port_p, 1, 1 },
    { "binary-port?", p_binary_port_p, 1, 1 },
    { "input-port-open?", p_input_port_open_p, 1, 1 },
    { "output-port-open?", p_output_port_open_p, 1, 1 },
    { "eof-object", p_eof_object, 0, 0 },
    { "eof-object?", p_eof_object_p, 1, 1 },
    { "close-port", p_close_port, 1, 1 },
    { "close-input-port", p_close_input_port, 1, 1 },
    { "close-output-port", p_close_output_port, 1, 1 },
    { "open-input-string", p_open_input_string, 1, 1 },
    { "open-output-string", p_open_output_string, 0, 0 },
    { "get-output-string", p_get_output_string, 1, 1 },
    { "open-input-bytevector", p_open_input_bytevector, 1, 1 },
    { "open-output-bytevector", p_open_output_bytevector, 0, 0 },
    { "get-output-bytevector", p_get_output_bytevector, 1, 1 },
    { "read-char", p_read_char, 0, 1 },
    { "peek-char", p_peek_char, 0, 1 },
    { "read-line", p_read_line, 0, 1 },
    { "char-ready?", p_char_ready_p, 0, 1 },
    { "read-string", p_read_string, 1, 2 },
    { "read-u8", p_read_u8, 0, 1 },
    { "peek-u8", p_peek_u8, 0, 1 },
    { "u8-ready?", p_u8_ready_p, 0, 1 },
    { "read-bytevector", p_read_bytevector, 1, 2 },
    { "read-bytevector!", p_read_bytevector_x, 1, 4 },
    { "read", p_read, 0, 1 },
    { "write-char", p_write_char, 1, 2 },
    { "write-string", p_write_string, 1, 4 },
    { "write-u8", p_write_u8, 1, 2 },
    { "write-bytevector", p_write_bytevector, 1, 4 },
    { "newline", p_newline, 0, 1 },
    { "flush-output-port", p_flush_output_port, 0, 1 },
    { "write", p_write, 1, 2 },
    { "write-shared", p_write_shared, 1, 2 },
    { "write-simple", p_write_simple, 1, 2 },
    { "display", p_display, 1, 2 },
    { "%current-input-port", p_current_input_port, 0, 0 },
    { "%current-output-port", p_current_output_port, 0, 0 },
    { "%current-error-port", p_current_error_port, 0, 0 },
    { "%set-current-input-port!", p_set_current_input_port, 1, 1 },
    { "%set-current-output-port!", p_set_current_output_port, 1, 1 },
    { "%set-current-error-port!", p_set_current_error_port, 1, 1 },
    { "open-input-file", p_open_input_file, 1, 1 },
    { "open-binary-input-file", p_open_binary_input_file, 1, 1 },
    { "open-output-file", p_open_output_file, 1, 1 },
    { "open-binary-output-file", p_open_binary_output_file, 1, 1 },
    { "file-exists?", p_file_exists_p, 1, 1 },
    { "delete-file", p_delete_file, 1, 1 },
};

const size_t scheme__port_builtin_count =
    sizeof(scheme__port_builtins) / sizeof(*scheme__port_builtins);
