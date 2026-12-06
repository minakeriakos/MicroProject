#include "sim_internal.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_SIZE 4096

struct Program {
    Instruction *instructions;
    size_t count;
};

typedef struct {
    char *name;
    Pc pc;
} Label;

static void skip_space(char **p)
{
    while (isspace((unsigned char)**p)) {
        ++*p;
    }
}

static char *token(char **p)
{
    skip_space(p);
    while (**p == ',' || **p == '(' || **p == ')') {
        ++*p;
        skip_space(p);
    }
    if (!**p) {
        return NULL;
    }
    char *start = *p;
    while (**p && !isspace((unsigned char)**p) &&
           **p != ',' && **p != '(' && **p != ')') {
        ++*p;
    }
    if (**p) {
        *(*p)++ = '\0';
    }
    return start;
}

static bool equal_word(const char *a, const char *b)
{
    while (*a && *b && toupper((unsigned char)*a) == (unsigned char)*b) {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

static void *grow(void *items, size_t *capacity, size_t item_size)
{
    size_t next = *capacity ? *capacity * 2 : 16;
    if (next < *capacity || next > SIZE_MAX / item_size) {
        return NULL;
    }
    void *result = realloc(items, next * item_size);
    if (result) {
        *capacity = next;
    }
    return result;
}

static bool add_label(Label **labels, size_t *count, size_t *capacity,
                      const char *name, Pc pc, size_t line, SimError *error)
{
    for (size_t i = 0; i < *count; ++i) {
        if (strcmp((*labels)[i].name, name) == 0) {
            sim_error(error, line, "Duplicate label.");
            return false;
        }
    }
    if (*count == *capacity) {
        Label *items = grow(*labels, capacity, sizeof **labels);
        if (!items) {
            sim_error(error, line, "Could not grow the label table.");
            return false;
        }
        *labels = items;
    }
    size_t length = strlen(name) + 1;
    char *copy = malloc(length);
    if (!copy) {
        sim_error(error, line, "Could not allocate a label.");
        return false;
    }
    memcpy(copy, name, length);
    (*labels)[(*count)++] = (Label){copy, pc};
    return true;
}

static Pc find_label(const Label *labels, size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(labels[i].name, name) == 0) {
            return labels[i].pc;
        }
    }
    return NO_PC;
}

static bool split_label(char **text, char **name)
{
    char *p = *text;
    skip_space(&p);
    char *start = p;
    if (!(isalpha((unsigned char)*p) || *p == '_')) {
        *text = start;
        return false;
    }
    while (isalnum((unsigned char)*p) || *p == '_') {
        ++p;
    }
    if (*p != ':') {
        *text = start;
        return false;
    }
    *p = '\0';
    *name = start;
    *text = p + 1;
    skip_space(text);
    return true;
}

static void strip_comment(char *text)
{
    for (char *p = text; *p; ++p) {
        if (*p == ';' || (p[0] == '/' && p[1] == '/')) {
            *p = '\0';
            return;
        }
    }
}

static bool read_line(FILE *file, char *line, bool *too_long)
{
    *too_long = false;
    if (!fgets(line, LINE_SIZE, file)) {
        return false;
    }
    if (strchr(line, '\n') || strlen(line) < LINE_SIZE - 1) {
        return true;
    }
    int c = fgetc(file);
    if (c == EOF) {
        return true;
    }
    *too_long = true;
    while (c != '\n' && c != EOF) {
        c = fgetc(file);
    }
    return true;
}

static bool read_register(char **text, RegisterBank expected, RegisterRef *out)
{
    char *s = token(text);
    if (!s) {
        return false;
    }
    RegisterBank bank = toupper((unsigned char)s[0]) == 'R' ? REG_INT :
                        toupper((unsigned char)s[0]) == 'F' ? REG_FP : REG_NONE;
    if (bank == REG_NONE || (expected != REG_NONE && bank != expected)) {
        return false;
    }
    errno = 0;
    char *end;
    unsigned long index = strtoul(s + 1, &end, 10);
    if (s[1] == '\0' || *end != '\0' || errno == ERANGE ||
        index >= SIM_INTEGER_REGISTERS) {
        return false;
    }
    *out = (RegisterRef){bank, (uint8_t)index};
    return true;
}

static bool read_integer(char **text, int64_t *value)
{
    char *s = token(text);
    if (!s) {
        return false;
    }
    if (*s == '#') {
        ++s;
    }
    errno = 0;
    char *end;
    intmax_t n = strtoimax(s, &end, 10);
    if (*s == '\0' || *end != '\0' || errno == ERANGE ||
        n < INT64_MIN || n > INT64_MAX) {
        return false;
    }
    *value = (int64_t)n;
    return true;
}

