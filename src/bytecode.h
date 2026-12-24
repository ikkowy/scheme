/*
 * Instructions of the virtual machine, shared by the compiler.
 *
 * An instruction is one 32-bit word: the opcode in the low 8 bits and an
 * operand A in the high 24 bits. Some instructions take a second word B.
 * Slot n of a frame is the n-th parameter or local variable.
 */

#ifndef SCHEME_BYTECODE_H
#define SCHEME_BYTECODE_H

#include <stdint.h>

#define SCHEME__OPERAND_MAX 0xFFFFFFu

typedef enum {
    /* Push constant A. */
    SCHEME__OP_CONST,
    /* Push slot A. */
    SCHEME__OP_LOCAL,
    /* Push slot A, which must not be unassigned; B names it. */
    SCHEME__OP_LOCAL_CHECKED,
    /* Pop into slot A. */
    SCHEME__OP_SET_LOCAL,
    /* Push free variable A of the running closure. */
    SCHEME__OP_FREE,
    /* Put the value of slot A into a new box in its place. */
    SCHEME__OP_BOX_LOCAL,
    /* Put a new box holding no value yet into slot A. */
    SCHEME__OP_NEW_BOX,
    /* Replace the box on top by its value, which must be assigned; A names
     * the variable. */
    SCHEME__OP_UNBOX,
    /* Pop a value and a box, and store the value in the box. */
    SCHEME__OP_SET_BOX,
    /* Push the value of the global variable in cell A, which must be bound. */
    SCHEME__OP_GLOBAL,
    /* Pop into the global variable in cell A, which must be bound. */
    SCHEME__OP_SET_GLOBAL,
    /* Pop into the global variable in cell A, binding it. */
    SCHEME__OP_DEFINE_GLOBAL,
    SCHEME__OP_POP,
    /* Continue at instruction A. */
    SCHEME__OP_JUMP,
    /* Pop, and continue at instruction A if the value is false. */
    SCHEME__OP_JUMP_IF_FALSE,
    /* Pop B free variables and push a closure of code A over them. */
    SCHEME__OP_MAKE_CLOSURE,
    /* Push the record a call returns to, before the procedure. */
    SCHEME__OP_FRAME,
    /* Call the procedure below the A arguments on top. */
    SCHEME__OP_CALL,
    /* Like CALL, replacing the running frame. */
    SCHEME__OP_TAIL_CALL,
    /* Return the value on top to the caller. */
    SCHEME__OP_RETURN,
    /* Stop the machine with the value on top as result. */
    SCHEME__OP_HALT
} scheme__opcode;

static inline uint32_t scheme__instruction(scheme__opcode op,
                                           uint32_t operand)
{
    return operand << 8 | (uint32_t)op;
}

static inline scheme__opcode scheme__opcode_of(uint32_t word)
{
    return (scheme__opcode)(word & 0xFF);
}

static inline uint32_t scheme__operand_of(uint32_t word)
{
    return word >> 8;
}

#endif
