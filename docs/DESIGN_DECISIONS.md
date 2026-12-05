# Design Decisions — what was built, and why

This file explains every major choice in the repository, in the order a reviewer meets them.

## 1. Language, build and test harness
| Choice | Why |
|---|---|
| **C++20, GCC/Clang, CMake + Makefile** | The brief asks for C++20. `std::jthread`, `<=>`, designated layouts and `constexpr` keep the code short without extra libraries. CMake builds it; the Makefile gives one-word commands (`make run`). |
| **`-O3 -Wall -Wextra -Werror`** | Required, and it catches real bugs. A `snprintf` truncation warning on the date formatter was fixed because `-Werror` stopped the build. |
| **Own test harness (`tests/test_framework.hpp`)** | The build must work offline in an air-gapped evaluator. GoogleTest would need FetchContent or a vendored copy. A 150-line header covers `TEST`, `CHECK`, `CHECK_NEAR`, `REQUIRE`, `CHECK_THROWS` and a deterministic RNG for property tests. |
| **4 test executables under CTest** | One per concern (arithmetic, calendar/day count, pricing, adversarial), so a failure points straight at the faulty layer. |

## 2. Numbers: why Decimal128 on `__int128`
- `double` cannot represent 0.1, so ledger sums drift. The test that adds a million `0.000001` values must give exactly `1`.
- **Scale 10^12** gives 12 exact decimal places, finer than a millionth of a paisa on a 1e9 face, and still leaves about 26 integer digits (`__int128` max ≈ 1.7e38).
- **Multiply/divide use a 256-bit intermediate** (`mul_u128`, `div_round_u256_*`), so there is exactly one rounding step per operation. Doing `a*b` in 128 bits would overflow for ordinary values (1e9 face × 1e12 scale × 1e12 scale).
- **Banker's rounding (half-to-even)** is done with integer comparisons, not the FPU rounding mode, so results do not depend on machine or compiler flags. It also avoids the upward bias of half-up rounding over millions of operations.
- **Overflow throws** (`FixedPointOverflow`) via `__builtin_add/sub/mul_overflow` and range checks. Silent wraparound would be a wrong price.
- **Where floating point is allowed:** only `exp`/`log1p`/`pow`. Each discounted cash flow is converted straight back to Decimal128. Accrued interest, coupons, sums and `Clean = Dirty − AI` are pure integer arithmetic, so the identity `Dirty = Clean + AI` holds with **zero** error, not merely ≤ 1e-11.

