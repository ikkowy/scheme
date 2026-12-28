/*
 * The module of JSON as SRFI 180 describes it, for hosts that link it
 * statically; its shared object srfi-180.so serves the command line.
 */
#ifndef SCHEME_SRFI_180_H
#define SCHEME_SRFI_180_H

struct scheme_module;

/** The module, which provides the library (srfi 180). */
const struct scheme_module *scheme_srfi_180(void);

#endif
