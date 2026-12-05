# Submission Header: Problem 1 – High-Precision Bond Pricing Engine

**Candidate Name:** Itisha Maheshwari
**Institution & Roll Identifier:** VIT Bhopal University | 23BCE10851
**GitHub Repository Link:** https://github.com/itishacodes/yubi-challenge-1
**Target Commit Hash:** `8695a22a25db46fb74bff5a366d899c79dc71a61`

## 1. Problem Definition

Value bonds exactly: generate schedules from term sheets, accrue interest under five day-count conventions, price clean/dirty, invert price to yield robustly, and report duration, convexity, DV01 and demand elasticity. Results must be deterministic, survive adversarial inputs and scale to 100,000-bond batches.

## 2. Solution Approach with Usecase

1. An analyst places term sheets in `data/sample_bonds.csv` and curves in `data/yield_curves.csv`.
2. `make run` (or `docker run`) builds, runs all tests, then values every bond.
3. Bonds are priced from curve-plus-spread, or YTM is implied from a market clean price.
4. A table prints; `output/valuations.json|csv` feed downstream systems.
5. Invariants are re-verified; a 100k-bond benchmark reports p50/p95/p99.

Trade-offs: integer fixed-point over `double` (exactness over speed); prices per 100 face (bounded magnitudes); rule-generated US/TARGET2/India holiday calendars (lunar festivals need exchange lists).

## 3. User Interface Design

CLI table: bond, convention, source (CRV/MKT), clean, dirty, accrued, YTM%, modified duration, convexity, DV01, elasticity, +10 bp demand shift, solver iterations. JSON nests a `demand` block (analytic and finite-difference elasticity, ±10/±50 bp quantity and revenue shocks); CSV is flat. Errors are per bond, never aborting the batch.

## 4. System Architecture & Technical Approach

- **Decimal128:** `__int128` scaled by 10^12; exact add/sub with overflow traps; mul/div through a 256-bit intermediate and one round-half-to-even step in pure integer logic.
- **Day count:** 30/360 US applies SIA end-of-February rules; ICMA accrual = Σ overlap_days / (f × quasi_period_days), so long stubs split across notional periods exactly.
- **Discounting:** `Dirty = Σ CF_i (1+y/f)^(-t_i)`, where `t_i` is the exact elapsed fraction of coupon periods. Each PV is computed in `long double`, then rounded into Decimal128; sums, accrued and `Clean = Dirty − AI` are exact.
- **YTM:** Newton steps accepted only inside the bracket and when contracting 2x; otherwise Brent-style inverse quadratic or secant interpolation, forced bisection on stall. The bracket always shrinks: no divergence or hangs.
- **Risk:** `ModDur = −P'/P`, `Mac = ModDur(1+y/f)`, `Convexity = P''/P`, `DV01 = −P'·1e-4`, analytic derivatives.
- **Demand:** iso-elastic `Q0(P/P0)^-η` gives `ε = −η`; semi-elastic `Q0·e^{β(y−y_bench)}` gives `ε = β·P/P' = −β/ModDur`.
- **Concurrency:** `std::jthread` workers claim 64-bond chunks from one relaxed atomic cursor (lock-free) and write index-addressed slots; output order is input order.

## 5. Invariants, Concurrency & Edge Conditions

Proven by ctest and re-checked at runtime: (1) `|Dirty − (Clean+AI)| ≤ 1e-11`; (2) par bond ⇒ Clean = 100 (≤1e-9), AI = 0; (3) strict price-yield monotonicity; (4) YTM round-trip ≤1e-10 over −5% to +50% (worst 2.4e-29); (5) `ε_d ≤ 0`, analytic matches finite difference ≤1e-6; (6) identical FNV-1a fingerprints across 1, N and 3 threads; (7) 10,000 adversarial bonds with no NaN, Inf or overflow. Coverage: 1,833 leap-day bonds, 1,982 zero-coupons, 1,229 maturities ≤30 days, 740 ≥45 years, negative yields, 40% coupons, ~2,500 of each stub type.

## 6. Empirical Benchmarks & Performance Metrics

Environment: AArch64 Neoverse-N3 container, cgroup quota 1 vCPU, GCC 12.2, `-O3`; `long double` is software binary128 here. Workload: 100,000 synthetic bonds (seeded), full pipeline per bond.

| Threads | p50 | p95 | p99 | Throughput |
|---|---|---|---|---|
| 1 | 113.2 µs | 333.6 µs | 789.4 µs | 6,426 bonds/s |

50-bond sample book: 4 ms. Full `make clean && make run`: about 46 s, well under the 3-minute limit. Multi-core scaling was not measurable on a 1-vCPU quota.

## 7. Trade-Off Analysis & Scalability Limits

Decimal128 costs integer division but removes drift; binary128 transcendentals dominate AArch64 latency. At 10x scale, bottlenecks are transcendental throughput, per-bond allocation and CSV parsing. Remediation: SIMD/AVX-512 or SVE vectorised discounting across bonds (structure-of-arrays), arena allocators, memory-mapped Arrow/Parquet ingestion, NUMA-aware worker pinning with per-socket result shards, and caching discount factors per (curve, date) grid.

## 8. AI Assistance Audit Log (Mandatory)

Tools: Emergent E1 (Claude-based coding agent) for scaffolding, tests and docs; I reviewed every formula.

- **Solver stall flaw:** the generated hybrid counted Newton steps toward the "bracket didn't halve" stall counter. Newton moves one bracket end, so good steps disabled Newton, forcing 40-54 bisection iterations. Fix: count stalls only after interpolation steps. Now 3-6 iterations.
- **Wrong platform assumption:** the AI proposed x87 `f2xm1/fyl2xp1` assembly to speed up `expl`. It failed to compile ("impossible constraint"): the host is AArch64. Fix: portable `std::` calls plus discount-factor recurrence.
- **Overflow:** iso-elastic demand anchored at curve price overflowed Decimal128. Fix: anchor P0 at fair value.
- **Zero-day exponent:** discounting with 30E/360 days made Mar 30→31 zero time, so YTM was undefined. Fix: actual-day exponents, regression test added.
