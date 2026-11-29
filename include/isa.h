#ifndef TOMASULO_ISA_H
#define TOMASULO_ISA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint64_t Cycle;
typedef uint64_t InstructionId;
typedef size_t Pc;                  /* Zero-based index into the parsed program. */

#define NO_INSTRUCTION_ID UINT64_C(0)
#define NO_PC SIZE_MAX

typedef enum {
    OP_ADDI, OP_SUBI,
    OP_ADD_S, OP_SUB_S, OP_MUL_S, OP_DIV_S,
    OP_ADD_D, OP_SUB_D, OP_MUL_D, OP_DIV_D,
    OP_LW, OP_LD, OP_L_S, OP_L_D,
    OP_SW, OP_SD, OP_S_S, OP_S_D,
    OP_BEQ, OP_BNE, OP_BEQZ, OP_BNEZ,
    OP_COUNT
} Opcode;

typedef enum { REG_NONE, REG_INT, REG_FP } RegisterBank;

typedef struct {
    RegisterBank bank;
    uint8_t index;
} RegisterRef;

typedef enum { VALUE_NONE, VALUE_INT, VALUE_FP } ValueKind;

typedef struct {
    ValueKind kind;
    union {
        uint64_t integer_bits;
        double fp;
    } as;
} Value;

/*
 * ALU: src[0]/src[1] are inputs, dst is the result. Immediate ALU ops use
 * only src[0]. Memory: src[0] is the base, src[1] is store data (stores
 * only), immediate is the byte offset. Branch: src[] holds compared
 * registers (one for *Z), dst is REG_NONE, target is the resolved label.
 * Unused registers are REG_NONE. Non-branches use NO_PC as the target.
 */
typedef struct {
    Opcode opcode;
    RegisterRef dst;
    RegisterRef src[2];
    int64_t immediate;
    Pc target;
    size_t source_line;             /* One-based line in the assembly source. */
} Instruction;

typedef struct {
    size_t source_line;             /* Zero when there is no source line. */
    char message[192];
} SimError;

typedef struct Program Program;

/* Returns an owned program or NULL with error details. */
Program *program_load_file(const char *path, SimError *error);
void program_destroy(Program *program);
size_t program_instruction_count(const Program *program);
/* Borrows an instruction until program_destroy. Returns NULL if out of range. */
const Instruction *program_instruction_at(const Program *program, Pc pc);

/* Static display name, or NULL for an invalid opcode. */
const char *isa_opcode_name(Opcode opcode);

/* False on an unsupported opcode, invalid operand kinds or execution error. */
bool isa_alu(const Instruction *instruction, Value lhs, Value rhs,
             Value *result, SimError *error);
bool isa_branch_taken(const Instruction *instruction, Value lhs, Value rhs,
                      bool *taken, SimError *error);

#endif
