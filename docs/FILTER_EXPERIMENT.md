# Filter experiment design

## What the saved runs actually tell us

The exhaustive run covered 80,000,000 seeds and externally reported 4,079
seeds with an island of at least 5,000 blocks. The checked-in CSV is only the
top-100 leaderboard; its last row is 19,576 blocks.

Two earlier disjoint leaderboards add useful information. `test-100k.csv`
covers seeds 5,000..104,999 and has a 606-block cutoff;
`top100-million-r2.csv` covers 105,000..1,104,999 and has a 3,516-block
cutoff. A threshold count is complete whenever it is above that file's cutoff.

| Target | Complete evidence | Frequency conclusion |
|---|---:|---|
| >=1K | 60 / 100K | Preliminary rate `6.0e-4`, or 1 per 1,667 seeds. The later leaderboards are truncated above 1K. |
| >=5K | 4 + 48 + 4,079 / 81.1M | Complete across all three disjoint ranges: rate `5.0937e-5`, or 1 per 19,632 seeds. The specified 80M interval alone remains 1 per 19,612.65. |
| >=10K | 1 + 9 / 1.1M | Preliminary rate `9.09e-6`, or 1 per 110,000 seeds. The 80M top-100 is truncated above 10K and cannot supply its count. |
| >=20K | 0 + 2 + 92 / 81.1M | Complete across all three ranges: rate `1.1591e-6`, or 1 per 862,766 seeds. |

Wilson 95% intervals are approximately `4.66e-4..7.72e-4` for the preliminary
>=1K estimate, `4.9407e-5..5.2514e-5` for >=5K,
`4.94e-6..1.674e-5` for the preliminary >=10K estimate, and
`9.472e-7..1.4183e-6` for >=20K. Counts in the overnight top-100 must not be
used as prevalence estimates below 19,576 blocks.

## Sample sizes

A validation set with 100 positive examples and zero misses only places a
rough 95% upper bound of 2.95% on the miss probability. About 299 independently
observed positives with zero misses are needed to put that upper bound below
1%. At the measured >=5K rate:

- 1.96M unbiased seeds contain 100 positives in expectation;
- 5.89M contain 300 in expectation;
- about 6.44M give a 95% chance of observing at least 299 positives under a
  Poisson approximation.

Use independent 6.5M-seed validation and 6.5M-seed test ranges for a serious
>=5K recall claim. A 2M range is useful for iteration, but not for claiming 99%
recall. At the >=20K rate, 6.5M seeds contain only 7.5 positives in expectation;
100 require about 87M seeds and 299 require about 260M in expectation. Report
>=20K results descriptively unless a much larger holdout is run.

The >=1K and >=10K estimates have only 60 and 10 observations respectively.
They are useful for planning, not final frequency claims. A fresh exact
1M-seed pilot with `MIN_BLOCKS=20` should tighten the >=1K estimate and obtain
roughly nine additional >=10K cases. The finder now prints seed counts for
>=1K, >=5K, >=10K, and >=20K directly, independent of leaderboard truncation.

Recommended split:

1. Training: an unbiased 2M+ seed range plus enriched known positives. Known
   positives can include the 4,079 >=5K seeds if their full list is recovered.
   Do not place any enriched seed in validation or test.
2. Validation: a fresh, contiguous 6.5M range, used for thresholds and model
   selection exactly once per candidate model family.
3. Test: another untouched 6.5M range, evaluated only after selection.
4. Positive stress test: keep the current top-100 entirely out of training.
   It gives 92 known >=20K cases, but it is selected and cannot measure
   rejection rate or prevalence.

Ranges should also be disjoint from the original interval
`1,105,000..81,104,999`. Seed-disjointness is enforced by the training tool.

## Collection economics and architecture

Exact labels still require complete surface replacement, caves, ravines, and
adaptive component resolution. That work cannot be skipped when constructing
ground truth. Collection is cheaper in two practical ways:

- biome geometry is extracted from the existing batched cubiomes result;
- optional density lattices are cached and reused by full chunk generation,
  instead of being regenerated.

For large datasets, `--collect-negative-rate 100` retains every discovered
positive and a deterministic 1-in-100 sample of negatives. Each negative row
gets `sampling_weight=100`; model evaluation uses it when calculating the
represented acceptance/rejection rate. This prevents multi-million-row
in-memory CSVs without discarding any positive labels.

The intended two-stage smart pipeline is:

1. cheap biome geometry;
2. exact FP64 density only for biome survivors;
3. full vanilla chunk generation and adaptive verification only for density
   survivors.

Both screens are heuristic. Exact mode bypasses them and remains the default.

## Bounded cost measurement

Workload: seeds 0..1,999, radius 2, minimum 20, four threads, profiled Release
build. All exact variants produced byte-identical leaderboards with 18 islands
and zero indeterminate components.

| Mode | Wall time | Seeds/s | Biome CPU | Perlin CPU |
|---|---:|---:|---:|---:|
| exact, no feature extraction | 1.89 s | 1,060 | 0.056 s | 4.230 s |
| exact + biome collection | 1.92 s | 1,041 | 0.079 s | 4.287 s |
| exact + reused density collection | 1.89 s | 1,056 | 0.077 s | 4.249 s |
| smart, density `positive_above_80 >= 1` | 1.79 s | 1,119 | 0.080 s | 4.202 s |

The density gate rejected 92 of 304 EH-bearing seeds, reduced generated chunks
from 4,937 to 4,167, and retained every result in this small range, including
seed 1,529's 2,090-block island. Its measured speedup was only about 5.6%.
This sample contains one >=1K island and no >=5K island, so it provides no
useful large-island recall evidence and the gate is not recommended for real
searches yet.
