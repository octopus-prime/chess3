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

## Follow-up: accumulator weight prefetch (not retained)

With the original 16-register tile, both candidates issued L1 prefetch hints
for the next same-sign weight-row pair while processing the current pair.
The first prefetched the first cache line per row in the current tile; the
second prefetched at offsets 0 and 256 within that 512-byte row segment.
The hints were issued only when another complete pair was available.

Strict A/B against the prefetch-free 16-register Release build after all three
feature optimizations below:

| Lines per row | Depth and rounds | Startpos | Kiwipete | Promotion | Overall |
|---|---|---:|---:|---:|---:|
| 1 | 18, eight rounds | +0.57% | +0.13% | +1.06% | +0.31% |
| 1 | 20, four rounds | -1.73% | -0.50% | +1.38% | -0.62% |
| 2 | 18, eight rounds | +1.91% | -0.31% | -0.57% | +0.04% |
| 2 | 20, four rounds | -0.30% | +0.22% | -1.46% | -0.23% |

Both variants passed NNUE and accumulator tests and matched search scores,
node counts, PVs and best moves. Neither produced a repeatable aggregate
improvement, so the prefetch-free kernel was restored.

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

## Follow-up: CPU profile after the three feature optimizations

Source: `67709d608f1babaefd6b88f4e680f88c115b34f7`, with no local engine or
build-system changes. The optimized Clang 22.1.8 symbol build matched the
ordinary Release build on all three benchmark positions at depth 18 (score,
nodes, PV and best move). Sampling repeated the earlier setup: three
alternating runs per position, `cpu-clock:u` at 499 Hz, DWARF stacks, search
worker only. Samples were counted once using inline frames and source lines.

| CPU sample group | Startpos, depth 22 | Kiwipete, depth 20 |
|---|---:|---:|
| Accumulator weight updates | 24.9% (1,763) | 27.3% (1,943) |
| Feature deltas | 17.2% (1,216) | 14.7% (1,048) |
| Full feature enumeration on refresh | 5.1% (362) | 8.3% (595) |
| Refresh membership and cache bookkeeping | 1.4% (98) | 2.5% (177) |
| Snapshot construction | 1.6% (114) | 1.3% (91) |
| First affine layer | 11.8% (838) | 11.1% (789) |
| Other inference | 4.8% (341) | 4.6% (325) |
| Other search/runtime | 33.1% (2,346) | 30.3% (2,162) |
| **Worker samples across three runs** | **7,078** | **7,130** |
| **Nodes per run** | **6,597,804** | **6,397,671** |

Pawn-pair delta work fell from 4.0% to 1.5% on Startpos and from 2.3% to
1.1% on Kiwipete. Total refresh share remained roughly unchanged (6.5% and
10.8%, excluding weight updates). These are relative CPU shares, not
isolated timings or substitutes for the strict Release A/B results.

The accumulator kernel is now the largest measured hotspot. Its same-sign
weight-row pair loop accounted for 1,541 of 1,763 update samples on Startpos
and 1,682 of 1,943 on Kiwipete (about 87% of update samples, or 22–24% of all
worker samples). Odd tails accounted for 126 and 149 update samples;
setup/load/store for 64 and 80; 32 in each position were not assigned to a
phase. By caller, incremental updates accounted for 1,451 and 1,333 samples,
and refresh updates for 312 and 610, respectively. The next A/B should target
the row-pair loop itself, for example by varying the register tile size while
keeping the weight layout and wrapping arithmetic unchanged.

## Follow-up: accumulator register tile size (not retained)

The AVX-512 update kernel normally processes 1,024 lanes in two 16-register
tiles. The candidates instead used four 8-register tiles or one 32-register
tile, changing only the tile size. The weight layout and wrapping arithmetic
were unchanged.

Strict A/B against the current 16-register Release build:

| Registers | Depth and rounds | Startpos | Kiwipete | Promotion | Overall |
|---|---|---:|---:|---:|---:|
| 8 | 18, eight rounds | +0.52% | +0.70% | +1.51% | +0.76% |
| 8 | 20, four rounds | -0.54% | +1.86% | -2.81% | +0.27% |
| 32 | 18, eight rounds | -10.18% | -11.93% | -12.46% | -11.69% |

