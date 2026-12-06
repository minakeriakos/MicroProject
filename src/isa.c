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
        [OP_ADDI] = "ADDI",   [OP_SUBI] = "SUBI",
        [OP_ADD_S] = "ADD.S", [OP_SUB_S] = "SUB.S", [OP_MUL_S] = "MUL.S", [OP_DIV_S] = "DIV.S",
        [OP_ADD_D] = "ADD.D", [OP_SUB_D] = "SUB.D", [OP_MUL_D] = "MUL.D", [OP_DIV_D] = "DIV.D",
        [OP_LW] = "LW",       [OP_LD] = "LD",       [OP_L_S] = "L.S",     [OP_L_D] = "L.D",
        [OP_SW] = "SW",       [OP_SD] = "SD",       [OP_S_S] = "S.S",     [OP_S_D] = "S.D",
        [OP_BEQ] = "BEQ",     [OP_BNE] = "BNE",     [OP_BEQZ] = "BEQZ",   [OP_BNEZ] = "BNEZ"
    };
    return (unsigned)opcode < OP_COUNT ? names[opcode] : NULL;
}

static bool is_single(Opcode op)
{
    return op == OP_ADD_S || op == OP_SUB_S || op == OP_MUL_S || op == OP_DIV_S;
}

static double fp_calculate(Opcode op, double a, double b)
{
    switch (op) {
    case OP_ADD_S: case OP_ADD_D: return a + b;
    case OP_SUB_S: case OP_SUB_D: return a - b;
    case OP_MUL_S: case OP_MUL_D: return a * b;
    default:                      return a / b;
    }
}

bool isa_alu(const Instruction *in, Value lhs, Value rhs, Value *result, SimError *error)
{
    if (!in || !result) {
        sim_error(error, in ? in->source_line : 0, "Instruction and result are required.");
        return false;
    }
    switch (in->opcode) {
    case OP_ADDI:
    case OP_SUBI: {
        if (lhs.kind != VALUE_INT) {
            sim_error(error, in->source_line, "Integer immediate operation needs an integer source.");
            return false;
        }
        uint64_t imm = (uint64_t)in->immediate;
        uint64_t bits = in->opcode == OP_ADDI ? lhs.as.integer_bits + imm
                                              : lhs.as.integer_bits - imm;
        *result = (Value){.kind = VALUE_INT, .as.integer_bits = bits};
        return true;
    }
    case OP_ADD_S: case OP_SUB_S: case OP_MUL_S: case OP_DIV_S:
    case OP_ADD_D: case OP_SUB_D: case OP_MUL_D: case OP_DIV_D: {
        if (lhs.kind != VALUE_FP || rhs.kind != VALUE_FP) {
            sim_error(error, in->source_line, "Floating-point operation needs two floating-point operands.");
            return false;
        }
        bool single = is_single(in->opcode);
        double a = single ? (double)(float)lhs.as.fp : lhs.as.fp;
        double b = single ? (double)(float)rhs.as.fp : rhs.as.fp;
        if ((in->opcode == OP_DIV_S || in->opcode == OP_DIV_D) && b == 0.0) {
            sim_error(error, in->source_line, "Floating-point division by zero.");
            return false;
        }
        double value = fp_calculate(in->opcode, a, b);
        *result = (Value){.kind = VALUE_FP, .as.fp = single ? (double)(float)value : value};
        return true;
    }
    default:
        sim_error(error, in->source_line, "Unsupported ALU opcode.");
        return false;
    }
}

bool isa_branch_taken(const Instruction *in, Value lhs, Value rhs, bool *taken, SimError *error)
{
    if (!in || !taken) {
        sim_error(error, in ? in->source_line : 0, "Instruction and branch result are required.");
        return false;
    }
    bool against_zero;
    switch (in->opcode) {
    case OP_BEQ:
    case OP_BNE:
        against_zero = false;
        break;
    case OP_BEQZ:
    case OP_BNEZ:
        against_zero = true;
        break;
    default:
        sim_error(error, in->source_line, "Unsupported branch opcode.");
        return false;
    }
    if (lhs.kind != VALUE_INT || (!against_zero && rhs.kind != VALUE_INT)) {
        sim_error(error, in->source_line, "Branch comparison needs integer operands.");
        return false;
    }
    bool equal = lhs.as.integer_bits == (against_zero ? 0 : rhs.as.integer_bits);
    *taken = (in->opcode == OP_BEQ || in->opcode == OP_BEQZ) ? equal : !equal;
    return true;
}
