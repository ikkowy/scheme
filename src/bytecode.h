/*
 * Instructions of the virtual machine, shared by the compiler.
 *
 * An instruction is one 32-bit word: the opcode in the low 8 bits and an
 * operand A in the high 24 bits. Some instructions take a second word B.
 * Slot n of a frame is the n-th parameter or local variable.
 */

#ifndef SCHEME_BYTECODE_H
#define SCHEME_BYTECODE_H

#include <stdbool.h>
#include <stddef.h>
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
  /* Make slot A hold no value. */
  SCHEME__OP_CLEAR_LOCAL,
  /* Push free variable A of the running closure. */
  SCHEME__OP_FREE,
  /* Push the running closure. */
  SCHEME__OP_SELF,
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
  /* Enter a loop, which takes fuel like a call. */
  SCHEME__OP_ITERATE,
  /* Continue at instruction A, the next iteration of a loop: ITERATE and
   * JUMP in one. */
  SCHEME__OP_LOOP,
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
  SCHEME__OP_HALT,
  /*
   * Standard procedures done inline. A is the cell of the global variable
   * called, and B the procedure it held at compilation. While it still
   * holds it, the instruction pops the arguments and pushes the result;
   * otherwise, and for arguments it leaves to the procedure, it calls the
   * variable like FRAME and CALL, which takes 4 slots more. They come
   * last.
   */
  SCHEME__OP_ADD,
  SCHEME__OP_SUBTRACT,
  SCHEME__OP_MULTIPLY,
  SCHEME__OP_NUMBER_EQ,
  SCHEME__OP_LESS,
  SCHEME__OP_GREATER,
  SCHEME__OP_LESS_EQ,
  SCHEME__OP_GREATER_EQ,
  SCHEME__OP_ZERO_P,
  SCHEME__OP_CAR,
  SCHEME__OP_CDR,
  SCHEME__OP_CONS,
  SCHEME__OP_NULL_P,
  SCHEME__OP_PAIR_P,
  SCHEME__OP_NOT,
  SCHEME__OP_EQ_P,
  SCHEME__OP_VECTOR_REF,
  SCHEME__OP_VECTOR_SET,
  SCHEME__OP_DIVIDE,
  SCHEME__OP_CAAR,
  SCHEME__OP_CADR,
  SCHEME__OP_CDAR,
  SCHEME__OP_CDDR,
  SCHEME__OP_SET_CAR,
  SCHEME__OP_SET_CDR,
  SCHEME__OP_EQV_P,
  SCHEME__OP_SYMBOL_P,
  SCHEME__OP_STRING_P,
  SCHEME__OP_VECTOR_P,
  SCHEME__OP_CHAR_P,
  SCHEME__OP_NUMBER_P,
  SCHEME__OP_PROCEDURE_P,
  SCHEME__OP_VECTOR_LENGTH,
  SCHEME__OP_STRING_LENGTH,
  SCHEME__OP_STRING_REF,
  SCHEME__OP_CHAR_EQ,
  /*
   * Like ADD to GREATER_EQ in this order, for a second argument that is
   * the constant in a third word C.
   */
  SCHEME__OP_ADD_K,
  SCHEME__OP_SUBTRACT_K,
  SCHEME__OP_MULTIPLY_K,
  SCHEME__OP_NUMBER_EQ_K,
  SCHEME__OP_LESS_K,
  SCHEME__OP_GREATER_K,
  SCHEME__OP_LESS_EQ_K,
  SCHEME__OP_GREATER_EQ_K
} scheme__opcode;

/** Slots more than its arguments that an inline call needs at most. */
#define SCHEME__INLINE_EXTRA 4

/** Whether an inline instruction has a variant with a constant operand. */
static inline bool scheme__has_constant_variant(scheme__opcode op) {
  return op >= SCHEME__OP_ADD && op <= SCHEME__OP_GREATER_EQ;
}

/** The argument count of an inline call. */
static inline size_t scheme__inline_argc(scheme__opcode op) {
  switch (op) {
  case SCHEME__OP_ZERO_P:
  case SCHEME__OP_CAR:
  case SCHEME__OP_CDR:
  case SCHEME__OP_NULL_P:
  case SCHEME__OP_PAIR_P:
  case SCHEME__OP_NOT:
  case SCHEME__OP_CAAR:
  case SCHEME__OP_CADR:
  case SCHEME__OP_CDAR:
  case SCHEME__OP_CDDR:
  case SCHEME__OP_SYMBOL_P:
  case SCHEME__OP_STRING_P:
  case SCHEME__OP_VECTOR_P:
  case SCHEME__OP_CHAR_P:
  case SCHEME__OP_NUMBER_P:
  case SCHEME__OP_PROCEDURE_P:
  case SCHEME__OP_VECTOR_LENGTH:
  case SCHEME__OP_STRING_LENGTH:
    return 1;
  case SCHEME__OP_VECTOR_SET:
    return 3;
  default:
    return 2;
  }
}

static inline uint32_t scheme__instruction(scheme__opcode op,
                                           uint32_t operand) {
  return operand << 8 | (uint32_t)op;
}

static inline scheme__opcode scheme__opcode_of(uint32_t word) {
  return (scheme__opcode)(word & 0xFF);
}

static inline uint32_t scheme__operand_of(uint32_t word) { return word >> 8; }

#endif
