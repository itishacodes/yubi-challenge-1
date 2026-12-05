# Yubi Engineering Campus Challenge — Problem 1: High-Precision Bond Pricing Engine

[![CI](https://github.com/itishacodes/yubi-challenge-1/actions/workflows/ci.yml/badge.svg)](https://github.com/itishacodes/yubi-challenge-1/actions/workflows/ci.yml)

| | |
|---|---|
| **Candidate** | Itisha Maheshwari |
| **Institution & Roll** | VIT Bhopal University \| 23BCE10851 |
| **Repository** | https://github.com/itishacodes/yubi-challenge-1 |
| **Target commit** | `<REPLACE_WITH_FINAL_COMMIT_SHA>` — *update right before the final push (`git rev-parse HEAD`)* |

A self-contained, dependency-free **C++20** engine that values fixed-rate and zero-coupon bonds
on exact `__int128` fixed-point arithmetic, solves yield-to-maturity with a safeguarded
Newton–Brent hybrid, produces duration/convexity/DV01 and a price-elasticity-of-demand model,
and prices 100,000-bond batches on a lock-free work-partitioned thread pool with bit-identical output.

---

## One-command execution

```bash
# Local (needs g++ >= 12 / clang >= 15, CMake >= 3.16, make)
make run

# Docker (hermetic: digest-pinned base image, version-pinned toolchain, offline build)
docker build -t yubi-bond-engine . && docker run --rm yubi-bond-engine
```

`make run` = configure + compile (`-std=c++20 -O3 -Wall -Wextra -Werror`) → `ctest --output-on-failure`
(4 suites, ~150k checks) → value `data/sample_bonds.csv` → verify invariants → 100,000-bond benchmark.
The `docker build` itself also runs the full test gate (stage `verify`), so a broken invariant fails the image build.

| Target | What it does |
|---|---|
| `make build` | Release build of `bond_engine` + 4 test binaries |
| `make test` | `ctest --output-on-failure` |
| `make run` | build → test → valuation table + JSON/CSV export → invariant check → benchmark |
| `make bench` | benchmark only (`BENCH_N=100000 THREADS=0` overridable) |
| `make clean` | remove `build/` and `output/` |

CI (`.github/workflows/ci.yml`) runs `make run` and `docker build && docker run` on x86-64 for every push.

CLI: `build/bond_engine --bonds F --curves F --out-dir D --threads N --bench N [--bench-scaling] [--no-verify] [--no-table]`
(`--threads 0` = auto: `min(hardware_concurrency, cgroup CPU quota)`).

---

## Architecture

```text
 ┌──────────────────────────┐   data/sample_bonds.csv  (term sheets, 18 columns)
 │  CSV / CLI input          │   data/yield_curves.csv  (curve_id, tenor, yield)
 │  engine.cpp  (parsers)    │
 └────────────┬─────────────┘
              ▼
 ┌──────────────────────────────────────────────────────────┐
 │  Schedule & Day-Count Engine                              │
 │  date.*      serial dates, leap years, EOM add_months,    │
 │              Following / ModifiedFollowing rolls           │
 │  schedule.*  backward/forward generation, short/long      │
 │              front/back stubs, zero-coupon, quasi-periods │
 │  day_count.* 30/360 US, 30E/360, ACT/360, ACT/365F,       │
 │              ACT/ACT ICMA, exact accrued interest          │
 └────────────┬─────────────────────────────────────────────┘
              ▼
 ┌──────────────────────────────────────────────────────────┐
 │  Fixed-Point Discounting & YTM Solver (pricer.*)          │
 │  Decimal128 ledger (fixed_point.hpp: __int128, 1e-12,     │
 │  half-even, 256-bit mul/div, overflow traps)              │
 │  Dirty = Σ round(CF_i·v^-t_i) ; Clean = Dirty − AI        │
 │  Newton-Raphson + Brent (IQI/secant/bisection) on         │
 │  y ∈ [-50%, 500%], x-tolerance 1e-15                      │
 └────────────┬─────────────────────────────────────────────┘
              ▼
 ┌──────────────────────────────────────────────────────────┐
 │  Risk & Demand Elasticity (pricer.*)                      │
 │  Macaulay / Modified duration, convexity, DV01            │
 │  Q(P)=Q0(P/P0)^-η  |  Q(y)=Q0·e^{β(y−y_bench)}            │
 │  ε_d analytic + finite-difference, ±10/±50 bp shocks,     │
 │  revenue impact                                           │
 └────────────┬─────────────────────────────────────────────┘
              ▼
 ┌──────────────────────────────────────────────────────────┐
 │  Multi-Threaded Batch Aggregator (engine.*)               │
 │  std::jthread pool, atomic chunk cursor (lock-free),      │
 │  index-addressed result slots → deterministic order,      │
 │  FNV-1a fingerprint, table / JSON / CSV export, p50-p99   │
 └──────────────────────────────────────────────────────────┘
```

Execution flow per bond: parse → `build_schedule` → locate current period → exact accrued interest →
future cash-flow ladder with exponents `t_i` (actual-day period fractions) and holiday-adjusted payment dates → model yield = interpolated curve(tenor) + spread
(or market clean price if supplied) → Decimal128 dirty price → YTM solve → risk → demand analytics.

## Supported conventions

| Dimension | Values |
|---|---|
| Frequency | `ZERO`, `ANNUAL`, `SEMIANNUAL`, `QUARTERLY`, `MONTHLY` |
| Day count | `30_360_US` (SIA bond basis + end-of-Feb rules), `30_360_EU`, `ACT_360`, `ACT_365F`, `ACT_ACT_ICMA` |
| Roll | `UNADJUSTED`, `FOLLOWING`, `MODIFIED_FOLLOWING` (payment dates; accrual dates unadjusted) |
| Holiday calendar | `WEEKEND`, `US` (SIFMA/NYSE rules + observance), `EU` (TARGET2), `IN` (RBI/NSE fixed national holidays) — rule-generated for any year incl. Easter computus |
| Stubs | `SHORT_FRONT` (default), `LONG_FRONT`, `SHORT_BACK`, `LONG_BACK`; EOM schedules auto-detected |
| Pricing input | yield curve + spread (bps) **or** market clean price |
| Demand model | `ISO` (iso-elastic, η) or `SEMI` (semi-elastic in yield, β) |

## Invariants (proved by `tests/` and re-checked at runtime by `--verify`)

| # | Invariant | Tolerance |
|---|---|---|
| 1 | Dirty = Clean + Accrued, every convention and settlement day | ≤ 1e-11 (exact by construction) |
| 2 | Par bond: coupon = YTM on a coupon date ⇒ Clean = 100, AI = 0 | ≤ 1e-9 (Σ of per-flow 1e-12 roundings), AI exactly 0 |
| 3 | Strict monotonicity y₂ > y₁ ⇒ P(y₂) < P(y₁) | extended and Decimal128 prices |
| 4 | YTM round-trip, y ∈ [−5%, +50%] | ≤ 1e-10 (worst observed 2.4e-29) |
| 5 | Demand law ε_d ≤ 0, analytic = finite difference | ≤ 1e-6 (relative for \|ε\| > 1) |
| 6 | Bitwise determinism, 1 vs N vs 3 threads, 10,000 bonds | identical FNV-1a fingerprints |
| 7 | Adversarial 10,000 bonds (leap days, all stubs, 0–40% coupons, 1 day–50 y, ZERO) | 0 NaN/Inf/overflow |

## Sample output (real run, `make run`)

```text
BOND             DAYCOUNT     FREQ        SRC        CLEAN        DIRTY    ACCRUED       YTM%   MODDUR    CONVEX      DV01(pos)     ELAST  dQ+10bp%  IT
GSEC-2034        30_360_US    SEMIANNUAL  CRV   100.683150   102.024261   1.341111   6.992243   6.3975    52.037         652.70   -2.8136    1.8163   4
UST-30Y          ACT_ACT_ICMA SEMIANNUAL  MKT    98.750000    99.163043   0.413043   4.829162  15.7284   362.113           1.56   -1.5000    2.3785   5
BUND-1Y-NEGY     ACT_ACT_ICMA ANNUAL      CRV   100.522075   100.522075   0.000000  -0.522218   0.9997     2.004           0.10  -20.0052    2.0201   4
DISTRESS-2028    ACT_365F     SEMIANNUAL  MKT    62.500000    64.078082   1.578082  41.171009   1.8173     4.675         116.45   -4.5000    0.8208   7

[verify] ... OVERALL : PASS
[bench] 100000 synthetic bonds
  threads     wall(s)    p50(us)    p95(us)    p99(us)    max(us)      bonds/sec  errors
  1            15.562     113.16     333.64     789.42  419231.72           6426       0
```

Benchmark environment: AArch64 Neoverse-N3 container, **cgroup quota = 1 vCPU** (16 visible cores),
GCC 12.2, `-O3`. On AArch64 `long double` is software IEEE binary128, which dominates latency;
on x86-64 (80-bit x87 `long double`) and multi-core hosts expect substantially lower latency and
near-linear thread scaling. Full pipeline (`make clean && make run`) measured at ≈46 s wall on this
1-vCPU box (compile ≈13 s, tests ≈17 s, valuation + verify + benchmark ≈16 s) — well under the 3-minute limit.

## Outputs

* `output/valuations.json` — per bond: model yield, YTM, clean/dirty/accrued (12 dp), durations,
  convexity, DV01, demand block (`elasticity`, `elasticity_finite_diff`, quantity, revenue, ±10/±50 bp shocks).
* `output/valuations.csv` — flat export for spreadsheets.

## Repository layout

```text
src/      fixed_point.hpp · date.* · day_count.* · schedule.* · pricer.* · engine.* · main.cpp
tests/    test_framework.hpp · test_fixed_point · test_day_count · test_pricer · test_adversarial
docs/     DEFENSE_CHEATSHEET.md (one-page math / invariants / bug log)
.github/  workflows/ci.yml (make run + docker build/run on every push)
data/     sample_bonds.csv (50 bonds) · yield_curves.csv (GSEC_INR, AAA_CORP_INR, UST_USD, BUND_EUR)
```

## Before final push

1. `make clean && make run` → all tests pass, `OVERALL : PASS`.
2. `docker build -t yubi-bond-engine . && docker run --rm yubi-bond-engine` on your machine.
3. `wc -w SUBMISSION.md` ≤ 800.
4. Commit, then replace `<REPLACE_WITH_FINAL_COMMIT_SHA>` in README.md and SUBMISSION.md with
   `git rev-parse HEAD` of the submitted commit (a final docs-only commit is fine *before* the 5:00 PM IST freeze; submit that SHA).
