/*
 * The module of hash tables as SRFI 125 and SRFI 69 describe them, and of
 * comparators as SRFI 128 does, for hosts that link it statically; its
 * shared object srfi-125.so serves the command line.
 */
#ifndef SCHEME_SRFI_125_H
#define SCHEME_SRFI_125_H

struct scheme_module;

/** The module, which provides (srfi 128), (srfi 125) and (srfi 69). */
const struct scheme_module *scheme_srfi_125(void);

#endif
