#include "starter.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static int check_memory_and_branch(void)
{
    SimError error = {0};
    Address address;
    CHECK(memory_effective_address(16, -4, 8, 64, &address, &error));
    CHECK(address == 12);
    CHECK(!memory_effective_address(0, -1, 8, 64, &address, &error));
    CHECK(!memory_effective_address(63, 0, 4, 64, &address, &error));

    MemoryOpView older = {.id = 1, .kind = MEM_LOAD, .address = 12, .width = 8,
                          .address_known = true};
    MemoryOpView younger = {.id = 2, .kind = MEM_STORE, .address = 16, .width = 4,
                            .address_known = true};
    CHECK(!memory_order_allows(&younger, &older, 1));
    older.access_complete = true;
    CHECK(memory_order_allows(&younger, &older, 1));

    BranchPrediction predicted = branch_predict(BR_WEAKLY_NOT_TAKEN, 4, 3, 1, 4);
    BranchResolution actual = branch_resolve(BR_WEAKLY_NOT_TAKEN, &predicted, true);
    CHECK(actual.mispredicted && actual.redirect && actual.correct_next == 1);
    CHECK(actual.updated_counter == BR_WEAKLY_TAKEN);
    return 0;
}

static int check_memory_transactions(void)
{
    SimError error = {0};
    uint8_t initial[64] = {
        0xfe, 0xff, 0xff, 0xff, 0x00, 0x00, 0x80, 0x3f
    };
    MemoryConfig config = {
        .backing_bytes = sizeof initial, .cache_bytes = 16, .block_bytes = 8,
        .hit_latency = 2, .miss_penalty = 3
    };
    Memory *memory = memory_create(&config, initial, sizeof initial, &error);
    CHECK(memory != NULL);

    MemoryRequest load = {
        .op = {.id = 1, .kind = MEM_LOAD, .address = 0, .width = 4,
               .address_known = true},
        .opcode = OP_LW,
        .instruction_latency = 2
    };
    CHECK(memory_begin(memory, &load, 10, &error) == MEM_STARTED);
    MemoryCompletion completion = {0};
    CHECK(memory_poll(memory, 16, &completion, &error) == MEM_NO_COMPLETION);
    for (size_t i = 0; i < memory_cache_line_count(memory); ++i) {
        CacheLineView line;
        CHECK(memory_cache_line(memory, i, &line) && !line.valid);
    }
    CHECK(memory_poll(memory, 17, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.id == 1 && completion.blocks_hit == 0 &&
          completion.blocks_missed == 1);
    CHECK(completion.load_value.kind == VALUE_INT &&
          completion.load_value.as.integer_bits == UINT64_C(0xfffffffffffffffe));
    CacheLineView line;
    CHECK(memory_cache_line(memory, 0, &line) && line.valid &&
          line.block_base == 0);

    load.op.id = 2;
    load.op.address = 4;
    load.op.width = 4;
    load.opcode = OP_L_S;
    load.instruction_latency = 1;
    CHECK(memory_begin(memory, &load, 18, &error) == MEM_STARTED);
    CHECK(memory_poll(memory, 20, &completion, &error) == MEM_NO_COMPLETION);
    CHECK(memory_poll(memory, 21, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.blocks_hit == 1 && completion.blocks_missed == 0);
    CHECK(completion.load_value.kind == VALUE_FP &&
          completion.load_value.as.fp == 1.0);

    MemoryRequest store = {
        .op = {.id = 3, .kind = MEM_STORE, .address = 8, .width = 8,
               .address_known = true},
        .opcode = OP_SD,
        .store_value = {.kind = VALUE_INT,
                        .as.integer_bits = UINT64_C(0x1122334455667788)},
        .instruction_latency = 1
    };
    CHECK(memory_begin(memory, &store, 22, &error) == MEM_STARTED);
    uint8_t bytes[8] = {0};
    CHECK(memory_read_bytes(memory, 8, bytes, sizeof bytes));
    CHECK(bytes[0] == 0 && bytes[7] == 0);
    CHECK(memory_poll(memory, 27, &completion, &error) == MEM_NO_COMPLETION);
    CHECK(memory_poll(memory, 28, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.kind == MEM_STORE && completion.blocks_missed == 1);
    CHECK(memory_read_bytes(memory, 8, bytes, sizeof bytes));
    CHECK(bytes[0] == 0x88 && bytes[7] == 0x11);
    bool cached_store_block = false;
    for (size_t i = 0; i < memory_cache_line_count(memory); ++i) {
        CHECK(memory_cache_line(memory, i, &line));
        if (line.valid && line.block_base == 8) {
            cached_store_block = true;
            CHECK(memcmp(line.bytes, bytes, sizeof bytes) == 0);
        }
    }
    CHECK(cached_store_block);

    load.op.id = 4;
    load.op.address = 16;
    load.op.width = 8;
    load.opcode = OP_LD;
    CHECK(memory_begin(memory, &load, 29, &error) == MEM_STARTED);
    CHECK(memory_poll(memory, 35, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.blocks_missed == 1);
    bool retained_block_eight = false;
    bool installed_block_sixteen = false;
    for (size_t i = 0; i < memory_cache_line_count(memory); ++i) {
        CHECK(memory_cache_line(memory, i, &line));
        retained_block_eight |= line.valid && line.block_base == 8;
        installed_block_sixteen |= line.valid && line.block_base == 16;
    }
    CHECK(retained_block_eight && installed_block_sixteen);

    load.op.id = 5;
    load.op.address = 8;
    CHECK(memory_begin(memory, &load, 36, &error) == MEM_STARTED);
    CHECK(memory_poll(memory, 39, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.blocks_hit == 1 && completion.blocks_missed == 0);

    store.op.id = 6;
    store.op.address = 24;
    store.op.width = 4;
    store.opcode = OP_S_S;
    store.store_value = (Value){.kind = VALUE_FP, .as.fp = 1.5};
    CHECK(memory_begin(memory, &store, 40, &error) == MEM_STARTED);
    CHECK(memory_poll(memory, 46, &completion, &error) == MEM_COMPLETED);
    CHECK(memory_read_bytes(memory, 24, bytes, 4));
    CHECK(bytes[0] == 0x00 && bytes[1] == 0x00 &&
          bytes[2] == 0xc0 && bytes[3] == 0x3f);

    load.op.id = 7;
    load.op.address = 24;
    load.op.width = 4;
    load.opcode = OP_L_S;
    CHECK(memory_begin(memory, &load, 47, &error) == MEM_STARTED);
    CHECK(memory_poll(memory, 50, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.load_value.kind == VALUE_FP &&
          completion.load_value.as.fp == 1.5);

    memory_destroy(memory);
    return 0;
}

static int check_cross_block_memory_access(void)
{
    SimError error = {0};
    uint8_t initial[32] = {
        [3] = 0x11, [4] = 0x22, [5] = 0x33, [6] = 0x44,
        [7] = 0x55, [8] = 0x66, [9] = 0x77, [10] = 0x88
    };
    MemoryConfig config = {
        .backing_bytes = sizeof initial, .cache_bytes = 16, .block_bytes = 4,
        .hit_latency = 1, .miss_penalty = 2
    };
    Memory *memory = memory_create(&config, initial, sizeof initial, &error);
    CHECK(memory != NULL);

    MemoryRequest load = {
        .op = {.id = 1, .kind = MEM_LOAD, .address = 3, .width = 8,
               .address_known = true},
        .opcode = OP_LD,
        .instruction_latency = 1
    };
    CHECK(memory_begin(memory, &load, 1, &error) == MEM_STARTED);
    MemoryCompletion completion = {0};
    CHECK(memory_poll(memory, 10, &completion, &error) == MEM_NO_COMPLETION);
    CHECK(memory_poll(memory, 11, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.blocks_hit == 0 && completion.blocks_missed == 3);
    CHECK(completion.load_value.kind == VALUE_INT &&
          completion.load_value.as.integer_bits == UINT64_C(0x8877665544332211));

    MemoryRequest store = {
        .op = {.id = 2, .kind = MEM_STORE, .address = 3, .width = 8,
               .address_known = true},
        .opcode = OP_SD,
        .store_value = {.kind = VALUE_INT,
                        .as.integer_bits = UINT64_C(0x0102030405060708)},
        .instruction_latency = 1
    };
    CHECK(memory_begin(memory, &store, 12, &error) == MEM_STARTED);
    uint8_t bytes[8] = {0};
    CHECK(memory_read_bytes(memory, 3, bytes, sizeof bytes));
    CHECK(bytes[0] == 0x11 && bytes[7] == 0x88);
    CHECK(memory_poll(memory, 15, &completion, &error) == MEM_NO_COMPLETION);
    CHECK(memory_poll(memory, 16, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.blocks_hit == 3 && completion.blocks_missed == 0);
    CHECK(memory_read_bytes(memory, 3, bytes, sizeof bytes));
    const uint8_t expected_bytes[8] = {
        0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01
    };
    CHECK(memcmp(bytes, expected_bytes, sizeof bytes) == 0);

    const uint8_t expected_block_zero[4] = {0x00, 0x00, 0x00, 0x08};
    const uint8_t expected_block_four[4] = {0x07, 0x06, 0x05, 0x04};
    const uint8_t expected_block_eight[4] = {0x03, 0x02, 0x01, 0x00};
    bool cached_zero = false;
    bool cached_four = false;
    bool cached_eight = false;
    for (size_t i = 0; i < memory_cache_line_count(memory); ++i) {
        CacheLineView line;
        CHECK(memory_cache_line(memory, i, &line));
        if (line.valid && line.block_base == 0) {
            cached_zero = true;
            CHECK(memcmp(line.bytes, expected_block_zero, 4) == 0);
        } else if (line.valid && line.block_base == 4) {
            cached_four = true;
            CHECK(memcmp(line.bytes, expected_block_four, 4) == 0);
        } else if (line.valid && line.block_base == 8) {
            cached_eight = true;
            CHECK(memcmp(line.bytes, expected_block_eight, 4) == 0);
        }
    }
    CHECK(cached_zero && cached_four && cached_eight);

    load.op.id = 3;
    CHECK(memory_begin(memory, &load, 17, &error) == MEM_STARTED);
    CHECK(memory_poll(memory, 21, &completion, &error) == MEM_COMPLETED);
    CHECK(completion.blocks_hit == 3 && completion.blocks_missed == 0);
    CHECK(completion.load_value.kind == VALUE_INT &&
          completion.load_value.as.integer_bits == UINT64_C(0x0102030405060708));

    memory_destroy(memory);
    return 0;
}

static int check_isa(void)
{
    SimError error = {0};
    Value result;
    Instruction instruction = {
        .opcode = OP_ADDI,
        .immediate = -3,
        .source_line = 7
    };
    CHECK(isa_alu(&instruction,
                  (Value){.kind = VALUE_INT, .as.integer_bits = 8},
                  (Value){0}, &result, &error));
    CHECK(result.kind == VALUE_INT && result.as.integer_bits == 5);

    instruction.opcode = OP_ADD_S;
    CHECK(isa_alu(&instruction,
                  (Value){.kind = VALUE_FP, .as.fp = 16777216.0},
                  (Value){.kind = VALUE_FP, .as.fp = 1.0},
                  &result, &error));
    CHECK(result.kind == VALUE_FP && result.as.fp == 16777216.0);

    instruction.opcode = OP_DIV_D;
    CHECK(!isa_alu(&instruction,
                   (Value){.kind = VALUE_FP, .as.fp = 1.0},
                   (Value){.kind = VALUE_FP, .as.fp = 0.0},
                   &result, &error));
    CHECK(error.source_line == 7);

    instruction.opcode = OP_BNE;
    bool taken = false;
    CHECK(isa_branch_taken(&instruction,
                           (Value){.kind = VALUE_INT, .as.integer_bits = 1},
                           (Value){.kind = VALUE_INT, .as.integer_bits = 2},
                           &taken, &error));
    CHECK(taken);
    instruction.opcode = OP_BEQZ;
    CHECK(isa_branch_taken(&instruction,
                           (Value){.kind = VALUE_INT, .as.integer_bits = 0},
                           (Value){0}, &taken, &error));
    CHECK(taken);
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 5);
    CHECK(check_memory_and_branch() == 0);
    CHECK(check_memory_transactions() == 0);
    CHECK(check_cross_block_memory_access() == 0);
    CHECK(check_isa() == 0);
    SimError error = {0};
    Program *loop = program_load_file(argv[2], &error);
    CHECK(loop != NULL && program_instruction_count(loop) == 8);
    const Instruction *branch = program_instruction_at(loop, 7);
    CHECK(branch != NULL && branch->opcode == OP_BNE && branch->target == 2);
    const Instruction *load = program_instruction_at(loop, 2);
    CHECK(load != NULL && load->opcode == OP_L_D &&
          load->dst.bank == REG_FP && load->src[0].bank == REG_INT);
    program_destroy(loop);

    CHECK(program_load_file(argv[3], &error) == NULL && error.source_line == 3);
    Program *coverage = program_load_file(argv[4], &error);
    CHECK(coverage != NULL && program_instruction_count(coverage) == OP_COUNT);
    for (Pc pc = 0; pc < OP_COUNT; ++pc) {
        const Instruction *instruction = program_instruction_at(coverage, pc);
        CHECK(instruction != NULL && instruction->opcode == (Opcode)pc);
    }
    CHECK(program_instruction_at(coverage, OP_BEQ)->target == OP_COUNT);
    CHECK(program_instruction_at(coverage, OP_BNEZ)->target == OP_COUNT);
    program_destroy(coverage);

    Program *program = program_load_file(argv[1], &error);
    CHECK(program != NULL && program_instruction_count(program) == 2);
    CHECK(program_instruction_at(program, 0)->immediate == 15);

    SimConfig config = starter_config();
    SimState *sim = sim_create(&config, program, NULL, &error);
    program_destroy(program);
    CHECK(sim != NULL);
    CHECK(sim_snapshot(sim)->cycle == 0 && sim_snapshot(sim)->queue_count == 2);
    CHECK(sim_step(sim, &error) == SIM_ADVANCED);
    CHECK(sim_snapshot(sim)->integer[1].producer == 1);
    for (int cycle = 2; cycle <= 5; ++cycle) {
        CHECK(sim_step(sim, &error) == SIM_ADVANCED);
    }
    CHECK(sim_step(sim, &error) == SIM_HALTED);
    CHECK(sim_snapshot(sim)->cycle == 6);
    CHECK(sim_snapshot(sim)->integer[1].value.as.integer_bits == 15);
    CHECK(sim_snapshot(sim)->integer[2].value.as.integer_bits == 12);
    CHECK(sim_reset(sim, &error));
    CHECK(sim_snapshot(sim)->cycle == 0 && sim_snapshot(sim)->queue_count == 2);
    CHECK(sim_snapshot(sim)->integer[2].value.as.integer_bits == 0);
    CHECK(!sim_snapshot(sim)->cache[0].valid);
    sim_destroy(sim);
    return 0;
}
