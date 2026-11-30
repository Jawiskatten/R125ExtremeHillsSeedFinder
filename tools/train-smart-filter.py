#!/usr/bin/env python3
"""Train and independently evaluate a shallow biome-only screening tree.

Inputs must be seed-disjoint CSV files produced by --collect.  The exported
model is intentionally small and is consumed directly by --smart-model.
"""

import argparse
import csv
import math
from pathlib import Path

import numpy as np
from sklearn.tree import DecisionTreeClassifier


FEATURES = [
    "eh_cells", "eh_chunks", "max_eh_cell_component",
    "max_eh_chunk_component", "eh_span_x", "eh_span_z", "boundary_edges",
    "neighbor_ocean", "neighbor_plains", "neighbor_desert", "neighbor_forest",
    "neighbor_taiga", "neighbor_river", "neighbor_edge", "neighbor_other",
]


def load(path: Path):
    with path.open(newline="", encoding="utf-8") as handle:
        rows = list(csv.DictReader(handle))
    if not rows:
        raise ValueError(f"{path} has no observations")
    seeds = np.asarray([int(r["seed"]) for r in rows], dtype=np.int64)
    x = np.asarray([[float(r[name]) for name in FEATURES] for r in rows], dtype=np.float64)
    sizes = np.asarray([int(r["max_island_blocks"]) for r in rows], dtype=np.int64)
    weights = np.asarray([float(r.get("sampling_weight", 1)) for r in rows], dtype=np.float64)
    return seeds, x, sizes, weights


def report(name, seeds, sizes, weights, scores, cutoff, target):
    accepted = scores >= cutoff
    weighted_acceptance = float(weights[accepted].sum() / weights.sum())
    print(f"{name}: rows={len(seeds)}, represented_seeds={weights.sum():.0f}, "
          f"weighted_accepted={weighted_acceptance:.3%}, weighted_rejected={1.0-weighted_acceptance:.3%}")
    for threshold in (1000, 5000, 10000, 20000):
        truth = sizes >= threshold
        positives = int(truth.sum())
        hits = int((truth & accepted).sum())
        recall = hits / positives if positives else math.nan
        print(f"  >= {threshold}: positives={positives}, hits={hits}, " +
              (f"recall={recall:.6f}" if positives else "recall=undefined"))
    large_miss_mask = (sizes >= 5000) & ~accepted
    if large_miss_mask.any():
        misses, lost = seeds[large_miss_mask], sizes[large_miss_mask]
        order = np.argsort(lost)[::-1]
        print("  every missed >=5K:", ", ".join(f"seed={int(misses[i])} size={int(lost[i])}" for i in order))
        print(f"  largest lost={int(lost.max())}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--train", required=True, type=Path)
    parser.add_argument("--validation", required=True, type=Path)
    parser.add_argument("--test", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--target", type=int, default=5000)
    parser.add_argument("--min-validation-recall", type=float, default=0.99)
    parser.add_argument("--max-depth", type=int, default=4)
    parser.add_argument("--min-leaf", type=int, default=20)
    args = parser.parse_args()

    train = load(args.train)
    validation = load(args.validation)
    test = load(args.test)
    sets = [set(part[0].tolist()) for part in (train, validation, test)]
    if sets[0] & sets[1] or sets[0] & sets[2] or sets[1] & sets[2]:
        raise SystemExit("train, validation, and test seed sets overlap")

    y_train = train[2] >= args.target
    if not y_train.any() or y_train.all():
        raise SystemExit("training data must contain both positive and negative labels")
    positive_weight = float(train[3][y_train].sum())
    negative_weight = float(train[3][~y_train].sum())
    total_weight = positive_weight + negative_weight
    balanced_weights = {False: total_weight / (2.0 * negative_weight),
                        True: total_weight / (2.0 * positive_weight)}
    model = DecisionTreeClassifier(
        max_depth=args.max_depth,
        min_samples_leaf=args.min_leaf,
        class_weight=balanced_weights,
        random_state=125,
    ).fit(train[1], y_train, sample_weight=train[3])

    validation_scores = model.predict_proba(validation[1])[:, 1]
    validation_truth = validation[2] >= args.target
    if not validation_truth.any():
        raise SystemExit("validation data has no positive examples; do not tune recall on an all-negative range")
    positive_scores = np.sort(validation_scores[validation_truth])
    allowed_misses = math.floor((1.0 - args.min_validation_recall) * len(positive_scores) + 1e-12)
    cutoff = float(positive_scores[min(allowed_misses, len(positive_scores) - 1)])

    print(f"features={','.join(FEATURES)}")
    print(f"target={args.target}, nodes={model.tree_.node_count}, cutoff={cutoff:.17g}")
    report("train", train[0], train[2], train[3], model.predict_proba(train[1])[:, 1], cutoff, args.target)
    report("validation", validation[0], validation[2], validation[3], validation_scores, cutoff, args.target)
    report("test", test[0], test[2], test[3], model.predict_proba(test[1])[:, 1], cutoff, args.target)

    tree = model.tree_
    with args.output.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle, lineterminator="\n")
        writer.writerow(["r125_biome_tree_v1", format(cutoff, ".17g")])
        for i in range(tree.node_count):
            left, right = int(tree.children_left[i]), int(tree.children_right[i])
            if left == right:  # sklearn leaf sentinel is -1/-1
                counts = tree.value[i][0]
                probability = float(counts[1] / counts.sum())
                writer.writerow([-1, 0, -1, -1, format(probability, ".17g")])
            else:
                writer.writerow([int(tree.feature[i]), format(float(tree.threshold[i]), ".17g"),
                                 left, right, 0])
    print(f"wrote {args.output}")


if __name__ == "__main__":
    main()
