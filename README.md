# Scheme

An interpreter for R7RS-small Scheme, written in C17, that compiles programs to
bytecode for a stack-based virtual machine.

## Building

Requires CMake 3.20 or newer, a C17 compiler and the libraries listed below.

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/scheme program.scm    # run a program; without a file, start a REPL
```

## Embedding

`include/scheme.h` runs programs in isolated instances from C, linked against
the `scheme_core` library. A configuration of zeros grants no access to files,
the process or the clocks; the host may grant these, define procedures in C,
and limit memory, steps, time, stack, number size and output:

```c
scheme_config config = {.memory_limit = 64 << 20, .time_limit = 1.0,
                        .number_bits = 65536};
scheme_instance *instance = scheme_instance_new(&config);
char *text;
if (scheme_instance_eval(instance, "(+ 1 2)", 7, &text) == SCHEME_RESULT_OK)
  fputs(text, stdout);    /* prints 3 */
free(text);
scheme_instance_free(instance);
```

For untrusted programs, a process of its own with restricted system calls,
such as seccomp, adds a second line of defense.

## Modules

`include/scheme_module.h` describes modules: libraries written in C that
link against nothing of the interpreter and reach it only through a table of
functions, holding Scheme values through handles. A host adds a module with
`scheme_instance_add_module`, after which programs may import its libraries;
the interpreter adds the modules of shared objects given before the program:

```sh
./build/scheme --module ./build/scheme_sample.so program.scm
```

What a module allocates counts toward the limits of its instance, and it
calls Scheme procedures without nesting in C. `tests/module_sample.c` is an
example.

Modules are named after what they hold. The libraries in them keep the
names of their SRFIs, which portable programs import, and are also found
under names that say what they are.

`lib/json/` holds JSON as SRFI 180 describes it, the library `(srfi 180)`,
also named `(json)`: the static library `scheme_json` for hosts, whose
module `scheme_json()` returns, and `json.so` for the interpreter. It reads
JSON without recursion, within the instance's limits on memory and steps
and its own limits on nesting and characters. Numbers with a fraction or
exponent read as inexact, others as exact; a number may have up to 4096
characters.

`lib/hash-tables/` holds hash tables as SRFI 125 and SRFI 69 describe them
and comparators as SRFI 128 does, the libraries `(srfi 125)`, `(srfi 69)`
and `(srfi 128)`, and `(hash-tables)`, which holds both SRFI 125 and
SRFI 128: the static library `scheme_hash_tables`, whose module
`scheme_hash_tables()` returns, and `hash-tables.so`. Tables of `eq?` and
`eqv?` hash by identity and find keys again that the collector moved. Weak
tables are ordinary ones; `hash-table` and `hash-table-copy` without a true
second argument make immutable tables. SRFI 69 calls hash functions with
one argument, as SRFI 125 does.

## Testing

```sh
ctest --test-dir build
```

For AddressSanitizer and UndefinedBehaviorSanitizer, configure with
`-DSCHEME_SANITIZE=ON`. For the libFuzzer targets in `fuzz/`, also use Clang
and `-DSCHEME_FUZZ=ON`.

`ci/fuzz.sh` fuzzes one target for a given time and keeps its corpus;
`ci/fuzz.Jenkinsfile` runs it for all targets, started by hand.

## Formatting

The code follows the LLVM style of clang-format, as set in `.clang-format`:

```sh
clang-format -i include/*.h src/*.c src/*.h tests/*.c tests/*.h fuzz/*.c \
  lib/*/*.c lib/*/*.h
```

## Libraries

- [libunistring](https://www.gnu.org/software/libunistring/): Unicode
  character properties, case mapping and UTF-8 handling
- [libtommath](https://www.libtom.net/LibTomMath/): arbitrary-precision
  integers for exact numbers
- [libedit](https://thrysoee.dk/editline/): line editing and history in the
  REPL
- the C math library (`libm`)

On Fedora: `sudo dnf install libunistring-devel libtommath-devel libedit-devel`
