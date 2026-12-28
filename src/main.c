/*
 * The interpreter: runs a program file, or reads, evaluates and prints,
 * with the modules of shared objects added first.
 */

#include "lineedit.h"
#include "module.h"
#include "report.h"
#include "vm.h"

#include <dlfcn.h>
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

static bool console_read(void *state, uint8_t *buf, size_t cap, size_t *count) {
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

static void console_close(void *state) { free(((console *)state)->line); }

static const scheme_port_ops CONSOLE_OPS = {console_read, NULL, NULL,
                                            console_close};

/* Drops what is left of the current input line. */
static void skip_line(scheme_gc *gc, scheme_value in) {
  for (;;) {
    bool ready;
    scheme_value c;
    if (scheme_char_ready(gc, in, &ready) != SCHEME_OK || !ready ||
        scheme_read_char(gc, in, &c) != SCHEME_OK || !scheme_is_char(c) ||
        scheme_char_value(c) == '\n')
      return;
  }
}

/* How forms come in: typed at the console, or from a program file. */
typedef struct {
  scheme_gc *gc;
  scheme_vm *vm;
  scheme_value in;
  scheme_value out;
  scheme_value err;
  const char *file; /* NULL for the console */
} session;

/*
 * Reads and evaluates one form, printing its result at the console;
 * false at the end of input. *failed tells if the form went wrong.
 */
static bool step(const session *ss, scheme_status *status, bool *failed) {
  scheme_gc *gc = ss->gc;
  scheme_value err = ss->err;
  scheme_source_map *map = scheme_source_map_new(gc);
  if (map == NULL ||
      (ss->file != NULL && !scheme_source_map_set_name(map, ss->file))) {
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
    s = scheme__report_position(gc, err, read_error.position);
    if (s == SCHEME_OK)
      s = scheme__report_text(gc, err, scheme_read_error_message(&read_error));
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
      s = scheme__report_result(gc, ss->out, result);
    else if (s == SCHEME_ERROR_SYNTAX &&
             (s = scheme__report_syntax_error(gc, err, &syntax_error,
                                              ss->file)) == SCHEME_OK)
      s = scheme_newline(gc, err);
    else if (s == SCHEME_ERROR_UNCAUGHT &&
             (s = scheme__report_raised(gc, err, scheme_vm_raised(ss->vm),
                                        ss->file)) == SCHEME_OK &&
             (s = scheme__report_trace(gc, err, scheme_vm_trace(ss->vm),
                                       ss->file)) == SCHEME_OK)
      s = scheme_newline(gc, err);
  }
  SCHEME_GC_UNPROTECT(gc, form);
  scheme_source_map_free(map);
  *status = s;
  return more;
}

/* The current ports: input from the console or standard input. */
static scheme_status make_ports(scheme_gc *gc, console *con,
                                scheme_value ports[3]) {
  scheme_status s = con != NULL
                        ? scheme_make_port(gc, &CONSOLE_OPS, con,
                                           SCHEME_PORT_INPUT, &ports[0])
                        : scheme_make_file_port(gc, stdin, SCHEME_PORT_INPUT,
                                                false, &ports[0]);
  if (s == SCHEME_OK)
    s = scheme_make_file_port(gc, stdout, SCHEME_PORT_OUTPUT, false, &ports[1]);
  if (s == SCHEME_OK)
    s = scheme_make_file_port(gc, stderr, SCHEME_PORT_OUTPUT, false, &ports[2]);
  return s;
}

/*
 * Adds the modules of the shared objects at paths, which stay loaded until
 * the process ends.
 */
static bool add_modules(scheme__modules *m, char **paths, int count) {
  for (int k = 0; k < count; k++) {
    void *library = dlopen(paths[k], RTLD_NOW | RTLD_LOCAL);
    if (library == NULL) {
      fprintf(stderr, "cannot load module: %s\n", dlerror());
      return false;
    }
    /* POSIX lets the address of an object stand for that of a function. */
    union {
      void *object;
      scheme_module_entry_fn *fn;
    } entry = {dlsym(library, SCHEME_MODULE_ENTRY)};
    if (entry.object == NULL) {
      fprintf(stderr, "not a module: \"%s\"\n", paths[k]);
      return false;
    }
    char *message;
    scheme_status s = scheme__modules_add(m, entry.fn(), &message);
    if (s != SCHEME_OK) {
      fprintf(stderr, "%s\n", message != NULL ? message : "out of memory");
      free(message);
      return false;
    }
  }
  return true;
}

/*
 * Runs the program in file, or the REPL at the console if it is NULL, with
 * the modules at module_paths. The command line starts with the program's
 * name. The console must outlive the collector, which closes the ports.
 */
static int run(scheme_gc *gc, console *con, const char *file, int argc,
               char **argv, char **module_paths, int module_count) {
  scheme_value ports[4] = {scheme_false(), scheme_false(), scheme_false(),
                           scheme_false()};
  SCHEME_GC_PROTECT_ARRAY(gc, ports);
  scheme_vm *vm = NULL;
  scheme_status s = make_ports(gc, file == NULL ? con : NULL, ports);
  if (s == SCHEME_OK)
    s = scheme_vm_new(gc, ports[0], ports[1], ports[2], &vm);
  if (s == SCHEME_OK)
    s = scheme_vm_set_command_line(vm, argc, argv);
  scheme__modules *modules = NULL;
  if (s == SCHEME_OK && module_count > 0) {
    modules = scheme__modules_new(vm);
    if (modules == NULL)
      s = SCHEME_ERROR_OUT_OF_MEMORY;
  }
  if (s != SCHEME_OK) {
    fputs("cannot start the interpreter\n", stderr);
    scheme__modules_free(modules);
    scheme_vm_free(vm);
    SCHEME_GC_UNPROTECT(gc, ports);
    return EXIT_FAILURE;
  }
  bool ready = add_modules(modules, module_paths, module_count);
  if (ready && file != NULL &&
      scheme_open_file(gc, file, SCHEME_PORT_INPUT, &ports[3]) != SCHEME_OK) {
    fprintf(stderr, "cannot open file \"%s\"\n", file);
    ready = false;
  }
  if (!ready) {
    scheme__modules_free(modules);
    scheme_vm_free(vm);
    SCHEME_GC_UNPROTECT(gc, ports);
    return EXIT_FAILURE;
  }
  session ss = {gc,       vm,       file != NULL ? ports[3] : ports[0],
                ports[1], ports[2], file};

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
  if (file == NULL && s == SCHEME_OK &&
      scheme_newline(gc, ports[1]) == SCHEME_OK)
    scheme_flush_output_port(gc, ports[1]);
  scheme__modules_free(modules);
  scheme_vm_free(vm);
  SCHEME_GC_UNPROTECT(gc, ports);
  return result;
}

int main(int argc, char **argv) {
  setlocale(LC_CTYPE, "");

  scheme_gc *gc = scheme_gc_new();
  if (gc == NULL ||
      !scheme__gc_set_library_path(gc, getenv("SCHEME_LIBRARY_PATH"))) {
    scheme_gc_free(gc);
    fputs("out of memory\n", stderr);
    return EXIT_FAILURE;
  }
  /*
   * scheme file arg ... runs a program; scheme alone starts the REPL.
   * Each --module path before adds the module of a shared object.
   */
  int first = 1;
  while (first + 1 < argc && strcmp(argv[first], "--module") == 0)
    first += 2;
  char **modules = argv + 1;
  int module_count = (first - 1) / 2;
  for (int k = 0; k < module_count; k++)
    modules[k] = argv[2 + 2 * k];
  console con = {NULL, 0, 0, false};
  int result = argc > first ? run(gc, &con, argv[first], argc - first,
                                  argv + first, modules, module_count)
                            : run(gc, &con, NULL, argc > 0 ? 1 : 0, argv,
                                  modules, module_count);
  scheme_gc_free(gc);
  return result;
}
