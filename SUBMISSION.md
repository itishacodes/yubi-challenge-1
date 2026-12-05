# Submission Header: Problem 1 – High-Precision Bond Pricing Engine

**Candidate Name:** Itisha Maheshwari
**Institution & Roll Identifier:** VIT Bhopal University | 23BCE10851
**GitHub Repository Link:** https://github.com/itishacodes/yubi-challenge-1
**Target Commit Hash:** `3a8b26873440129830a420cf6a8acf955da746c1`

## 1. Problem Definition

Value bonds exactly: generate schedules, accrue interest under five day-count conventions, price clean/dirty, invert price to yield (and yield-to-worst for callables), and report duration, convexity, DV01 and demand elasticity. Results must be deterministic, survive adversarial inputs and scale to 100,000 bonds.

## 2. Solution Approach with Usecase

1. An analyst places term sheets and curves in `data/`.
2. `make run` (or `docker run`) builds, runs all tests, then values every bond.
3. Bonds are priced from curve-plus-spread, or YTM is implied from a market clean price.
4. A table prints; `output/valuations.json|csv` feed systems; `report.html` prints for review.
5. Invariants are re-verified; a 100k-bond benchmark runs.

Trade-offs: fixed-point over `double` (exactness over speed); prices per 100 face; rule-generated US/TARGET2/India calendars plus exchange holiday files for lunar festivals; yield-to-worst rather than a volatility model for calls.

## 3. User Interface Design

CLI table: bond, convention, source (CRV/MKT), clean, dirty, accrued, YTM%, YTW%, duration, convexity, DV01, elasticity, +10 bp demand shift. JSON adds workout date and a `demand` block (analytic and finite-difference elasticity, ±10/±50 bp shocks). A printable HTML report summarises invariants and benchmarks. Errors never abort the batch.

## 4. System Architecture & Technical Approach

- **Decimal128:** `__int128` scaled by 10^12; exact add/sub with overflow traps; mul/div through a 256-bit intermediate and one round-half-to-even step in pure integer logic.
- **Day count:** 30/360 US applies SIA end-of-February rules; ICMA accrual = Σ overlap_days / (f × quasi_period_days), splitting long stubs exactly.
- **Discounting:** `Dirty = Σ CF_i (1+y/f)^(-t_i)`, `t_i` = actual-day coupon-period fractions. Each PV is rounded into Decimal128; sums, accrued and `Clean = Dirty − AI` are exact.
- **Callables:** each live call truncates the ladder (call price + partial coupon); price-to-worst and YTW = minimum across scenarios.
- **YTM:** Newton steps accepted only inside the bracket and when contracting 2x; otherwise Brent-style inverse quadratic or secant interpolation, forced bisection on stall. The bracket always shrinks: no divergence or hangs.
- **Risk:** `ModDur = −P'/P`, `Mac = ModDur(1+y/f)`, `Convexity = P''/P`, `DV01 = −P'·1e-4`.
- **Demand:** iso-elastic `Q0(P/P0)^-η` gives `ε = −η`; semi-elastic `Q0·e^{β(y−y_bench)}` gives `ε = β·P/P' = −β/ModDur`.
- **Concurrency:** `std::jthread` workers claim 64-bond chunks from one relaxed atomic cursor (lock-free) and write index-addressed slots; output order is input order.

## 5. Invariants, Concurrency & Edge Conditions

Proven by ctest and re-checked at runtime: (1) `|Dirty − (Clean+AI)| ≤ 1e-11`; (2) par bond ⇒ Clean = 100 (≤1e-9), AI = 0; (3) strict price-yield monotonicity; (4) YTM round-trip ≤1e-10 over −5% to +50% (worst 2.4e-29); (5) `ε_d ≤ 0`, analytic matches finite difference ≤1e-6; (6) identical FNV-1a fingerprints across 1, N and 3 threads; (7) 10,000 adversarial bonds without NaN, Inf or overflow; plus YTW ≤ YTM. Coverage: 1,833 leap-day bonds, 1,982 zero-coupons, 1,229 maturities ≤30 days, 740 ≥45 years, ~2,500 callables, negative yields, 40% coupons, every stub type.

## 6. Empirical Benchmarks & Performance Metrics

100,000 seeded synthetic bonds, full pipeline per bond, `-O3`, all measured:

| Environment | Threads | p50 | p95 | p99 | Throughput |
|---|---|---|---|---|---|
| GitHub Actions x86-64, AMD EPYC 9V74, 4 vCPU | 1 | 17.5 µs | 55.1 µs | 108.4 µs | 43,046 bonds/s |
| same | 4 | 24.7 µs | 82.5 µs | 172.3 µs | 116,756 bonds/s |
| Sandbox AArch64 Neoverse-N3, 1-vCPU quota | 1 | 123.3 µs | 392.7 µs | 835.2 µs | 6,118 bonds/s |

Four SMT threads scale 2.7x; AArch64 `long double` is software binary128. Full `make run`: 20.4 s on x86 (CI), 50 s on the sandbox.

## 7. Trade-Off Analysis & Scalability Limits

Decimal128 costs integer division but removes drift. At 10x scale, bottlenecks are transcendental throughput, per-bond allocation and CSV parsing. Remediation: AVX-512/SVE vectorised discounting over structure-of-arrays, arena allocators, memory-mapped Arrow/Parquet ingestion, NUMA-pinned workers with per-socket result shards.

## 8. AI Assistance Audit Log (Mandatory)

Tools: Emergent E1 (Claude-based agent) for scaffolding, tests and docs; I reviewed every formula.

- **Solver stall flaw:** Newton steps counted toward the "bracket didn't halve" stall counter, disabling Newton and forcing 40-54 bisection iterations. Fix: count stalls only after interpolation; now 3-6 iterations.
- **Wrong platform assumption:** proposed x87 `f2xm1` assembly failed to compile on the AArch64 host. Fix: portable calls plus discount-factor recurrence.
- **Overflow:** iso-elastic demand anchored at curve price overflowed Decimal128. Fix: anchor P0 at fair value.
- **Zero-day exponent:** 30E/360 exponents made Mar 30→31 zero time, so YTM was undefined. Fix: actual-day exponents plus a regression test.
