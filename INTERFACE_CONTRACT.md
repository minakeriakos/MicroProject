# CSEN 702 Tomasulo simulator — C17 interface contract

These headers define the first integration boundary for the six participants. Include the headers from your C files and keep the layouts of Program, Memory, and SimState private. Simulator logic belongs behind these declarations. The headers and this contract can be dropped into the team repository.

## Ownership and first merge

| Participant | Owns | First integration check |
|---|---|---|
| P1 | isa.h, parser.c, isa.c | Parse the supplied project loop and expose resolved instructions by PC. |
| P2 | sim.h, sim.c, tomasulo.c | Step two arithmetic instructions and publish traceable station, register, and event snapshots. |
| P3 | memory.h, memory.c, cache.c | Start and complete one cold load, followed by a hit to the same block. |
| P4 | branch.h, branch.c and the recovery handoff with P2 | Show all four predictor states and flush held entries on a redirect. |
| P5 | pipeline.c and cross-mode tests | Execute the arithmetic fixtures in order and compare the final state of both modes. |
| P6 | GUI, main.c, and CMake | Render a cycle-zero snapshot and advance the live engine one cycle from the GUI. |

P2 and P5 jointly define a private scheduler header once the public contract is merged. P2 owns the public entry points. P5 supplies the in-order scheduler behind those entry points. P3 and P4 own their component headers. Changes to a shared interface need review from the affected consumer before merging.

Start P2 with arithmetic and P6 with a mock end-of-cycle snapshot. P3 can call the memory API directly, P4 can test prediction and resolution as pure functions, and P5 can write in-order cases against hand-constructed instructions. Merge file loading → arithmetic stepping → GUI display first. Integrate memory completions, then branch recovery, then the full cross-mode loop.

## Instruction and lifetime rules

- A PC is an instruction-array index, independent of the source line number. The one-past-end PC is a valid fallthrough and stops fetching. Each issued instance has a unique increasing ID starting at 1, including repeated loop iterations and later-flushed instructions. Zero means no producer or no dynamic instruction.
- P1 preserves the immediate marker in `#32`, accepts both `BNE` and `BNEZ`, and resolves forward and backward labels. The opcode list is a proposed starting set for the project and Lectures 11–13. Check Lectures 1–3 for aliases, comment syntax and accepted branch forms before freezing the parser.
- The proposed integer backing type is 64-bit bits so LD and SD can carry eight bytes. Keep R0 fixed at zero. Use unsigned arithmetic for fixed-width wraparound when that is the selected teaching model. The parser and ISA owner should verify arithmetic width and overflow rules against the lecture syntax. Keep FP single results rounded to single precision and widen them for storage in Value. FP double results stay double precision.
- sim_create copies the program, configuration, and preload bytes. The caller retains and may destroy the original Program after sim_create succeeds. sim_snapshot is read-only and borrowed through the next step, reset, or destroy, including all nested arrays. P6 should render it immediately and copy any data kept in GUI history.
- For functions with SimError, NULL means the caller does not request a diagnostic. On error, fill a diagnostic when supplied. A step error stops advancement until reset. Reset restores PC, IDs, predictor state, initial registers and bytes, and a cold cache.

## Tomasulo cycle phases

1. **Complete and write back.** Poll the memory port. A completed store becomes visible now. A completed load joins the CDB contenders with arithmetic results that finished in a previous cycle. Broadcast at most one result, selecting the oldest dynamic ID. Update matching operands and update the destination only if Qi still matches. Free the producer slot after the broadcast. Release resolved branches and stores without requiring a CDB broadcast.
2. **Resolve branches.** Apply the previous cycle's completed branch outcome, update its counter, and activate held entries or redirect the queue. Active instructions with a CDB wake-up or held-path activation in this cycle become eligible to start execution next cycle.
3. **Execute.** Advance running operations and start eligible operations. An ALU operation of latency N beginning at cycle C executes through C + N - 1 and contends for the CDB from C + N. For this first model, each occupied arithmetic or branch station can execute independently when ready. For memory, use the ordering and port rules below.
4. **Issue and show state.** Issue at most the queue head. Capture source values or tags before writing its destination tag. Issue sees CDB updates from this cycle, but a slot occupied at cycle start is not reissued until the next cycle. An instruction issued in C can start no earlier than C + 1. Publish the end-of-cycle snapshot. A full matching station or buffer stalls the FIFO head.
   
