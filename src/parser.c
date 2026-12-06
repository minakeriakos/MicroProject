#define _CRT_SECURE_NO_WARNINGS
#include "sim_internal.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MSG_SIZE 96
#define MAX_FILE_BYTES (1L << 20) /* team choice, not a project rule: far more than any test program */
#define SEPARATORS " \t\r\v\f,()"

struct Program {
    Instruction *instructions;
    size_t count;
};

typedef struct {
    const char *name;
    Pc pc;
} Label;

typedef enum { F_ADDI, F_FP3, F_LOAD_INT, F_LOAD_FP, F_STORE_INT, F_STORE_FP,
               F_BRANCH2, F_BRANCH1 } Format;

static const struct { const char *name; Opcode op; Format fmt; } OPS[] = {
    {"ADDI", OP_ADDI, F_ADDI},   {"SUBI", OP_SUBI, F_ADDI},
    {"ADD.S", OP_ADD_S, F_FP3},  {"SUB.S", OP_SUB_S, F_FP3},
    {"MUL.S", OP_MUL_S, F_FP3},  {"DIV.S", OP_DIV_S, F_FP3},
    {"ADD.D", OP_ADD_D, F_FP3},  {"SUB.D", OP_SUB_D, F_FP3},
    {"MUL.D", OP_MUL_D, F_FP3},  {"DIV.D", OP_DIV_D, F_FP3},
    {"LW", OP_LW, F_LOAD_INT},   {"LD", OP_LD, F_LOAD_INT},
    {"L.S", OP_L_S, F_LOAD_FP},  {"L.D", OP_L_D, F_LOAD_FP},
    {"SW", OP_SW, F_STORE_INT},  {"SD", OP_SD, F_STORE_INT},
    {"S.S", OP_S_S, F_STORE_FP}, {"S.D", OP_S_D, F_STORE_FP},
    {"BEQ", OP_BEQ, F_BRANCH2},  {"BNE", OP_BNE, F_BRANCH2},
    {"BEQZ", OP_BEQZ, F_BRANCH1},{"BNEZ", OP_BNEZ, F_BRANCH1},
};

static bool parse_reg(const char *s, RegisterBank bank, RegisterRef *out)
{
    if (toupper((unsigned char)s[0]) != (bank == REG_INT ? 'R' : 'F') ||
        !isdigit((unsigned char)s[1])) {
        return false;
    }
    errno = 0;
    char *end;
    long index = strtol(s + 1, &end, 10);
    if (*end || errno == ERANGE ||
        index >= (bank == REG_INT ? SIM_INTEGER_REGISTERS : SIM_FP_REGISTERS)) {
        return false;
    }
    *out = (RegisterRef){bank, (uint8_t)index};
    return true;
}

static bool parse_imm(const char *s, int64_t *out)
{
    if (*s == '#') {
        ++s;
    }
    char *end;
    errno = 0;
    long long value = strtoll(s, &end, 10);
    if (end == s || *end || errno == ERANGE) {
        return false;
    }
    *out = value;
    return true;
}

static int split(char *s, char *tok[4])
{
    int n = 0;
    for (;;) {
        while (*s && strchr(SEPARATORS, *s)) {
            *s++ = '\0';
        }
        if (!*s) {
            return n;
        }
        if (n == 4) {
            return 5;
        }
        tok[n++] = s;
        while (*s && !strchr(SEPARATORS, *s)) {
            ++s;
        }
    }
}

#define FAIL(...) (snprintf(msg, MSG_SIZE, __VA_ARGS__), false)

static bool parse_instruction(char *text, const Label *labels, size_t label_count,
                              Instruction *in, char *msg)
{
    char *t[4];
    int n = split(text, t);
    if (n == 0) {
        return FAIL("Missing instruction.");
    }
    for (char *c = t[0]; *c; ++c) {
        *c = (char)toupper((unsigned char)*c);
    }
    size_t k = 0;
    while (k < sizeof OPS / sizeof *OPS && strcmp(t[0], OPS[k].name) != 0) {
        ++k;
    }
    if (k == sizeof OPS / sizeof *OPS) {
        return FAIL("Unknown instruction '%s'.", t[0]);
    }
    Format fmt = OPS[k].fmt;
    int need = fmt == F_BRANCH1 ? 2 : 3;
    if (n - 1 < need) {
        return FAIL("%s needs %d operands.", OPS[k].name, need);
    }
    if (n - 1 > need) {
        return FAIL("%s has too many operands.", OPS[k].name);
    }
    *in = (Instruction){.opcode = OPS[k].op, .target = NO_PC};

    bool fp = fmt == F_LOAD_FP || fmt == F_STORE_FP;
    bool store = fmt == F_STORE_INT || fmt == F_STORE_FP;
    bool ok = true;
    switch (fmt) {
    case F_ADDI:
        ok = parse_reg(t[1], REG_INT, &in->dst) && parse_reg(t[2], REG_INT, &in->src[0]);
        if (!ok) return FAIL("Expected integer registers (R0-R31).");
        return parse_imm(t[3], &in->immediate) || FAIL("Bad immediate '%s'.", t[3]);
    case F_FP3:
        ok = parse_reg(t[1], REG_FP, &in->dst) && parse_reg(t[2], REG_FP, &in->src[0]) &&
             parse_reg(t[3], REG_FP, &in->src[1]);
        return ok || FAIL("Expected FP registers (F0-F31).");
    case F_LOAD_INT: case F_LOAD_FP: case F_STORE_INT: case F_STORE_FP:
        ok = parse_reg(t[1], fp ? REG_FP : REG_INT, store ? &in->src[1] : &in->dst);
        if (!ok) return FAIL("Bad data register '%s'.", t[1]);
        if (!parse_imm(t[2], &in->immediate)) return FAIL("Bad offset '%s'.", t[2]);
        return parse_reg(t[3], REG_INT, &in->src[0]) || FAIL("Bad base register '%s'.", t[3]);
    default: /* branches: Rs [, Rt], label */
        ok = parse_reg(t[1], REG_INT, &in->src[0]) &&
             (fmt == F_BRANCH1 || parse_reg(t[2], REG_INT, &in->src[1]));
        if (!ok) return FAIL("Expected integer registers (R0-R31).");
        const char *name = t[need];
        for (size_t i = 0; i < label_count; ++i) {
            if (strcmp(labels[i].name, name) == 0) {
                in->target = labels[i].pc;
                return true;
            }
        }
        return FAIL("Undefined label '%s'.", name);
    }
}