## 3. Calendar, schedules and day counts
- **Dates are serial day numbers** (Howard Hinnant's civil algorithms): O(1) conversion and exact leap-year handling, with no time zones or `std::tm` quirks.
- **End-of-month rule:** if the anchor date is a month-end, every generated date is a month-end (Feb 28/29, Aug 31). Quasi dates are always computed *from the anchor* (`anchor ± k·step`), never by stepping from the previous date, so 31 → 30 → 28 drift is impossible.
- **Front stubs roll backward from maturity** (the market default); **back stubs roll forward from issue**. Short stubs stay separate; long stubs are merged with the next or previous period.
- **ACT/ACT ICMA stubs** are measured against their *notional quasi-coupon periods*. A long stub spans two quasi periods, so its coupon is `Σ overlap/(f·quasi_days)`. `for_each_quasi_segment` handles regular, short, long and zero-coupon periods with one loop.
- **30/360 US** implements the SIA rules in the exact order (last-Feb handling first). The tests pin the known cases, e.g. Feb 29 → Aug 31 = 180 days.
- **Accrual dates are unadjusted; payment dates are rolled.** This is the street convention for bonds, so a weekend coupon does not change the coupon amount.
- **Discount exponents use actual days.** A 30E/360 numerator can be 0 over a real calendar day (Mar 30 → Mar 31); the adversarial suite found this. With actual days the price always depends on yield. Accrued interest still uses the bond's own convention.

## 4. Holiday calendars
- **Rule-based for any year:** US (SIFMA/NYSE holidays with Saturday→Friday and Sunday→Monday observance, Juneteenth from 2022), TARGET2, and India's fixed national holidays. Easter (for Good Friday and Easter Monday) uses the Meeus/Jones/Butcher algorithm. This satisfies "no hardcoded lookups" for anything that follows a rule.
- **Exchange holiday files (`--holidays data/holidays.csv`)** cover what no rule can predict: Holi, Diwali, Eid and other moving festivals are announced yearly by NSE/RBI. The shipped file contains NSE 2025 and the official 2026 Debt-segment circular (NSE/DS/71968). Lists are loaded once, kept sorted and looked up with `binary_search`. They are read-only while the threads run, so no locks are needed.
- **ModifiedFollowing** is tested on the hard case: Good Friday followed by Easter Monday at a month-end rolls *back* to Thursday.

## 5. Pricing and the solver
- **Prices per 100 face** (market quoting) keep magnitudes bounded (≤ ~1e4), so the 12-dp quantum stays meaningful. Position values (DV01, accrued, revenue) are scaled by face separately.
- **Discount-factor recurrence:** for regular periods `DF_i = DF_{i−1}·v⁻¹`, so each price evaluation needs one or two transcendental calls instead of one per cash flow. This matters on AArch64, where `long double` is software binary128 (~400 ns per `expl`). The relative drift is below 1e-16 over 600 periods.
- **Newton–Brent hybrid:** Newton converges quadratically but can jump out of range or oscillate where the derivative flattens (very high yields, 1-day bonds). Brent's method always converges but is slower. The hybrid keeps a sign-changing bracket `[−50%, 500%]`:
  - It takes the Newton step only if the step stays inside the bracket and contracts at least 2×.
  - Otherwise it uses inverse-quadratic or secant interpolation, and forces bisection after two stalls.
  - Result: typically 3–6 iterations, provably finite, never diverges. The round-trip error is about 1e-29.
- **Risk** comes from analytic first and second derivatives of the same kernel, so duration, convexity and DV01 are consistent with the price by construction. The tests also compare them with finite differences.

## 6. Callable bonds and yield-to-worst
- Each live call (after settlement, before maturity) becomes a **redemption scenario**: the same schedule, truncated at the call date, redeeming at the call price. A call between coupon dates pays the coupon accrued so far, which matches how US/Indian NCD indentures settle.
- **Curve-priced bonds:** the issuer exercises the option that is cheapest for it, so the reported price is the **price-to-worst** (the minimum over scenarios). **Market-priced bonds:** the quoted price is fixed and a yield is solved for each scenario.
- **YTW = minimum yield over all scenarios.** The *workout date* is the scenario that achieves it. Risk and demand analytics use the workout scenario, as desks do for callables.
- A scenario whose implied yield would exceed +500% can never be the minimum, so it is skipped rather than treated as an error. This came from adversarial testing: a call 4 days out on a 40% coupon bond.
- **Invariant:** YTW ≤ YTM and price-to-worst ≤ every scenario price. This is checked at runtime and in tests, including about 2,500 adversarial callables.
- **Not modelled on purpose:** option value under rate volatility (OAS or a lattice). Yield-to-worst is the convention the brief and Indian corporate bond desks use; a Hull–White lattice would be the next step.

## 7. Demand elasticity
- **Iso-elastic** `Q = Q0 (P/P0)^−η` is the textbook constant-elasticity form (ε = −η). **Semi-elastic in yield** `Q = Q0 e^{β(y − y_bench)}` models investors buying more when the bond yields more than its benchmark; its price elasticity is `−β/ModDur`. That links demand directly to duration: long bonds are less price-elastic per unit of β.
- **P0 is anchored at the bond's fair value** (curve + spread). Anchoring at the benchmark price produced quantities above 1e40 for 50-year, 50%-yield bonds and overflowed Decimal128. That bug is recorded in the audit log.
- Every bond reports **both** the analytic elasticity and a central finite difference, so the evaluator can see the formula is right, not just trust it.

## 8. Concurrency and determinism
- **Work partitioning with one relaxed atomic cursor:** workers `fetch_add(64)` to claim chunks. There are no locks or queues, and balancing is automatic (long bonds cost more than T-bills).
- **Index-addressed output slots:** result `i` is written to `out[i]`, so the output order equals the input order no matter which thread finished first. No sort is needed.
- **Bitwise determinism:** each bond is computed by a single thread with no shared mutable state, and the floating-point operation order is fixed, so 1, 3 and 16 threads produce identical FNV-1a fingerprints.
- **The thread count respects the cgroup CPU quota** (`/sys/fs/cgroup/cpu.max`). Oversubscribing a 1-vCPU container with 16 threads made p99 latency explode.

## 9. Outputs, report and CI
- **Table + JSON + CSV:** the table is for humans, JSON for systems (nested demand block), CSV for spreadsheets. Errors are reported per bond and never abort a batch.
- **`output/report.html`:** one self-contained file with no JavaScript, CDN or fonts, so it opens offline. It has print CSS (A4 landscape), summary cards, the invariant table, the benchmark and the valuation table with YTW and workout. Use *Print → Save as PDF* for a defense handout.
- **GitHub Actions** runs `make run` and `docker build && docker run` on x86-64 for every push. This proves the Docker path, which could not be tested in the 1-vCPU AArch64 sandbox, and gives the README badge.
- **Docker:** the base image is pinned by digest and the toolchain by exact Debian versions, with a multi-stage build. The image build itself runs the test gate, so a broken invariant cannot produce an image.

## 10. Honest limits
- The India rule-based calendar contains only fixed-date holidays; festival dates come from the file and must be refreshed yearly.
- There is no ex-dividend (record-date) period, and no floating-rate notes, sinking funds or inflation linkers.
- Benchmarks are given for two environments, the 1-vCPU AArch64 sandbox and GitHub's x86-64 runner. Both are labelled, and neither number is extrapolated.
