#!/usr/bin/env python3
"""Check the statistics of scripts/ttstats.py against their definitions rather than against another library.

* the exact Mann-Whitney p-value against an enumeration of every split of the pooled sample;
* the normal approximation with ties against the exact permutation distribution of the midrank sum;
* van Elteren's statistic: with one stratum it equals the rank-sum score, and with several strata its
  sign and size follow an enumeration of the weighted statistic's permutation distribution;
* Vargha-Delaney A, Holm's adjustment, Fisher's exact test and mean ranks against hand-computable values;
* the chi-squared survival function against tabulated critical values;
* Friedman's statistic against its closed form without ties;
* the geometric-mean ratio and the bootstrap interval (deterministic for a fixed seed).

    python3 scripts/check_stats.py

Standard library only; exits non-zero on the first failure.
"""
import itertools
import math
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ttstats as T  # noqa: E402

failures = 0


def ok(cond, what):
    global failures
    print("  %s  %s" % ("PASS" if cond else "FAIL", what))
    if not cond:
        failures += 1


def perm_p_rank_sum(xs, ys):
    """Two-sided permutation p of the midrank sum of x: every split of the pooled sample, counted."""
    pool = list(xs) + list(ys)
    r = T.midranks(pool)
    n, N = len(xs), len(pool)
    mu = n * (N + 1) / 2
    obs = abs(sum(r[:n]) - mu)
    hit = tot = 0
    for idx in itertools.combinations(range(N), n):
        tot += 1
        if abs(sum(r[i] for i in idx) - mu) >= obs - 1e-9:
            hit += 1
    return hit / tot


