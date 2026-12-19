# Search CPU profile — 2026-12-19

This is the baseline before further NNUE optimizations. It includes Rayspace
and Reverse Futility before full move generation, but not DirtyPiece.

## Setup

- AMD Ryzen 7 9800X3D, Linux under WSL2 (kernel 6.6.87.2), Clang 22.1.8.
- `-O3 -g -DNDEBUG`, `-march=native`, ThinLTO. Movegen diagnostic counters off.
- NNUE: `nn-f12a5c2e781c.nnue`.
- Source: `8ce29a9ee366f6f087bfaa2a3ceee676c68d9285` plus local changes.
  At measurement time, `git diff --binary HEAD -- CMakeLists.txt src | git hash-object --stdin`
  returned `d8e854134bc16f5abe41c4a12ddff6c5c1a07990`.
- `perf record -e cpu-clock:u -F 499 --call-graph dwarf,8192`.
  Counted search-worker samples only, excluding main-thread startup. Each
  sample was assigned once, to the nearest recognized frame in the call stack.
  The raw captures were temporary and are no longer available.

The positions are `startpos` and `kiwipete` from
[benchmark_search.py](../scripts/benchmark_search.py). The symbol build matched
the normal Release build on all three script positions at depth 18 (score,
nodes, PV and best move).

## Results

| CPU sample group | Startpos, depth 22 | Kiwipete, depth 20 |
|---|---:|---:|
| NNUE feature deltas and refresh | 26.3% (668) | 26.1% (660) |
| NNUE accumulator updates | 22.4% (570) | 23.6% (597) |
| NNUE inference | 20.2% (512) | 20.3% (514) |
| Transposition-table search probe/store | 7.6% (192) | 8.1% (206) |
| SEE and move ordering | 6.5% (165) | 6.1% (154) |
| NNUE evaluator overhead and eval cache | 5.5% (140) | 4.8% (121) |
| Other search/runtime | 4.4% (112) | 3.6% (92) |
| Do/undo moves | 2.8% (72) | 3.2% (80) |
| Move generation and legal-move existence probe | 2.2% (56) | 2.3% (57) |
| Check prediction | 2.1% (53) | 1.9% (49) |
| **Worker samples** | **2,540** | **2,530** |
| **Nodes** | **6,597,804** | **6,397,671** |

These are approximate shares for the sampled workloads, not a comparison
against Stockfish. Do not use the profiled runs as NPS benchmarks.

## Follow-up: first affine layer

The first affine layer in [nnue.cpp](../src/nnue/nnue.cpp) accounted for
**415 / 2,540** samples on Startpos and **414 / 2,530** on Kiwipete
(about **16%** of search CPU time in both). It visits nonzero four-byte
input groups and uses two running AVX-512 VNNI sums for the 32 outputs.

The first experiment interleaved two independent VNNI sums while still walking
the masks one at a time. It was **0.85% slower** overall at depth 18.
The retained version first compacts the nonzero indices with AVX-512, then
processes them in pairs into independent sums and reduces at the end.
On the same machine, [benchmark_search.py](../scripts/benchmark_search.py)
measured the following gains with non-instrumented Release builds:

| Depth and rounds | Startpos | Kiwipete | Promotion | Overall |
|---|---:|---:|---:|---:|
| 18, eight rounds | +5.94% | +7.47% | +4.55% | +6.87% |
| 20, four rounds | +8.71% | +6.84% | +5.98% | +7.33% |

Reference evaluations, search scores, node counts, PVs and best moves were
identical. This table measures search throughput, not the layer in isolation.
