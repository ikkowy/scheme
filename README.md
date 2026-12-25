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

## Testing

```sh
ctest --test-dir build
```

For AddressSanitizer and UndefinedBehaviorSanitizer, configure with
`-DSCHEME_SANITIZE=ON`. For the libFuzzer targets in `fuzz/`, also use Clang
and `-DSCHEME_FUZZ=ON`.

## Formatting

The code follows the LLVM style of clang-format, as set in `.clang-format`:

```sh
clang-format -i src/*.c src/*.h tests/*.c tests/*.h fuzz/*.c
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
