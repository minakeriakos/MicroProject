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

static bool is_fp_opcode(Opcode opcode)
{
    return opcode >= OP_ADD_S && opcode <= OP_DIV_D;
}

static bool is_single_opcode(Opcode opcode)
{
    return opcode >= OP_ADD_S && opcode <= OP_DIV_S;
}

static bool calculate_fp(Opcode opcode, double lhs, double rhs, double *result,
                         SimError *error, size_t source_line)
{
    if (is_single_opcode(opcode)) {
        float left = (float)lhs;
        float right = (float)rhs;
        float value;
        switch (opcode) {
        case OP_ADD_S: value = left + right; break;
        case OP_SUB_S: value = left - right; break;
        case OP_MUL_S: value = left * right; break;
        case OP_DIV_S:
            if (right == 0.0f) {
                sim_error(error, source_line, "Floating-point division by zero.");
                return false;
            }
            value = left / right;
            break;
        default:
            sim_error(error, source_line, "Unsupported single-precision operation.");
            return false;
        }
        *result = (double)value;
        return true;
    }

    switch (opcode) {
    case OP_ADD_D: *result = lhs + rhs; return true;
    case OP_SUB_D: *result = lhs - rhs; return true;
    case OP_MUL_D: *result = lhs * rhs; return true;
    case OP_DIV_D:
        if (rhs == 0.0) {
            sim_error(error, source_line, "Floating-point division by zero.");
            return false;
        }
        *result = lhs / rhs;
        return true;
    default:
        sim_error(error, source_line, "Unsupported double-precision operation.");
        return false;
    }
}

bool isa_alu(const Instruction *instruction, Value lhs, Value rhs,
             Value *result, SimError *error)
{
    if (!instruction || !result) {
        sim_error(error, instruction ? instruction->source_line : 0,
                  "Instruction and result are required.");
        return false;
    }

    if (instruction->opcode == OP_ADDI || instruction->opcode == OP_SUBI) {
        if (lhs.kind != VALUE_INT) {
            sim_error(error, instruction->source_line,
                      "Integer immediate operation needs an integer source.");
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

    if (is_fp_opcode(instruction->opcode)) {
        if (lhs.kind != VALUE_FP || rhs.kind != VALUE_FP) {
            sim_error(error, instruction->source_line,
                      "Floating-point operation needs two floating-point operands.");
            return false;
        }
        double value;
        if (!calculate_fp(instruction->opcode, lhs.as.fp, rhs.as.fp,
                          &value, error, instruction->source_line)) {
            return false;
        }
        *result = (Value){.kind = VALUE_FP, .as.fp = value};
        return true;
    }

    sim_error(error, instruction->source_line, "Unsupported ALU opcode.");
    return false;
}

bool isa_branch_taken(const Instruction *instruction, Value lhs, Value rhs,
                      bool *taken, SimError *error)
{
    if (!instruction || !taken) {
        sim_error(error, instruction ? instruction->source_line : 0,
                  "Instruction and branch result are required.");
        return false;
    }

    bool against_zero;
    switch (instruction->opcode) {
    case OP_BEQ:
    case OP_BNE:
        against_zero = false;
        break;
    case OP_BEQZ:
    case OP_BNEZ:
        against_zero = true;
        break;
    default:
        sim_error(error, instruction->source_line, "Unsupported branch opcode.");
        return false;
    }

    if (lhs.kind != VALUE_INT || (!against_zero && rhs.kind != VALUE_INT)) {
        sim_error(error, instruction->source_line,
                  "Branch comparison needs integer operands.");
        return false;
    }

    uint64_t other = against_zero ? 0 : rhs.as.integer_bits;
    bool equal = lhs.as.integer_bits == other;
    *taken = instruction->opcode == OP_BEQ || instruction->opcode == OP_BEQZ
        ? equal : !equal;
    return true;
}