Both candidates passed exact NNUE and accumulator tests and matched search
scores, node counts, PVs and best moves. In the disassembled Clang 22.1.8
update function, 8, 16, and 32 registers yielded 0, 9, and 306 vector
instructions with stack-pointer memory operands, respectively. These are
static instruction counts, not measured execution counts. The 32-register
build was consistently slower; the 8-register build had small aggregate
gains but regressed on two positions at depth 20. The 16-register kernel was
restored.

## Follow-up: accumulator kernel microbenchmark

The harness linked the unmodified Release NNUE library from `67709d6` and
loaded the default network on the Ryzen 7 9800X3D under WSL2. It called
`nnue_t::update()` on one aligned accumulator, pinned to logical CPU 4.
Each update used either 2 removals and 2 additions or 8 removals and 8 additions,
with no odd tails. Only the pool of eligible weight rows was varied. The
deterministic trace drew distinct indices uniformly per update from the first
N rows of the feature layer (`std::mt19937`, seed `435123`). The row pools
below show nominal weight bytes; the streamed index trace was additional.

For each case, one untimed warm-up pass preceded 262,144 timed updates. The
table reports medians of five shuffled repeats. Linux PMU counters measured
only the update loop, grouped without multiplexing. Each case checked a
paired update against separate single-row updates and produced the same
accumulator digest in all repeats.

| Weight-row pool | 4 rows: ns / update | 4 rows: cycles / update | 4 rows: cache misses / update | 16 rows: ns / update | 16 rows: cycles / update | 16 rows: cache misses / update |
|---|---:|---:|---:|---:|---:|---:|
| 16 KiB | 16.1 | 82 | <0.1 | 46.3 | 240 | <0.1 |
| 256 KiB | 23.2 | 120 | <0.1 | 71.0 | 365 | <0.1 |
| 8 MiB | 48.0 | 243 | 55.4 | 156.6 | 805 | 189.9 |
| 64 MiB | 83.0 | 428 | 63.1 | 267.8 | 1,381 | 225.2 |
| 128.9 MiB (full layer) | 158.7 | 818 | 64.5 | 518.3 | 2,663 | 239.5 |

Retired instructions stayed at 429 and 1,281 per update, respectively. With
the full weight pool, median latency rose **9.9x** and **11.2x** over the
16-KiB pool despite the same instruction count. This shows strong sensitivity
to locality under random access. The hot case still includes loads and stores;
the excess cycles are not a direct measurement of DRAM latency. The generic
`cache-misses` event does not distinguish cache levels or TLB effects.

These are synthetic kernel measurements, not search timings: actual search
reuses features, varies delta sizes, and visits different accumulators. Before
redesigning the kernel or weight layout, measure the weight-row reuse and
delta sizes of real `startpos` and Kiwipete updates.

## Follow-up: accumulator weight-row trace from search

Source: `67709d6`, default network. A temporary Release build recorded the
removed and added feature IDs for every call to the accumulator update
kernel, including empty calls and cache refreshes. The traced searches matched
the ordinary Release build exactly at Startpos depth 22 and Kiwipete depth 20
(score, nodes, PV and best move). No NPS comparison used the trace build.

| Update statistic | Startpos, depth 22 | Kiwipete, depth 20 |
|---|---:|---:|
| Calls (empty calls) | 10,524,810 (381,797) | 10,072,070 (229,441) |
| Requested rows | 159,278,098 | 138,229,107 |
| Distinct weight rows touched | 32,925 | 60,377 |
| Mean rows per nonempty update | 15.7 | 14.0 |
| Median / p90 / p99 rows per nonempty update | 13 / 27 / 69 | 11 / 24 / 70 |
| Median update size, weighted by row requests | 17 | 16 |
| Rows in same-sign pairs | 93.7% | 92.7% |

No update requested the same row for both subtraction and addition.
An offline pass counted distinct intervening row IDs for each repeat use, in
the kernel's first-tile row order. The median reuse distance was **137** rows
on Startpos and **199** on Kiwipete; p90 was **853** and **1,606**. First
touches were excluded from percentiles but counted as misses in the table.
The analyzer matched an independent brute-force LRU implementation on a
deterministic test trace.