static bool parse_instruction(char *text, const Label *labels, size_t label_count,
                              size_t line, Instruction *out, SimError *error)
{
    static const char *const names[OP_COUNT] = {
        "ADDI", "SUBI", "ADD.S", "SUB.S", "MUL.S", "DIV.S",
        "ADD.D", "SUB.D", "MUL.D", "DIV.D", "LW", "LD", "L.S", "L.D",
        "SW", "SD", "S.S", "S.D", "BEQ", "BNE", "BEQZ", "BNEZ"
    };
    char *op = token(&text);
    *out = (Instruction){.target = NO_PC, .source_line = line};
    bool found = false;
    for (int i = 0; op && i < OP_COUNT; ++i) {
        if (equal_word(op, names[i])) {
            out->opcode = (Opcode)i;
            found = true;
            break;
        }
    }
    if (!found) {
        sim_error(error, line, "Unknown instruction opcode.");
        return false;
    }

    bool ok = false;
    if (out->opcode == OP_ADDI || out->opcode == OP_SUBI) {
        ok = read_register(&text, REG_INT, &out->dst) &&
             read_register(&text, REG_INT, &out->src[0]) &&
             read_integer(&text, &out->immediate);
    } else if (out->opcode >= OP_ADD_S && out->opcode <= OP_DIV_D) {
        ok = read_register(&text, REG_FP, &out->dst) &&
             read_register(&text, REG_FP, &out->src[0]) &&
             read_register(&text, REG_FP, &out->src[1]);
    } else if (out->opcode >= OP_LW && out->opcode <= OP_S_D) {
        bool integer_data = out->opcode == OP_LW || out->opcode == OP_LD ||
                            out->opcode == OP_SW || out->opcode == OP_SD;
        RegisterRef data;
        ok = read_register(&text, integer_data ? REG_INT : REG_FP, &data) &&
             read_integer(&text, &out->immediate) &&
             read_register(&text, REG_INT, &out->src[0]);
        if (ok) {
            if (out->opcode <= OP_L_D) {
                out->dst = data;
            } else {
                out->src[1] = data;
            }
        }
    } else {
        bool two_registers = out->opcode == OP_BEQ || out->opcode == OP_BNE;
        ok = read_register(&text, REG_INT, &out->src[0]);
        if (ok && two_registers) {
            ok = read_register(&text, REG_INT, &out->src[1]);
        }
        char *target = ok ? token(&text) : NULL;
        out->target = target ? find_label(labels, label_count, target) : NO_PC;
        ok = target && out->target != NO_PC;
    }
    if (!ok) {
        sim_error(error, line, "Invalid operands or undefined branch label.");
        return false;
    }
    if (token(&text)) {
        sim_error(error, line, "Unexpected extra operand.");
        return false;
    }
    return true;
}

static FILE *open_source(const char *path)
{
#ifdef _MSC_VER
    FILE *file = NULL;
    return fopen_s(&file, path, "r") == 0 ? file : NULL;
#else
    return fopen(path, "r");
#endif
}

static void free_labels(Label *labels, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        free(labels[i].name);
    }
    free(labels);
}

Program *program_load_file(const char *path, SimError *error)
{
    if (error) {
        *error = (SimError){0};
    }
    FILE *file = path ? open_source(path) : NULL;
    if (!file) {
        sim_error(error, 0, "Could not open the assembly file.");
        return NULL;
    }

    Label *labels = NULL;
    size_t label_count = 0, label_capacity = 0, count = 0, line_no = 0;
    char line[LINE_SIZE];
    bool too_long;
    while (read_line(file, line, &too_long)) {
        ++line_no;
        if (too_long) {
            sim_error(error, line_no, "Assembly line is too long.");
            goto fail;
        }
        strip_comment(line);
        char *text = line;
        char *label;
        while (split_label(&text, &label)) {
            if (!add_label(&labels, &label_count, &label_capacity,
                           label, count, line_no, error)) {
                goto fail;
            }
        }
        skip_space(&text);
        if (*text) {
            ++count;
        }
    }
    if (ferror(file)) {
        sim_error(error, line_no, "Could not read the assembly file.");
        goto fail;
    }
    fclose(file);
    file = open_source(path);
    if (!file) {
        sim_error(error, 0, "Could not reopen the assembly file.");
        free_labels(labels, label_count);
        return NULL;
    }

    Program *program = calloc(1, sizeof *program);
    if (!program) {
        sim_error(error, 0, "Could not allocate a program.");
        goto fail;
    }
    program->instructions = count ? calloc(count, sizeof *program->instructions) : NULL;
    if (count && !program->instructions) {
        sim_error(error, 0, "Could not allocate instructions.");
        program_destroy(program);
        goto fail;
    }
    program->count = count;

    line_no = count = 0;
    while (read_line(file, line, &too_long)) {
        ++line_no;
        if (too_long) {
            sim_error(error, line_no, "Assembly line is too long.");
            program_destroy(program);
            goto fail;
        }
        strip_comment(line);
        char *text = line;
        char *ignored;
        while (split_label(&text, &ignored)) {
        }
        skip_space(&text);
        if (!*text) {
            continue;
        }
        if (count >= program->count ||
            !parse_instruction(text, labels, label_count, line_no,
                               &program->instructions[count], error)) {
            if (count >= program->count) {
                sim_error(error, line_no, "Assembly file changed while loading.");
            }
            program_destroy(program);
            goto fail;
        }
        ++count;
    }
    if (ferror(file) || count != program->count) {
        sim_error(error, line_no, "Could not read a consistent assembly file.");
        program_destroy(program);
        goto fail;
    }
    fclose(file);
    free_labels(labels, label_count);
    return program;

fail:
    fclose(file);
    free_labels(labels, label_count);
    return NULL;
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