def main():
    rng = random.Random(1)
    print("Mann-Whitney, exact (no ties) against enumeration:")
    worst = 0.0
    for _ in range(200):
        n, m = rng.randint(2, 6), rng.randint(2, 6)
        vals = rng.sample(range(1000), n + m)
        xs, ys = vals[:n], vals[n:]
        worst = max(worst, abs(T.mann_whitney_p(xs, ys) - perm_p_rank_sum(xs, ys)))
    ok(worst < 1e-12, "200 random samples, n, m <= 6: largest difference %.2e" % worst)
    ok(abs(T.mann_whitney_p([1, 2, 3, 4, 5], [6, 7, 8, 9, 10]) - 2 / 252) < 1e-12, "complete separation 5/5: p = 2/252")

    print("Mann-Whitney with ties against the permutation distribution (exact up to 40 values):")
    worst = 0.0
    for _ in range(12):
        xs = [rng.randint(0, 6) for _ in range(8)]
        ys = [rng.randint(1, 7) for _ in range(8)]
        worst = max(worst, abs(T.mann_whitney_p(xs, ys) - perm_p_rank_sum(xs, ys)))
    ok(worst < 1e-12, "12 tied samples, n = m = 8: largest difference %.2e" % worst)
    xs = [rng.randint(0, 30) for _ in range(25)]
    ys = [rng.randint(3, 33) for _ in range(25)]
    z, w, mu, var = T.rank_sum_z(xs, ys)
    ok(abs(T.mann_whitney_p(xs, ys) - T.two_sided_p((abs(w - mu) - 0.5) / math.sqrt(var))) < 1e-12,
       "50 values: the continuity-corrected normal approximation (p = %.4f)" % T.mann_whitney_p(xs, ys))

    print("van Elteren:")
    xs, ys = [3.1, 1.2, 5.5, 2.0], [4.4, 6.1, 7.0, 2.5, 9.9]
    z1, _, _, _ = T.rank_sum_z(xs, ys)
    z2, p2 = T.van_elteren([xs], [ys])
    ok(abs(z1 - z2) < 1e-12, "one stratum: equals the rank-sum score (z = %.4f)" % z1)
    strata_x = [[1, 2, 3], [10, 30, 20], [5, 6]]
    strata_y = [[4, 5, 6], [40, 50, 60], [7, 8, 9]]
    z, p = T.van_elteren(strata_x, strata_y)
    # exact permutation distribution of the weighted statistic, strata permuted independently
    parts = []
    for xs_, ys_ in zip(strata_x, strata_y):
        pool = xs_ + ys_
        r = T.midranks(pool)
        n, N = len(xs_), len(pool)
        w = 1.0 / (N + 1)
        parts.append([w * (sum(r[i] for i in idx) - n * (N + 1) / 2) for idx in itertools.combinations(range(N), n)])
    obs = 0.0
    for xs_, ys_ in zip(strata_x, strata_y):
        pool = xs_ + ys_
        r = T.midranks(pool)
        obs += (sum(r[:len(xs_)]) - len(xs_) * (len(pool) + 1) / 2) / (len(pool) + 1)
    hit = tot = 0
    for combo in itertools.product(*parts):
        tot += 1
        hit += abs(sum(combo)) >= abs(obs) - 1e-12
    pexact = hit / tot
    ok(z < 0 and abs(p - pexact) < 0.02, "three strata, x below y throughout: z = %.3f, p = %.4f, exact %.4f" % (z, p, pexact))
    zt, pt = T.van_elteren([[1, 1, 2]], [[1, 1, 2]])
    ok(abs(zt) < 1e-12 and abs(pt - 1) < 1e-12, "identical samples: z = 0, p = 1")

    print("effect size, adjustment, exact 2x2, ranks:")
    ok(T.a12([1, 2], [3, 4]) == 1.0 and T.a12([3, 4], [1, 2]) == 0.0 and T.a12([1, 3], [1, 3]) == 0.5,
       "Vargha-Delaney A on hand-computable samples")
    ok(T.holm([0.01, 0.04, 0.03]) == [0.03, 0.06, 0.06], "Holm: [0.01, 0.04, 0.03] -> [0.03, 0.06, 0.06]")
    ok(T.holm([0.5, 0.001]) == [0.5, 0.002], "Holm keeps the order of its input and is monotone")
    ok(abs(T.fisher_exact(1, 9, 11, 3) - 0.0027594561852200836) < 1e-12, "Fisher exact: (1, 9 / 11, 3) = 0.0027595")
    ok(abs(T.fisher_exact(3, 1, 1, 3) - 0.4857142857142857) < 1e-12, "Fisher exact: tea tasting (3, 1 / 1, 3) = 34/70")
    ok(T.midranks([10, 20, 20, 5]) == [2.0, 3.5, 3.5, 1.0], "midranks with a tie")
    ok(T.mean_ranks([[1, 2, 3], [3, 2, 1]]) == [2.0, 2.0, 2.0], "mean ranks over two reversed blocks")
    ok(T.median_key([(0, 0, 5), (0, 0, 1), (1, 0, 0), (0, 0, 3)]) == (0, 0, 3), "lower median of keys")

    print("chi-squared survival function against tabulated critical values (alpha = 0.05):")
    table = {1: 3.841459, 2: 5.991465, 3: 7.814728, 5: 11.070498, 10: 18.307038, 30: 43.772972}
    worst = max(abs(T.chi2_sf(x, df) - 0.05) for df, x in table.items())
    ok(worst < 1e-6, "df 1, 2, 3, 5, 10, 30: largest difference %.2e" % worst)

    print("Friedman against its closed form without ties:")
    blocks = [rng.sample(range(10), 4) for _ in range(9)]
    stat, p, mr = T.friedman(blocks)
    R = [0] * 4
    for b in blocks:
        for j, v in enumerate(b):
            R[j] += sorted(b).index(v) + 1
    closed = 12 / (9 * 4 * 5) * sum(r * r for r in R) - 3 * 9 * 5
    ok(abs(stat - closed) < 1e-9 and abs(p - T.chi2_sf(closed, 3)) < 1e-12, "9 blocks of 4: statistic %.4f" % stat)

    print("ratios and resampling:")
    ok(abs(T.gm_ratio([2, 8], [4, 4]) - 1.0) < 1e-12 and abs(T.gm_ratio([1, 1], [2, 2]) - 0.5) < 1e-12,
       "geometric-mean ratio on hand-computable samples")
    a = T.bootstrap_gm_ratio_ci([1, 2, 3, 4], [2, 3, 4, 5])
    b = T.bootstrap_gm_ratio_ci([1, 2, 3, 4], [2, 3, 4, 5])
    ok(a == b and a[0] < T.gm_ratio([1, 2, 3, 4], [2, 3, 4, 5]) < a[1], "bootstrap interval is deterministic and covers the estimate")

    print("check_stats: %s" % ("all checks passed" if failures == 0 else "%d FAILED" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