| Idealized fully associative cache, weights only | Startpos hit rate | Kiwipete hit rate |
|---|---:|---:|
| 16 rows (16 KiB) | 1.8% | 1.9% |
| 48 rows (48 KiB) | 17.1% | 16.3% |
| 256 rows (256 KiB) | 66.3% | 55.6% |
| 1,024 rows (1 MiB) | 92.0% | 84.6% |
| 8,192 rows (8 MiB) | 99.6% | 98.1% |

The model counts one reference per requested 1-KiB row, not two separate
512-byte tile passes. Its hit rates are not hardware measurements: they omit
cache associativity, other search data, TLB activity, and hardware prefetch.
Search has far more reuse than the full-table random microbenchmark, but the
16-KiB case is also unrepresentative. The 16-row/update case is a useful
center for subsequent kernel tests; a replay of real row sequences would
preserve the locality and the long tail of update sizes.

The session preserves gzip-compressed replay excerpts with 262,144 consecutive
updates per position, starting at call 5,250,000 for Startpos and 5,000,000 for
Kiwipete (zero-based). Each little-endian record contains `uint16` removal and
addition counts, then that many `uint32` feature IDs, removals first. The
excerpts are from the middle of these runs, not a random sample of all depths.

## Follow-up: real-trace replay and two-pair loop unrolling (not retained)

The replay driver links the Release NNUE, Core, and Types libraries and calls
the update kernel in trace order, with the original removal/addition sizes
and feature IDs. It reuses one aligned accumulator, checks the digest of all
lanes at every 1,024th update outside the timed replay, and excludes trace
parsing and network loading. The driver accepts one decompressed replay file.
Build it with the module map and Release flags used by the NNUE test target and
run it from `src/` so the default network path resolves.

The candidate asked Clang 22.1.8 to unroll the outer same-sign row-pair loop
by two, without otherwise changing the kernel. On logical CPU 4, runs
alternated baseline and candidate order over eight process pairs per
position. Each process did two warm-ups and three timed passes.

| Replay | Baseline ns / update | Unrolled ns / update | Median paired throughput change |
|---|---:|---:|---:|
| Startpos | 93.18 | 101.27 | -8.96% |
| Kiwipete | 103.05 | 109.95 | -4.76% |

The update function grew from 2,383 to 4,473 bytes and its static count of
vector instructions with stack-pointer memory operands rose from 9 to 20.
All replay checkpoint digests and NNUE tests matched. The strict depth-18
search A/B over eight rounds matched scores, node counts, PVs and best moves,
with throughput changes of -2.40% on Startpos, +0.28% on Kiwipete, -0.07% on
the promotion position, and -0.22% overall. The replay exposed a clear kernel
regression, but its magnitude and per-position direction do not reliably
predict full search, which also visits different accumulator frames. The
unrolled kernel was not retained.

## Follow-up: native accumulator weight layout (not retained)

Both candidates kept feature weights in file order in memory and loaded each
32-byte segment with sign extension to 32 `int16` lanes (`vpmovsxbw`). The
paired variant kept the same-sign pairs and mixed-sign tail; the single-row
variant applied each row directly and had no odd-tail path. Both kept the
16-register tile, network file format, and wrapping accumulator arithmetic.

The same CPU-pinned real-trace replay protocol gave these median paired
throughput changes versus the permuted-layout baseline:

| Variant | Startpos replay | Kiwipete replay |
|---|---:|---:|
| Native layout, paired rows | -9.84% | -8.53% |
| Native layout, single rows | -7.54% | -8.27% |

Strict Release search A/B at depth 18 over eight rounds per variant:

| Variant | Startpos | Kiwipete | Promotion | Overall |
|---|---:|---:|---:|---:|
| Native layout, paired rows | -2.90% | -0.52% | -1.80% | -1.08% |
| Native layout, single rows | -1.18% | -1.30% | -2.76% | -1.45% |

Both variants matched the replay checkpoint digests, exact NNUE tests, and
search scores, node counts, PVs and best moves. Clang 22.1.8 folded the loads
into memory-operand `vpmovsxbw` instructions. Neither variant used vector
instructions with stack-pointer memory operands, yet both were slower.
The load-time permutation and `maddubs` kernel were restored.

## Follow-up: bitboard stack selection (not retained)