The queue is a bounded preview of the upcoming path. Prime it at reset and replenish it after issue and branch changes without charging instruction-fetch latency. The engine halts only when fetch is exhausted and the queue, stations, memory port, pending CDB results and pending branch have drained. Cycle snapshots include free slots. PORT and memory-order waits are visible as separate event reasons. Report each flushed held instruction once. The GUI can show branch direction and corrected PC from the branch-resolution event.

For regular mode, use the same step/snapshot, initialized data, ISA and memory interfaces. Use the target policy of in-order issue and execution start, no younger bypass of a stalled older instruction, and in-order architectural write-back. P5 owns the mode-specific timing tests. Confirm the expected regular pipeline stages and forwarding rules with the TA before freezing exact counts.

## Memory handoff

- The scheduler computes effective addresses in the order memory instructions issued. A known address can wait in its buffer for store data, ordering or the port. An older unresolved possibly conflicting address blocks a younger access conservatively.
- A load waits on older overlapping stores. A store waits on older overlapping loads and stores. Compare the entire byte range. An older load stops blocking a conflicting store once it has captured its bytes, even if still waiting for the CDB. A store stops blocking when its bytes commit.
- Use one memory transaction at a time for the initial shared implementation. A request started in C becomes available to memory_poll at C + D, with D = instruction latency + hit latency for each accessed block + miss penalty for each missed block. Look up crossed blocks in ascending address order. Use a cold, fully associative LRU data cache with write-through and write-allocate. Choose little-endian for the teaching model. Treat LW as sign-extending into the integer backing type, LD as eight integer bytes, and L.S/L.D as IEEE single/double. Stores use their corresponding widths.
- Cache views stay unchanged until the transaction completes. Apply allocation, eviction and any store bytes by completion, then report the aggregate hit and miss counts. Validate positive instruction and hit latency, cache geometry, and total latency arithmetic without overflow. Validate the entire backing-memory range before starting an access. Cache hit events are reported on completion, and stores complete without using the CDB.

## Branch handoff

- The scheduler owns one counter per static branch, initially weakly not taken unless config selects another state. P4's pure helpers return a prediction and a saturating update from the actual direction. Direction mismatch sets mispredicted. A changed next PC sets redirect. If both directions lead to the same PC, show the direction miss and preserve the correct-path entries.
- Allow one unresolved branch. Predict when it issues and rebuild the upcoming queue around the predicted PC. Younger predicted-path instructions can reserve held slots; they do not bind operands, rename registers, start execution or touch memory. Stop issue if the next instruction is another branch until the pending branch resolves.
- If the path is correct, activate held entries in increasing ID order and bind their sources before installing each destination tag. If redirected, discard held entries, rebuild the queue at the corrected PC, and resume issue the following cycle. Older instructions and their results continue during branch recovery. Confirm with the TA that held entries satisfy the brief's wrong-path issue and flush requirement.

## Integration checks

1. **CDB arbitration:** With one instruction issued per cycle, MUL.D issued at cycle 1 with latency 3 and an independent ADD.D issued at cycle 2 with latency 2 both finish at cycle 4. Their CDB writes are cycles 5 and 6, respectively.
2. **Three memory dependencies:** Older store → younger load preserves new bytes. Older load → younger store preserves the load's old bytes. Older store → younger store preserves the younger store's final bytes. Include a partial byte overlap.
3. **Branch recovery:** Force a taken branch with a weakly-not-taken counter. Confirm that a held wrong-path store and a held wrong-path register writer both disappear from the snapshot without changing memory or register tags.
4. **Project loop:** Preload doubles 1, 2, 3 and 4 at byte addresses 0, 8, 16 and 24, with F4 = 2 and F6 = 10. Both modes must finish with R1 = 32 and doubles 12, 14, 16 and 18 at those addresses.

To check the header and its dependencies with GCC from this folder:

```sh
gcc -std=c17 -Wall -Wextra -Wpedantic -Werror -Iinclude -x c -fsyntax-only include/sim.h
```