Program *program_load_file(const char *path, SimError *error)
{
    if (error) {
        *error = (SimError){0};
    }
    Program *prog = NULL;
    char *buf = NULL, **texts = NULL, msg[MSG_SIZE] = "";
    size_t *lines = NULL, label_count = 0, count = 0, line_no = 0, size = 0, nlines = 1;
    long len = 0;
    Label *labels = NULL;
    FILE *f = path ? fopen(path, "rb") : NULL;

    if (!f) {
        strcpy(msg, "Could not open the assembly file.");
        goto done;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        strcpy(msg, "Could not determine the assembly file size.");
        goto done;
    }
    if (len > MAX_FILE_BYTES) {
        strcpy(msg, "Assembly file is too large.");
        goto done;
    }
    size = (size_t)len;
    buf = malloc(size + 1);
    if (!buf || fread(buf, 1, size, f) != size) {
        strcpy(msg, "Could not read the assembly file.");
        goto done;
    }
    buf[size] = '\0';
    if (strlen(buf) != size) {
        strcpy(msg, "Assembly file contains a null byte.");
        goto done;
    }
    for (size_t i = 0; i < size; ++i) {
        nlines += buf[i] == '\n';
    }
    labels = malloc((size / 2 + 1) * sizeof *labels);
    texts = malloc(nlines * sizeof *texts);
    lines = malloc(nlines * sizeof *lines);
    prog = calloc(1, sizeof *prog);
    if (!labels || !texts || !lines || !prog) {
        strcpy(msg, "Out of memory.");
        goto done;
    }

    for (char *p = buf; *p;) {
        char *s = p;
        p = strchr(s, '\n');
        p = p ? (*p = '\0', p + 1) : s + strlen(s);
        ++line_no;
        for (char *c = s; *c; ++c) {
            if (*c == ';' || (c[0] == '/' && c[1] == '/')) {
                *c = '\0';
                break;
            }
        }
        for (;;) {
            while (isspace((unsigned char)*s)) ++s;
            char *c = s;
            if (!isalpha((unsigned char)*c) && *c != '_') break;
            while (isalnum((unsigned char)*c) || *c == '_') ++c;
            if (*c != ':') break;
            *c = '\0';
            for (size_t i = 0; i < label_count; ++i) {
                if (strcmp(labels[i].name, s) == 0) {
                    snprintf(msg, MSG_SIZE, "Duplicate label '%s'.", s);
                    goto done;
                }
            }
            labels[label_count++] = (Label){s, count};
            s = c + 1;
        }
        if (*s) {
            texts[count] = s;
            lines[count++] = line_no;
        }
    }

    prog->instructions = calloc(count ? count : 1, sizeof *prog->instructions);
    if (!prog->instructions) {
        strcpy(msg, "Out of memory.");
        goto done;
    }
    for (size_t i = 0; i < count; ++i) {
        line_no = lines[i];
        if (!parse_instruction(texts[i], labels, label_count, &prog->instructions[i], msg)) {
            goto done;
        }
        prog->instructions[i].source_line = line_no;
    }
    prog->count = count;
    msg[0] = '\0';

done:
    if (f) fclose(f);
    free(buf); free(labels); free(texts); free(lines);
    if (msg[0]) {
        sim_error(error, line_no, msg);
        program_destroy(prog);
        return NULL;
    }
    return prog;
}

void program_destroy(Program *program)
{
    if (program) {
        free(program->instructions);
        free(program);
    }
}

size_t program_instruction_count(const Program *program)
{
    return program ? program->count : 0;
}

const Instruction *program_instruction_at(const Program *program, Pc pc)
{
    return program && pc < program->count ? &program->instructions[pc] : NULL;
}
