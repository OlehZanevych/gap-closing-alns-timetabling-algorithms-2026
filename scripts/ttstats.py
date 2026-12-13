"""Statistics and formatting for the analysis of the article.  Standard library only, so that the analysis
has nothing to install and no version that can drift; scripts/check_stats.py tests every function here
against its definition.

Conventions: smaller is better everywhere.  A run's quality is its lexicographic key (unplaced classes,
hard cost H, objective f), compared as a tuple; for ITC-2007 runs the key is (unplaced, hard, official cost).
"""
import math
import os
import random


# ---- records ---------------------------------------------------------------------------------------

class FilterBreach(ValueError):
    """A record whose schedule breaks a placement filter (domain, availability, load cap, a fixed class moved):
    it is not a schedule of the instance at all and must not be ranked."""


def key(run):
    """The lexicographic key of one run record.  A record that the validator found to break a placement filter
    raises FilterBreach instead of being ranked."""
    if not run.get("score", {}).get("clean", True):
        raise FilterBreach("record %s/%s seed %s breaks a placement filter" %
                           (run.get("instance_name"), run.get("method"), run.get("seed")))
    if "ctt" in run:
        c = run["ctt"]
        return (int(c["unplaced"]), int(c["hard"]), float(c["cost"]))
    s = run["score"]
    return (int(s["unplaced"]), float(s["hard"]), float(s["objective"]))


def complete_key(k):
    """True when the key describes a complete schedule without hard violation."""
    return k[0] == 0 and k[1] == 0


# ---- descriptive ----------------------------------------------------------------------------------

