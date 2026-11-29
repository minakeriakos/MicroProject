#include "sim_internal.h"

#include <stdio.h>

void sim_error(SimError *error, size_t line, const char *message)
{
    if (error) {
        error->source_line = line;
        snprintf(error->message, sizeof error->message, "%s", message);
    }
}

const char *isa_opcode_name(Opcode opcode)
{
    static const char *const names[OP_COUNT] = {
        "ADDI", "SUBI", "ADD.S", "SUB.S", "MUL.S", "DIV.S",
        "ADD.D", "SUB.D", "MUL.D", "DIV.D", "LW", "LD", "L.S", "L.D",
        "SW", "SD", "S.S", "S.D", "BEQ", "BNE", "BEQZ", "BNEZ"
    };
    return (unsigned)opcode < OP_COUNT ? names[opcode] : NULL;
}

bool isa_alu(const Instruction *instruction, Value lhs, Value rhs,
             Value *result, SimError *error)
{
    (void)rhs;
    if (lhs.kind != VALUE_INT ||
        (instruction->opcode != OP_ADDI && instruction->opcode != OP_SUBI)) {
        sim_error(error, instruction->source_line, "Starter ALU supports ADDI and SUBI.");
        return false;
    }
    uint64_t immediate = (uint64_t)instruction->immediate;
    uint64_t bits = lhs.as.integer_bits;
    if (instruction->opcode == OP_ADDI) {
        bits += immediate;
    } else {
        bits -= immediate;
    }
    *result = (Value){.kind = VALUE_INT, .as.integer_bits = bits};
    return true;
}

bool isa_branch_taken(const Instruction *instruction, Value lhs, Value rhs,
                      bool *taken, SimError *error)
{
    bool against_zero = instruction->opcode == OP_BEQZ || instruction->opcode == OP_BNEZ;
    if (lhs.kind != VALUE_INT || (!against_zero && rhs.kind != VALUE_INT)) {
        sim_error(error, instruction->source_line, "Branch comparison needs integer operands.");
        return false;
    }
    uint64_t other = against_zero ? 0 : rhs.as.integer_bits;
    switch (instruction->opcode) {
    case OP_BEQ:
    case OP_BEQZ:
        *taken = lhs.as.integer_bits == other;
        return true;
    case OP_BNE:
    case OP_BNEZ:
        *taken = lhs.as.integer_bits != other;
        return true;
    default:
        sim_error(error, instruction->source_line, "Unsupported branch opcode.");
        return false;
    }
}
