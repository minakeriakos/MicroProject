#include "sim_internal.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Program {
    Instruction *instructions;
    size_t count;
    size_t capacity;
};

static void skip_space(const char **text)
{
    while (isspace((unsigned char)**text)) {
        ++*text;
    }
}

static bool consume(const char **text, char expected)
{
    skip_space(text);
    if (**text != expected) {
        return false;
    }
    ++*text;
    return true;
}

static bool parse_register(const char **text, RegisterRef *out)
{
    if (!consume(text, 'R') || !isdigit((unsigned char)**text)) {
        return false;
    }
    char *end;
    errno = 0;
    unsigned long index = strtoul(*text, &end, 10);
    if (errno == ERANGE || index >= SIM_INTEGER_REGISTERS) {
        return false;
    }
    *out = (RegisterRef){REG_INT, (uint8_t)index};
    *text = end;
    return true;
}

static bool parse_arithmetic(const char *text, size_t line, Instruction *out, SimError *error)
{
    *out = (Instruction){.source_line = line, .target = NO_PC};
    if (strncmp(text, "ADDI", 4) == 0 && isspace((unsigned char)text[4])) {
        out->opcode = OP_ADDI;
    } else if (strncmp(text, "SUBI", 4) == 0 && isspace((unsigned char)text[4])) {
        out->opcode = OP_SUBI;
    } else {
        sim_error(error, line, "Starter parser accepts uppercase ADDI and SUBI only.");
        return false;
    }
    text += 4;
    if (!parse_register(&text, &out->dst) || !consume(&text, ',') ||
        !parse_register(&text, &out->src[0]) || !consume(&text, ',')) {
        sim_error(error, line, "Expected Rdest, Rsource, immediate.");
        return false;
    }
    consume(&text, '#');
    skip_space(&text);
    char *end;
    errno = 0;
    intmax_t number = strtoimax(text, &end, 10);
    if (end == text || errno == ERANGE || number < INT64_MIN || number > INT64_MAX) {
        sim_error(error, line, "Expected a signed decimal immediate.");
        return false;
    }
    text = end;
    skip_space(&text);
    if (*text != '\0') {
        sim_error(error, line, "Unexpected input after immediate.");
        return false;
    }
    out->immediate = (int64_t)number;
    return true;
}

static bool append_instruction(Program *program, Instruction instruction)
{
    if (program->count == program->capacity) {
        if (program->capacity > SIZE_MAX / sizeof instruction / 2) {
            return false;
        }
        size_t capacity = program->capacity ? program->capacity * 2 : 16;
        Instruction *items = realloc(program->instructions, capacity * sizeof *items);
        if (!items) {
            return false;
        }
        program->instructions = items;
        program->capacity = capacity;
    }
    program->instructions[program->count++] = instruction;
    return true;
}

Program *program_load_file(const char *path, SimError *error)
{
    FILE *file = fopen(path, "r");
    if (!file) {
        sim_error(error, 0, "Could not open the assembly file.");
        return NULL;
    }
    Program *program = calloc(1, sizeof *program);
    if (!program) {
        fclose(file);
        sim_error(error, 0, "Could not allocate a program.");
        return NULL;
    }
    char buffer[512];
    size_t line = 0;
    while (fgets(buffer, sizeof buffer, file)) {
        ++line;
        if (!strchr(buffer, '\n') && strlen(buffer) == sizeof buffer - 1) {
            sim_error(error, line, "Assembly line is too long for the starter parser.");
            goto failed;
        }
        char *comment = strchr(buffer, ';');
        if (comment) {
            *comment = '\0';
        }
        const char *text = buffer;
        skip_space(&text);
        if (*text == '\0') {
            continue;
        }
        Instruction instruction;
        if (!parse_arithmetic(text, line, &instruction, error)) {
            goto failed;
        }
        if (!append_instruction(program, instruction)) {
            sim_error(error, line, "Could not grow the instruction array.");
            goto failed;
        }
    }
    if (ferror(file)) {
        sim_error(error, line, "Could not read the assembly file.");
        goto failed;
    }
    fclose(file);
    return program;

failed:
    fclose(file);
    program_destroy(program);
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
    return program->count;
}

const Instruction *program_instruction_at(const Program *program, Pc pc)
{
    return pc < program->count ? &program->instructions[pc] : NULL;
}
