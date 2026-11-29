# Tomasulo simulator starter

CSEN 702 Microprocessors · C17 · CMake

This starter runs one complete path from an assembly file to an integer register result. The demo supports uppercase ADDI and SUBI with decimal immediates, optional # markers, and semicolon comments. It uses one integer station, a three-phase issue/execute/write-back path, and a single-step Windows GUI. The original four public headers are unchanged. See [INTERFACE_CONTRACT.md](INTERFACE_CONTRACT.md) for the intended full simulator behavior.

## Build and run

From the extracted folder, with a C17 compiler and CMake available:

```powershell
cmake -S . -B build
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

On Windows, CMake builds the GUI and CLI. With the Visual Studio generator, run:

```powershell
.\build\Debug\tomasulo_cli.exe .\examples\arithmetic.asm
.\build\Debug\tomasulo_gui.exe
```

If using GCC with Ninja, add `-G Ninja` to the first command and use `build\` in place of `build\Debug\` for the executable paths. On non-Windows systems, the same CMake project builds the core, CLI, and tests. Run `./build/tomasulo_cli examples/arithmetic.asm`.

In the GUI, choose **Open assembly**, open `examples/arithmetic.asm`, and press **Step cycle** six times. The program halts with `R1 = 15` and `R2 = 12`. **Reset** returns to cycle zero. The queue, integer station, register tags, and current-cycle events come from the shared snapshot.

## Where each participant starts

| Participant | Files | Next change |
|---|---|---|
| 1 · Assembly and ISA | `src/parser.c`, `src/isa.c`, `include/isa.h` | Add labels and the instruction formats from Lectures 1–3. Extend the ALU with FP operations and add the sequential reference runner. |
| 2 · Tomasulo | `src/sim.c`, `src/sim_internal.h`, `src/tomasulo.c` | Replace the single slot with configurable banks. Add producer-tag wake-up and oldest-ID CDB arbitration. Review cycle phase changes with participants 3–5. |
| 3 · Memory and cache | `src/memory.c`, `src/cache.c`, `include/memory.h` | Extend the existing address checks, byte-range ordering, and backing memory with timed cache transactions. Then connect the buffers to participant 2's scheduler. |
| 4 · Branch recovery | `src/branch.c`, `include/branch.h` | Use the working two-bit predictor helpers to add per-PC state and held-slot recovery with participant 2. |
| 5 · Regular pipeline and tests | `src/pipeline.c`, `tests/` | Implement the in-order policy behind the existing mode dispatch. Add timing and cross-mode tests as subsystems land. |
| 6 · GUI and build | `src/gui_win32.c`, `src/main.c`, `CMakeLists.txt` | Add settings and separate displays for all station and buffer banks, the FP registers, and the cache. Keep the GUI on the public snapshot API. |

The starter test checks the two-instruction trace, reset, one overlapping memory dependency, and one predictor redirect. It also checks that the parser reports an unsupported construct with the source line. The complete project loop in `examples/project_loop.asm` is the target integration fixture. It needs the remaining parser, scheduling, branch recovery, and timed memory work. Regular pipeline mode currently returns an explicit pending-implementation error.

Confirm the regular pipeline timing and whether held wrong-path entries count as issued with the TA before locking those tests.