def median(xs):
    """Median of numbers (mean of the two middle values when n is even)."""
    s = sorted(xs)
    n = len(s)
    if n == 0:
        raise ValueError("median of nothing")
    return s[n // 2] if n % 2 else (s[n // 2 - 1] + s[n // 2]) / 2


def median_key(keys):
    """Median of lexicographic keys: the lower median, an actual run's key (there is no mean of tuples)."""
    s = sorted(keys)
    if not s:
        raise ValueError("median of nothing")
    return s[(len(s) - 1) // 2]


def quantile(xs, q):
    """Linear interpolation between order statistics (type 7)."""
    s = sorted(xs)
    if not s:
        raise ValueError("quantile of nothing")
    h = (len(s) - 1) * q
    lo = math.floor(h)
    hi = min(lo + 1, len(s) - 1)
    return s[lo] + (h - lo) * (s[hi] - s[lo])


def mean(xs):
    return sum(xs) / len(xs)


def geo_mean(xs):
    return math.exp(sum(math.log(x) for x in xs) / len(xs))


def gm_ratio(xs, ys):
    """Geometric-mean ratio of two samples of positive values: exp(mean log x - mean log y)."""
    return math.exp(sum(math.log(x) for x in xs) / len(xs) - sum(math.log(y) for y in ys) / len(ys))


# ---- ranks ------------------------------------------------------------------------------------------

def midranks(values):
    """Ranks 1..n of `values` (any comparable items), ties sharing the mean of their positions."""
    order = sorted(range(len(values)), key=lambda i: values[i])
    r = [0.0] * len(values)
    i = 0
    while i < len(order):
        j = i
        while j + 1 < len(order) and values[order[j + 1]] == values[order[i]]:
            j += 1
        for k in range(i, j + 1):
            r[order[k]] = (i + j) / 2 + 1
        i = j + 1
    return r


def mean_ranks(cells):
    """cells: one row per block, each a list of comparable values (one per treatment).  Mean rank of each
    treatment over the blocks, ranks taken within each block."""
    m = len(cells[0])
    tot = [0.0] * m
    for row in cells:
        if len(row) != m:
            raise ValueError("ragged blocks")
        for j, r in enumerate(midranks(row)):
            tot[j] += r
    return [t / len(cells) for t in tot]


# ---- two-sample tests -------------------------------------------------------------------------------

def normal_cdf(z):
    return 0.5 * math.erfc(-z / math.sqrt(2))


def two_sided_p(z):
    return math.erfc(abs(z) / math.sqrt(2))


def _tie_term(values):
    """sum over tie groups of t^3 - t."""
    s = sorted(values)
    out, i = 0, 0
    while i < len(s):
        j = i
        while j + 1 < len(s) and s[j + 1] == s[i]:
            j += 1
        t = j - i + 1
        out += t ** 3 - t
        i = j + 1
    return out


def rank_sum_z(xs, ys):
    """Wilcoxon-Mann-Whitney statistic of x against y as a standard score with the tie-corrected variance
    (negative: x tends to be smaller, i.e. better).  Returns (z, rank sum of x, its null mean, its variance)."""
    n, m = len(xs), len(ys)
    allv = list(xs) + list(ys)
    r = midranks(allv)
    w = sum(r[:n])
    N = n + m
    mu = n * (N + 1) / 2
    var = n * m / 12 * ((N + 1) - _tie_term(allv) / (N * (N - 1)))
    if var <= 0:
        return 0.0, w, mu, 0.0
    return (w - mu) / math.sqrt(var), w, mu, var


def _subset_sum_counts(weights, n):
    """counts[s]: the number of n-element subsets of the integer `weights` with sum s."""
    top = sum(sorted(weights)[-n:]) if n else 0
    dp = [[0] * (top + 1) for _ in range(n + 1)]
    dp[0][0] = 1
    for w in weights:
        for k in range(n, 0, -1):
            row, prev = dp[k], dp[k - 1]
            for t in range(top, w - 1, -1):
                if prev[t - w]:
                    row[t] += prev[t - w]
    return dp[n]


def mann_whitney_p(xs, ys):
    """Two-sided p of the Wilcoxon-Mann-Whitney test.  Up to 40 pooled values it is exact: the permutation
    distribution of the midrank sum of x, conditional on the ties, counted over every split of the pooled
    sample (a subset-sum count over doubled midranks); above that, the normal approximation with the
    tie-corrected variance and a continuity correction of 1/2."""
    n = len(xs)
    allv = list(xs) + list(ys)
    N = len(allv)
    r2 = [int(round(2 * r)) for r in midranks(allv)]
    if N <= 40:
        counts = _subset_sum_counts(r2, n)
        total = sum(counts)
        mu2 = n * (N + 1)                     # twice the null mean
        obs = abs(sum(r2[:n]) - mu2)
        hit = sum(c for t, c in enumerate(counts) if c and abs(t - mu2) >= obs)
        return min(1.0, hit / total)
    z, w, mu, var = rank_sum_z(xs, ys)
    if var <= 0:
        return 1.0
    d = abs(w - mu) - 0.5
    return two_sided_p(max(0.0, d) / math.sqrt(var))


def van_elteren(xs_by_stratum, ys_by_stratum):
    """Van Elteren's stratified rank-sum test of x against y: per stratum the rank sum of x weighted by
    1 / (N_s + 1), the tie-corrected variance likewise.  Returns (z, two-sided p); negative z: x better."""
    num = var = 0.0
    for xs, ys in zip(xs_by_stratum, ys_by_stratum):
        if not xs or not ys:
            continue
        z, w, mu, v = rank_sum_z(xs, ys)
        weight = 1.0 / (len(xs) + len(ys) + 1)
        num += weight * (w - mu)
        var += weight * weight * v
    if var <= 0:
        return 0.0, 1.0
    z = num / math.sqrt(var)
    return z, two_sided_p(z)


def a12(xs, ys):
    """Vargha-Delaney A: P(X < Y) + P(X = Y) / 2, the probability that a run of x is better than a run of y."""
    better = ties = 0
    for x in xs:
        for y in ys:
            if x < y:
                better += 1
            elif x == y:
                ties += 1
    return (better + 0.5 * ties) / (len(xs) * len(ys))


def holm(pvals):
    """Holm's step-down adjustment of a list of p-values (same order)."""
    m = len(pvals)
    order = sorted(range(m), key=lambda i: pvals[i])
    adj = [0.0] * m
    run = 0.0
    for rank, i in enumerate(order):
        run = max(run, min(1.0, (m - rank) * pvals[i]))
        adj[i] = run
    return adj


def fisher_exact(a, b, c, d):
    """Two-sided Fisher exact test of the 2x2 table [[a, b], [c, d]] (sum of the probabilities of every table
    with the same margins that is no more probable than the observed one)."""
    r1, r2, c1 = a + b, c + d, a + c
    n = r1 + r2

    def prob(x):
        return math.comb(r1, x) * math.comb(r2, c1 - x) / math.comb(n, c1)

    p0 = prob(a)
    lo, hi = max(0, c1 - r2), min(r1, c1)
    return min(1.0, sum(prob(x) for x in range(lo, hi + 1) if prob(x) <= p0 * (1 + 1e-9)))


# ---- several treatments -----------------------------------------------------------------------------

def chi2_sf(x, df):
    """Survival function of the chi-squared distribution: Q(df/2, x/2)."""
    if x <= 0:
        return 1.0
    return _gammaincc(df / 2.0, x / 2.0)


def _gammaincc(a, x):
    """Regularised upper incomplete gamma Q(a, x) (series below a + 1, continued fraction above)."""
    if x < a + 1:
        term = s = 1.0 / a
        ap = a
        for _ in range(10000):
            ap += 1
            term *= x / ap
            s += term
            if abs(term) < abs(s) * 1e-15:
                break
        return max(0.0, 1.0 - s * math.exp(-x + a * math.log(x) - math.lgamma(a)))
    b = x + 1 - a
    c = 1e300
    d = 1 / b
    h = d
    for i in range(1, 10000):
        an = -i * (i - a)
        b += 2
        d = an * d + b
        d = 1e-300 if abs(d) < 1e-300 else d
        c = b + an / c
        c = 1e-300 if abs(c) < 1e-300 else c
        d = 1 / d
        delta = d * c
        h *= delta
        if abs(delta - 1) < 1e-15:
            break
    return math.exp(-x + a * math.log(x) - math.lgamma(a)) * h


def friedman(blocks):
    """Friedman's test over blocks (rows) of k treatments, tie-corrected.  Returns (statistic, p, mean ranks)."""
    n, k = len(blocks), len(blocks[0])
    R = [0.0] * k
    ties = 0.0
    for row in blocks:
        for j, r in enumerate(midranks(row)):
            R[j] += r
        ties += _tie_term(row)
    stat = 12.0 / (n * k * (k + 1)) * sum(r * r for r in R) - 3.0 * n * (k + 1)
    corr = 1 - ties / (n * (k ** 3 - k))
    if corr <= 0:
        return 0.0, 1.0, [r / n for r in R]
    stat /= corr
    return stat, chi2_sf(stat, k - 1), [r / n for r in R]


# ---- resampling ---------------------------------------------------------------------------------------

def bootstrap_gm_ratio_ci(xs, ys, reps=4000, level=0.95, seed=20261128):
    """Percentile bootstrap interval of gm_ratio(x, y), resampling each sample independently."""
    rng = random.Random(seed)
    lx = [math.log(x) for x in xs]
    ly = [math.log(y) for y in ys]
    out = []
    for _ in range(reps):
        a = [lx[rng.randrange(len(lx))] for _ in lx]
        b = [ly[rng.randrange(len(ly))] for _ in ly]
        out.append(math.exp(sum(a) / len(a) - sum(b) / len(b)))
    out.sort()
    lo = out[int((1 - level) / 2 * reps)]
    hi = out[min(reps - 1, int((1 + level) / 2 * reps))]
    return lo, hi


# ---- formatting -------------------------------------------------------------------------------------

def fmt_int(x):
    """An integer with thin-space thousands separators for LaTeX: 1\\,234\\,567."""
    s = "%d" % round(x)
    neg = s.startswith("-")
    s = s.lstrip("-")
    groups = []
    while len(s) > 3:
        groups.insert(0, s[-3:])
        s = s[:-3]
    groups.insert(0, s)
    return ("-" if neg else "") + "\\,".join(groups)


def fmt(x, digits=2):
    return "%.*f" % (digits, x)


def fmt_p(p):
    if p < 0.001:
        return "$<$0.001"
    return "%.3f" % p


# ---- LaTeX output ---------------------------------------------------------------------------------

def write_table(path, caption, label, header, rows, align=None, note=None, small=False, colsep=None, wide=False):
    """A booktabs table, written as a standalone file to be \\input into the paper.  With wide=True the table
    uses the full page width of the MDPI class (its left column included) when the class defines \\extralength,
    and the ordinary text width otherwise."""
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    k = len(header)
    align = align or ("l" + "r" * (k - 1))
    with open(path, "w") as f:
        f.write("% generated -- do not edit\n")
        f.write("\\begin{table}[tbp]\n")
        if wide:
            f.write("\\ifdefined\\extralength\\begin{adjustwidth}{-\\extralength}{0cm}\\fi\n")
        f.write("\\centering\n")
        f.write(f"\\caption{{{caption}}}\n\\label{{{label}}}\n")
        if small:
            f.write("\\footnotesize\n" if small == "footnote" else "\\small\n")
        if colsep:
            f.write("\\setlength{\\tabcolsep}{%s}\n" % colsep)
        f.write(f"\\begin{{tabular}}{{{align}}}\n\\toprule\n")
        f.write(" & ".join(header) + " \\\\\n\\midrule\n")
        for r in rows:
            if isinstance(r, str):          # a rule such as \\midrule, written as it is
                f.write(r + "\n")
            else:
                f.write(" & ".join(str(c) for c in r) + " \\\\\n")
        f.write("\\bottomrule\n\\end{tabular}\n")
        if note:
            f.write(f"\\\\[2pt]\n\\begin{{minipage}}{{\\linewidth}}\\footnotesize {note}\\end{{minipage}}\n")
        if wide:
            f.write("\\ifdefined\\extralength\\end{adjustwidth}\\fi\n")
        f.write("\\end{table}\n")


def write_dat(path, columns, rows):
    """A whitespace-separated table for pgfplots, with a header line of column names."""
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w") as f:
        f.write(" ".join(columns) + "\n")
        for r in rows:
            f.write(" ".join(str(c) for c in r) + "\n")


_DIGIT_WORDS = {"0": "Zero", "1": "One", "2": "Two", "3": "Three", "4": "Four",
                "5": "Five", "6": "Six", "7": "Seven", "8": "Eight", "9": "Nine"}


def macro_name(name):
    """A LaTeX control sequence may contain letters only, so a fact key built from an instance size
    or a thread count has to have its digits spelled out.  Doing it here, in one place, means a
    caller can key facts by whatever is natural and never produce a name that silently splits into
    a macro plus some stray digits in the middle of a sentence."""
    return "".join(_DIGIT_WORDS.get(ch, ch) for ch in name if ch.isalnum())


def write_macros(path, macros):
    """Numbers quoted in the prose, as LaTeX macros, so that no value is ever typed by hand."""
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w") as f:
        f.write("% generated -- do not edit\n")
        for name, value in sorted(macros.items()):
            f.write(f"\\newcommand{{\\{macro_name(name)}}}{{{value}}}\n")
