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

## Follow-up: fused input transform (not retained)

Building the sparse indices while writing the transformed bytes preserved
the exact search results, but did not improve aggregate throughput against the
two-chain baseline. The first variant (masked compress-store) measured **-0.34%**
at depth 18 over eight rounds. The second (packed activation and full-width
index stores) measured **-0.11%** at depth 20 over four rounds. Neither replaced
the existing separate pass.

A fresh profile of the retained version used the same depths and sampler as
the original profile. Source: `8673a0d` plus local changes; source/build diff
fingerprint `e69de29bb2d1d6434b8b29ae775ad8c2e48c5391`.

| CPU sample group | Startpos, depth 22 | Kiwipete, depth 20 |
|---|---:|---:|
| Feature deltas and refresh | 27.3% (692) | 26.5% (656) |
| Accumulator updates | 22.9% (581) | 25.9% (641) |
| Inference, including first affine layer | 15.2% (385) | 14.8% (366) |
| First affine layer alone | 10.8% (275) | 11.0% (271) |
| **Worker samples** | **2,535** | **2,472** |

Feature deltas and accumulator updates now account for roughly half of sampled
search time. They are the next candidates to investigate.

## Follow-up: direct parent-to-child accumulator updates (not retained)

The candidate loaded each SIMD tile from the nearest evaluated ancestor, applied
the feature deltas, and stored directly to the child. This removed the separate
copy before a nonempty update. Empty deltas still copied the parent, and cache
refreshes still updated in place.

Strict A/B against the retained two-chain Release build on the same machine:

| Depth and rounds | Startpos | Kiwipete | Promotion | Overall |
|---|---:|---:|---:|---:|
| 18, eight rounds | 0.00% | +0.03% | +3.48% | +0.40% |
| 20, four rounds | -0.55% | +0.44% | +3.30% | +0.57% |

All 1,024 accumulator lanes matched full rebuilds, including with empty deltas.
All seven NNUE and engine tests passed; search scores, node counts, PVs, and best
moves were identical. The promotion position improved at both depths, but the
other two showed no consistent gain, so the existing copy-then-update path was
restored.

## Follow-up: feature-delta and refresh breakdown

Used the same Release flags, network, CPU-clock event, and depths as above,
with three alternating runs per position. Source: `8673a0d`; no local changes
to engine sources or build flags other than debug information. The symbol build
matched the ordinary Release build on all three benchmark positions at depth
18 (score, nodes, PV, and best move). Each worker sample was attributed once
using DWARF inline frames and source lines. Samples inside `changed_features`
without a usable source location or inline frame remain unassigned to a phase.
Accumulator weight updates are excluded from these feature groups.

| CPU sample group | Startpos, depth 22 | Kiwipete, depth 20 |
|---|---:|---:|
| Threat indexing and emission (shared by both paths) | 5.2% (391) | 4.7% (347) |
| Rayspace geometry and filtering | 3.6% (270) | 3.2% (238) |
| Bitboard threat fallback | 3.2% (241) | 2.7% (200) |
| Pawn-pair deltas | 4.0% (300) | 2.3% (168) |
| Piece-square deltas | 1.5% (113) | 1.4% (105) |
| Delta setup and return | 0.5% (40) | 0.6% (46) |
| Delta phase unresolved | 2.1% (154) | 1.8% (129) |
| **Feature deltas subtotal** | **20.2% (1,509)** | **16.8% (1,233)** |
| Full feature enumeration on refresh | 5.0% (375) | 7.7% (564) |
| Refresh membership and cache bookkeeping | 1.6% (117) | 3.3% (241) |
| **Refresh subtotal** | **6.6% (492)** | **10.9% (805)** |
| Snapshot construction | 1.4% (108) | 1.0% (70) |
| **Worker samples across three runs** | **7,472** | **7,355** |

Threat deltas alone account for **12.1%** of sampled Startpos CPU time and
**10.7%** on Kiwipete, excluding threat enumeration during refresh. Shared
indexing and emission are the largest resolved threat-delta component on both
positions. The next focused A/B candidate is to compute perspective-independent
threat metadata once per edge in `append_threat`, while preserving the distinct
orientation and deduplication rules for each perspective. Pawn-pair traversal is
a secondary candidate, especially on Startpos. Refresh is a larger target on
Kiwipete than on Startpos.

## Follow-up: shared threat-index metadata (retained)

Both candidates hoisted the perspective flips out of threat emission and shared
the piece-pair metadata across both perspectives. The first looked up both
bases in a table indexed by attacker and target pieces. The retained version
computes the common base and color offsets once per edge without an extra
table. Square orientation and deduplication are still perspective-specific;
full feature enumeration is unchanged.

Strict A/B against the same non-instrumented Release baseline:

| Variant | Depth and rounds | Startpos | Kiwipete | Promotion | Overall |
|---|---|---:|---:|---:|---:|
| Piece-pair lookup | 18, eight rounds | +1.01% | -1.83% | -0.21% | -1.17% |
| Piece-pair lookup | 20, four rounds | -0.34% | -0.45% | -0.71% | -0.46% |
| Shared arithmetic | 18, eight rounds | -0.31% | +1.35% | +1.06% | +1.03% |
| Shared arithmetic | 20, four rounds | +0.82% | +2.63% | +1.70% | +1.86% |

Both variants passed the NNUE and engine tests, including exact accumulator
lane comparisons. Search scores, node counts, PVs, and best moves matched in
every A/B run.

## Follow-up: changed-pawn traversal (retained)

Pawn-pair deltas now start at changed pawns in each snapshot. Unchanged pawns
remain eligible partners, but each processed changed pawn is removed from the
partner mask, so a pair with two changed endpoints is emitted only once.
The retained variant also reuses the perspective flips from threat emission.
Full feature enumeration is unchanged.

Strict A/B against the non-instrumented Release build with shared threat-index
arithmetic:

| Variant | Depth and rounds | Startpos | Kiwipete | Promotion | Overall |
|---|---|---:|---:|---:|---:|
| Traversal only | 18, eight rounds | +2.70% | -0.06% | -1.25% | +0.27% |
| Traversal only | 20, four rounds | +1.75% | +0.81% | -1.98% | +0.66% |
| Traversal and reused orientation | 18, eight rounds | +4.32% | +0.93% | +1.07% | +1.53% |
| Traversal and reused orientation | 20, four rounds | +0.71% | +1.65% | -0.74% | +0.94% |

Both variants matched the baseline's search scores, node counts, PVs, and
best moves. Accumulator lane checks also matched full rebuilds, including a
pawn-on-pawn capture checked in both directions. The retained variant improved
aggregate throughput at both depths, but not every individual position.

## Follow-up: single-perspective refresh enumeration (retained)

When exactly one perspective can be updated incrementally, the evaluator now
enumerates full features only for the other perspective. If both require a
refresh, a single shared traversal still builds both feature lists. The cache's
membership diff and accumulator math are unchanged.

Strict A/B against the non-instrumented Release build with changed-pawn
traversal and reused orientation:

| Depth and rounds | Startpos | Kiwipete | Promotion | Overall |
|---|---:|---:|---:|---:|
| 18, eight rounds | +0.92% | +1.71% | -2.05% | +1.14% |
| 20, four rounds | +1.47% | +0.68% | +2.59% | +1.26% |

Single-perspective enumeration returned the same feature indices in the same
order as dual-perspective enumeration for both sides on the Stockfish
reference positions. Search scores, node counts, PVs, and best moves matched
in every A/B run.