Inspired by [official-stockfish/Stockfish#7474](https://github.com/official-stockfish/Stockfish/pull/7474),
the candidate computed the pawn layout by counting empty board halves and
tested for two officers per side by clearing the lowest set bit instead of
counting officers. Both Release builds used `nn-010925df405f.nnue`. The strict
depth-18 search A/B ran eight alternating rounds pinned to logical CPU 4.

| Startpos | Kiwipete | Promotion | Overall |
|---:|---:|---:|---:|
| -0.29% | -1.32% | -1.67% | -1.18% |

All NNUE and engine tests passed, and search scores, node counts, PVs and best
moves matched. The existing stack selection was kept.

## Follow-up: two-move sort fast path (not retained)

The candidate replaced the SIMD sorter for exactly two moves with a scalar
comparison and swap, preserving ties. The strict depth-18 A/B used the same
network and eight alternating rounds pinned to logical CPU 4.

| Startpos | Kiwipete | Promotion | Overall |
|---:|---:|---:|---:|
| -0.57% | -0.17% | -0.26% | -0.25% |

All NNUE and engine tests passed, including the stable sort regression. Search
scores, node counts, PVs and best moves matched. The measured result showed no
throughput gain, so the existing sort was kept.

## Follow-up: two-square threat contact slots (retained)

Inspired by [Stockfish PR #7505](https://github.com/official-stockfish/Stockfish/pull/7505),
the two-square Rayspace path packs one knight slot and one nearest ray contact
per direction for each changed square in each snapshot. It filters the four
groups together without moving feature generation into move execution or adding
Stockfish's reciprocal-attack lookup tables. The NNUE indexer, prefetch policy,
single-square path and bitboard fallback are unchanged.

Strict A/B used `nn-36f9fbc7c134.nnue` on both sides, pinned to logical CPU 4
on a Ryzen 7 9800X3D. The first packing variant extracted adjacency separately
for each group and did not consistently improve depth 18. Tagging adjacent
contacts in the packed square IDs yielded the following aggregate gains:

| Variant | Depth 18, eight rounds | Depth 20, four rounds |
|---|---:|---:|
| Initial packing | -0.22% | +1.33% |
| Tagged slots, first run | +0.93% | +1.16% |
| Tagged slots, final run | +1.87% | +1.16% |

Search scores, node counts, PVs and best moves matched throughout. All 11 tests
passed on the final variant, including exact accumulator comparisons for a
reciprocal rook capture and its reverse delta.

## Follow-up: biased-weight common pair kernel (not retained)

Inspired by [Stockfish PR #7525](https://github.com/official-stockfish/Stockfish/pull/7525),
the candidate biased the in-memory weights by 128 at load time and staged
row addresses inside the update kernel. One `maddubs` loop handled all sign
pairs, with a biased zero row for odd counts and one offset correction per
accumulator lane. Feature IDs, prefetching and cache refresh were unchanged.

On logical CPU 4 of the Ryzen 7 9800X3D, both 262,144-update replays matched
checkpoint digests. Median paired kernel throughput changed by +0.13% on
Startpos and +2.92% on Kiwipete (eight alternating process pairs per trace).
All 11 tests passed, including an odd row list filled to its padding limit.

Strict search A/B against `f0274e8`, pinned to the same CPU with
`nn-36f9fbc7c134.nnue` on both sides:

| Run | Depth 18, eight rounds | Depth 20, four rounds |
|---|---:|---:|
| Initial | +2.80% | +2.55% |
| Repeat 1 | -0.82% | -0.13% |
| Repeat 2 | -1.01% | -0.83% |

Search scores, node counts, PVs and best moves matched throughout. The
positive first result did not repeat, so the existing kernel was restored.

## Follow-up: transposition table probes and NNUE snapshots

Two transposition-table experiments kept the existing bucket assignments and
replacement policy: exact reciprocal multiplication in place of runtime
modulo, and an AVX2 lookup of six packed keys in one cache-line bucket.
Neither improved throughput at both depths, so neither was retained.

The retained NNUE change copies the position's existing piece array and
piece-type bitboards into each snapshot, rather than rebuilding them by
walking the occupied squares. Snapshot lifetime and feature updates are
unchanged.

Strict A/B used the same Release baseline (`f1cd5c2`) and network
(`nn-36f9fbc7c134.nnue`) on logical CPU 4 of a Ryzen 7 9800X3D:

| Candidate | Depth 18, eight rounds | Depth 20, four rounds |
|---|---:|---:|
| Exact reciprocal bucket index | -1.27% | +0.37% |
| SIMD transposition-table probe | -0.52% | -0.36% |
| Direct snapshot copy | +1.79% | +2.44% |
| Direct snapshot copy, repeat | +3.36% | +2.62% |

The snapshot improved throughput on Startpos, Kiwipete and the promotion
position at both depths in both runs. All 11 tests passed, and all candidates
matched the baseline's scores, node counts, PVs and best moves.

## Follow-up: PSQ setup, reduction logs and NNUE inference (not retained)

Each candidate was benchmarked independently against Release `fffdd77` with
the same network, on logical CPU 4 of the Ryzen 7 9800X3D:

| Candidate | Depth 18, eight rounds | Depth 20, four rounds |
|---|---:|---:|
| Reuse king orientation and piece-square bucket base across features | +1.42% | +0.65% |
| Reuse piece-square setup, repeat | -0.39% | -0.42% |
| Cache logarithms in the late-move reduction formula | +1.08% | -0.57% |
| Clamp before squaring to use 32-bit SIMD NNUE activation | -0.42% | +0.09% |
| Branchless second affine layer with two independent sums | +0.28% | -1.15% |

All candidates passed the 11 tests and matched baseline scores, nodes, PVs
and best moves. None showed a repeatable gain at both depths.

## Current search-worker profile — 2026-12-27

Source `fffdd77`, clean engine sources, `nn-36f9fbc7c134.nnue`, and Clang
22.1.8 with `-O3 -g -DNDEBUG -march=native` and ThinLTO. Ran on logical CPU
4 of the Ryzen 7 9800X3D. Captured three alternating runs per position with
`perf record -e cpu-clock:u -F 499 --call-graph dwarf,8192`. Counted only
worker samples with a search frame, assigning each once to the nearest
recognized inline frame or source region. The profiled searches matched the
ordinary Release binary's scores, node counts, PVs and best moves at the
measured depths. These are sampled CPU shares, not throughput measurements.

| Exclusive CPU sample group | Startpos, depth 22 | Kiwipete, depth 20 |
|---|---:|---:|
| Accumulator update | 23.0% (2,064) | 23.5% (1,431) |
| Feature deltas, including weight prefetch | 18.5% (1,662) | 15.8% (962) |
| First affine layer | 11.4% (1,020) | 12.7% (770) |
| Search transposition table | 8.3% (748) | 10.1% (615) |
| SEE and move ordering | 7.2% (647) | 6.7% (407) |
| Full feature enumeration on refresh | 6.0% (541) | 8.4% (511) |
| Other inference | 5.2% (471) | 4.4% (268) |
| Evaluator overhead and static-eval cache | 4.5% (400) | 4.0% (243) |
| Move generation | 3.4% (304) | 2.8% (169) |
| Move execution and repetition | 3.2% (287) | 3.3% (203) |
| Check prediction | 2.6% (237) | 1.6% (96) |
| Refresh bookkeeping | 1.9% (174) | 2.5% (150) |
| Snapshot construction | 0.09% (8) | 0.25% (15) |
| Other search | 4.6% (413) | 3.9% (240) |
| **Search-worker samples** | **8,976** | **6,080** |
| **Nodes per run** | **8,775,401** | **5,854,297** |

The same-sign row-pair loop remains the largest individual hotspot
(1,782 / 1,211 samples, about 20% of search CPU on both positions). Snapshot
construction now accounts for fewer than 0.3% of samples on either position.
That share is not a direct before/after speed comparison.

Full refresh is a separate target from incremental deltas: approximately
92% of full-enumeration samples are attributed to the single-perspective
path (499 of 541 / 469 of 511), and threat traversal and indexing account
for at least half of full-enumeration samples (277 / 299). A focused next
A/B is to mask out target piece types that cannot produce a threat feature
before visiting the target squares. These pieces must still block slider
rays; filter the attack result, not the occupancy passed to attack generation.

## Follow-up: threat target masks for single-perspective refresh (retained)

The single-perspective feature loop now builds target masks from the existing
threat mapping and piece-type bitboards. The attack generator still sees the
complete board occupancy, but only eligible targets are visited. The
two-perspective and incremental paths are unchanged.

Strict Release A/B against `fffdd77`, with the same network on both sides
and both binaries pinned to logical CPU 4:

| Run | Depth 18, eight rounds | Depth 20, four rounds |
|---|---:|---:|
| Initial | +1.41% | +1.12% |
| Repeat | +2.77% | +1.84% |

All three benchmark positions sped up at both depths in both runs. Scores,
node counts, PVs and best moves matched. All 11 tests passed, including exact
feature comparisons between single- and two-perspective enumeration.

## Follow-up: near-root quiet history (not retained)

The candidate kept one extra piece/destination history for each of plies 1–3,
reset at the start of each search. Quiet cutoffs trained it with the normal
gravity bonus and malus. Half of its value was added only for quiet ordering;
the TT and tactical phases, pruning scores and LMR formula were unchanged.

Fixed-depth A/B used the first 36 positions from Stockfish `081a29c1`'s
default benchmark (before the synthetic high-threat positions), alternating
engine order on logical CPU 4. Time was inferred from the final UCI node and
NPS reports. Baseline was Chess3 `0b55f55`; both builds used the same net.

| Depth | Total nodes | Total time | Median per-position time | Changed best moves |
|---|---:|---:|---:|---:|
| 14 | -10.94% | -9.90% | +3.71% | 3 of 36 |
| 17 | -7.65% | -6.84% | -1.15% | 2 of 36 |

A color-reversed match on `LowDraw1000.pgn` at `2+0.02` (80 opening pairs,
seed `20261018`, six concurrent games) returned 21 wins, 32 losses and
107 draws for the candidate: 46.56%, or -23.92 ± 24.79 Elo as reported by
fastchess with the sign oriented toward the candidate. The interval includes
zero. All 11 tests passed, but the faster aggregate fixed-depth search did not
translate into a positive match result, so the change was not retained.

## Follow-up: tactical move classification

The first candidate marked quiet moves internally to avoid classifying them
again during partitioning, preserving the packed SIMD sort layout and emitted
scores. It also reused the search loop's classification at cutoffs. It did
not improve the depth-20 runs and was reverted.

The retained candidate instead checks whether the destination is an en
passant square before reading the piece on the source square. Promotions
and ordinary captures still short-circuit first. No move ordering changed.

Strict Release A/B used the same net and logical CPU 4, with eight rounds
at depth 18 and four at depth 20. Both candidates matched scores, nodes,
PVs and best moves in every run.

| Candidate | Depth 18 NPS | Depth 20 NPS |
|---|---:|---:|
| Quiet marker | +1.74% / +1.35% | -0.48% / -0.13% |
| En passant square first | +0.90% / +0.91% | +1.03% / +1.08% |

## Follow-up: aspiration windows (adaptive variant reverted)

A temporary trace recorded each root attempt's bounds, score and nodes
using Chess3 `958f4fe` and the first 36 positions of Stockfish `081a29c1`'s
default benchmark. At depth 20 the traced build matched the baseline at
every completed depth (score, nodes, PV and best move).

Of 576 narrow-window iterations (depths 5–20), 273 (47.4%) retried at least
once: 173 fail-low attempts and 269 fail-high attempts. Failed attempts
visited 20.07 million nodes (26.1% of all search nodes). That is not a
potential saving of 26.1%: earlier attempts populate the TT and histories
for later ones. The previous iteration's absolute score change predicted
retry frequency, but not high node cost. For changes below 25, from 25–49,
from 50–99, and of at least 100 (internal score units), retry rates were
33.5%, 45.1%, 63.8%, and 68.1%, respectively. Several of the most expensive
failures followed no score change at all.

The adaptive candidate adds half of the preceding score change to the
initial half-window (`25 + 2 * depth`) when the absolute change is at least
50 and the previous score is not decisive. The addition is capped at the
original half-window. The wide candidate doubles the starting half-window
unconditionally. Full-window cases and the widening rule after a failure
stay unchanged in both candidates.

Same-network A/B on the same 36 positions used logical CPU 4 and alternated
engine order. Time was inferred from the final UCI node and NPS reports.

| Candidate | Depth | Total nodes | Total time | Median per-position time | Faster positions | Changed best moves |
|---|---:|---:|---:|---:|---:|---:|
| Adaptive | 17 | -4.46% | -5.10% | -5.20% | 25 of 36 | 0 |
| Adaptive | 20 | -8.53% | -9.28% | -7.58% | 26 of 36 | 1 |
| Double width | 17 | -2.90% | -1.48% | -4.34% | 20 of 36 | 3 |
| Double width | 20 | -6.74% | -6.05% | -7.28% | 24 of 36 | 4 |

Only the adaptive candidate advanced to equal-time matches. The first,
at `2+0.02` with `LowDraw1000.pgn` (80 color-reversed opening pairs,
seed `20261227`, concurrency six), yielded 25 wins, 18 losses and 117 draws
for the candidate: 52.19%, or +15.21 ± 27.15 Elo. The result is oriented
from the candidate's perspective and the game counts were checked against
the PGN.

The second match, at `3+0.03` with seed `20261228` (otherwise identical
settings), yielded 20 wins, 22 losses and 118 draws for the candidate:
49.38%, or -4.34 ± 22.54 Elo, again checked against the PGN. Both intervals
include zero. Across both time controls, the candidate scored 50.78%
(45 wins, 40 losses and 235 draws). The adaptive variant was initially merged for
its fixed-depth time savings, not on the basis of a confirmed Elo gain.
The unconditional double-width variant was not retained.

A final A/B of the adaptive build reproduced the node reductions and
measured 5.22% and 8.97% less total time at depths 17 and 20, respectively.
All 11 tests passed. The adaptive variant was later reverted, restoring the
original depth-based initial half-window.

## Follow-up: move-generation shortcuts (not retained)

At depth 20 with `CHESS_MOVEGEN_STATS`, the recorded TT-move cutoffs
(out of check only) were 74,000 of 539,317 full lists in Startpos, 52,855
of 780,115 in Kiwipete, and 26,739 of 571,038 in Promotion. Null-move
cutoffs accounted for another 9.2%, 6.5%, and 4.1%, respectively. These
are cutoff frequencies, not expected speedups: moving the TT move before
full generation would add a standalone legality check, and null-move
pruning currently requires more than eight legal moves.

Two smaller alternatives were tested independently against `0627b9e`.
The first enumerated only enemy sliders aligned with the king and tested
for exactly one friendly piece between them, replacing the eight separate
ray scans. The second skipped building the opponent attack map when no
destination in the current move filter was adjacent to the king.

Strict Release A/B on logical CPU 4 used the same net, eight rounds at
depth 18 and four at depth 20. Scores, nodes, PVs and best moves matched,
and all 11 tests passed for both candidates.

| Candidate | Depth 18 NPS | Depth 20 NPS |
|---|---:|---:|
| Aligned slider scan | -0.11% / +0.23% | -0.21% / -1.07% |
| Skip unneeded king attack map | -1.27% / -0.07% | -0.22% / -1.54% |

Neither shortcut produced a repeatable gain, so both were reverted.

## Follow-up: removing hard quiet-history pruning

Compared with `3e94c46`, the candidate removes only the condition that
skipped quiet moves below `-2048 * depth` in combined history at depths
1–3. Quiet ordering, history updates, LMR, the quiet move-count limit,
futility margins, and SEE pruning are unchanged.

At `2+0.02` with `LowDraw1000.pgn` (80 color-reversed opening pairs,
seed `20261229`, concurrency six), the candidate scored 29 wins, 26 losses,
and 105 draws: 50.94%, or +6.52 ± 22.92 Elo. The counts were checked against
the PGN. The interval includes zero; this is not a confirmed Elo gain.
All 11 tests passed.

## Follow-up: same-slot accumulator reuse (not pursued)

To assess [Stockfish's same-slot reuse idea](https://github.com/official-stockfish/Stockfish/pull/7533),
a temporary probe recorded the last position key for which each stack slot
built its accumulators. It counted matching keys only when the evaluator
was about to rebuild the slot, after the search's existing static-eval cache
lookup. The probe did not reuse accumulators or change the search.

On the first 36 default benchmark positions from Stockfish `081a29c1`,
at depth 20 with Chess3 `eb45c69` on logical CPU 4, the evaluator built
56,324,005 slots in 56,324,287 calls. Only 240 builds (0.00043%, about one
in 235,000) matched the last key in the same slot. Scores, node counts,
PVs and best moves matched the uninstrumented binary at every depth.
This tests the proposed single-slot reuse on top of the existing eval
cache, not reuse across slots. No cache was added.

## Follow-up: dual-perspective incremental row traffic

To assess [Stockfish's weight-row layout](https://github.com/official-stockfish/Stockfish/pull/7534),
a temporary probe counted compatible perspectives for each accumulator frame
build after the eval-cache lookup. It also counted the added and removed row
references in incremental deltas, excluding refresh traffic. This used the
same 36 positions, depth 20, baseline `eb45c69`, and logical CPU 4 as the
same-slot probe. Scores, nodes, PVs and best moves again matched the
uninstrumented baseline at every depth.

| Incremental perspectives | Frame builds | Share |
|---|---:|---:|
| Neither (both refresh) | 1,199,337 | 2.13% |
| One | 13,385,576 | 23.77% |
| Both | 41,739,092 | 74.11% |

Both perspectives had nonempty deltas in 40,210,944 frame builds (71.39%
of all builds). In the median position, 67.79% of builds were compatible
on both sides.

| Incremental rows | One compatible perspective | Both compatible | Share in both-compatible builds |
|---|---:|---:|---:|
| Threats | 79,395,399 | 545,572,382 | 87.30% |
| Pawn pairs | 19,068,135 | 162,768,720 | 89.51% |
| Piece-square | 56,497,492 | 220,227,590 | 79.58% |

Dual-compatible builds accounted for 87.80% of incremental threat and
pawn-pair row references. This measures opportunity, not whether individual
rows can be paired, how often adjacent rows would be reused, or hardware
cache behavior. No row layout was changed.

## Follow-up: threat-only weight row grouping (not retained)

The prototype grouped threat rows for both perspectives and both file
orientations at load time. The network file, external feature IDs, pawn-pair
and piece-square row order, and SIMD kernel arithmetic were unchanged. A
feature-ID-to-row table was used in prefetch and accumulator updates. The
control used the same executable with that table set to the identity
permutation, so the two layouts shared the same hot-path machine code.

Strict Release A/B against `eb45c69` on logical CPU 4 used the same net,
with eight rounds at depth 18 and four at depth 20. Scores, nodes, PVs and
best moves matched in every comparison; all 11 tests passed for the
prototype.

| Comparison | Depth 18 NPS | Depth 20 NPS |
|---|---:|---:|
| Baseline to grouped rows (initial) | -1.25% | -2.92% |
| Baseline to identity control | -3.92% | -4.47% |
| Identity control to grouped rows (same binary) | +1.44% | +1.88% |
| Baseline to grouped rows (controlled build) | -3.05% | -2.68% |

Grouping helped relative to the identity control, but did not recover
the cost of indirection. This did not test Stockfish's direct row-number
calculation or shared delta emission. The original layout was restored.

## Follow-up: direct threat row numbers (retained)

The new layout groups the four rank/file reflections of a knight, bishop,
rook, or queen threat for each target type and color combination. Rank
reflection complements both colors. Pawn threats keep their per-attacker-color
ordering, and pawn pairs and piece-square rows keep their original indices.
The loader verifies that the threat permutation is bijective. Refresh and
incremental evaluation emit physical row numbers directly, with no row
translation in the search's SIMD kernel. Canonical feature IDs and network
format are unchanged.

The first direct implementation retained some redundant threat metadata work
in the delta path. The retained revision validates the threat and computes its
shared color/target offset once before the perspective loop. Strict Release A/B
against `eb45c69` on logical CPU 4 used the same net, with eight rounds at
depth 18 and four at depth 20. Scores, nodes, PVs and best moves matched.

| Candidate | Depth 18 NPS | Depth 20 NPS |
|---|---:|---:|
| Initial direct row calculation | -0.91% / -0.04% | -0.87% / -0.39% |
| Shared offset and validation | +1.79% / +0.55% | +1.86% / +2.48% |
