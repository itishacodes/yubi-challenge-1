# Defense Cheat Sheet — Problem 1: High-Precision Bond Pricing Engine
Itisha Maheshwari · VIT Bhopal University · 23BCE10851

## 1. The math in one place
| Item | Formula | Where |
|---|---|---|
| Number type | `value = raw / 10^12`, `raw` = signed `__int128` (±1.7e26 range) | `fixed_point.hpp` |
| Multiply / divide | 128×128 → 256-bit product, divide by 10^12 (or by b), **one** round-half-even | `mul_u128`, `div_round_*` |
| 30/360 US | D1 = last-Feb → 30; both last-Feb → D2 = 30; D2 = 31 & D1 ≥ 30 → 30; D1 = 31 → 30; `days = 360ΔY + 30ΔM + ΔD` | `thirty360_us_days` |
| 30E/360 | D1, D2 = 31 → 30 | `thirty360_eu_days` |
| ACT/ACT ICMA accrual | `AI = 100·c · Σ overlap_days / (f · quasi_period_days)` (long stub = 2 quasi periods) | `accrual_amount` |
| Discount exponent | `t_1 = actual days(settle→next) / actual days(period)`, `t_i = t_{i-1} + 1` (regular) | `period_fraction` |
| Dirty price | `P(y) = Σ CF_i · (1 + y/f)^(−t_i)`; each PV rounded to 1e-12, sum exact | `dirty_price` |
| Clean price | `Clean = Dirty − AI` (exact integer subtraction ⇒ identity error = 0) | `value_bond` |
| Derivatives | `P' = −Σ t_i·PV_i /(f·v)`, `P'' = Σ t_i(t_i+1)·PV_i /(f·v)²`, `v = 1 + y/f` | `price_derivs` |
| Risk | `ModDur = −P'/P`, `Mac = ModDur·v`, `Convexity = P''/P`, `DV01 = −P'·1e-4` | `risk_metrics` |
| Iso-elastic demand | `Q = Q0 (P/P0)^−η` ⇒ `ε = −η`; P0 = fair value at curve + spread | `demand_quantity` |
| Semi-elastic demand | `Q = Q0 e^{β(y − y_bench)}` ⇒ `ε = β·P/P' = −β/ModDur` | `demand_analytics` |
| Callable | scenario per live call: flows truncated at call date, redemption = call price (+ partial coupon); `PTW = min_s P_s(y)`, `YTW = min_s y_s` | `prepare_to_call`, `value_bond` |
| Shocks | `ΔQ/Q = Q(y ± 10/50bp)/Q − 1`; revenue impact `Q'P'/100 − QP/100` | `demand_analytics` |

**YTM solver (Newton–Brent hybrid).** Bracket `[a, b] = [−0.50, 5.00]` with `f(a) > 0 > f(b)` (price strictly decreasing).
Each iteration: shrink the bracket with the sign of `f(x)` → try Newton `x − f/f'` → accept only if it lands inside
`(a, b)` **and** `|2f| ≤ |Δx_prev · f'|` (it contracts at least 2×) → otherwise inverse-quadratic interpolation
(or secant) kept 5% away from the edges → if interpolation stalls twice, bisect. Stop when `|Δx| ≤ 1e-15·(1+|x|)`.
Typical: 3–6 iterations. Worst case is bounded by bisection (~50 steps), so it cannot diverge or loop forever.

**Why `long double` appears at all:** only for `exp`/`log1p`/`pow` (transcendentals). Each discounted cash flow is
rounded back into Decimal128 immediately; accrued interest, coupons, sums and clean price never touch floating point.

## 2. The 7 invariants (and how they are proven)
| # | Invariant | Proof |
|---|---|---|
| 1 | `|Dirty − (Clean + AI)| ≤ 1e-11` | exact by construction; checked every 3rd day × 5 conventions + 10k random bonds |
| 2 | Par bond: c = y on a coupon date ⇒ Clean = 100, AI = 0 | 5 day counts × 4 frequencies × 4 coupons (3%–40%), ≤ 1e-9 |
| 3 | `y₂ > y₁ ⇒ P(y₂) < P(y₁)` | 1,100-point yield grid, both float kernel and Decimal ledger |
| 4 | YTM round-trip ≤ 1e-10 for −5%…+50% | 20 bond shapes × 221 yields + 10k random bonds (worst 2.4e-29) |
| 5 | `ε_d ≤ 0`, analytic = finite difference (≤ 1e-6, relative if \|ε\| > 1) | both models × 4 parameters + 10k random bonds |
| 6 | Bitwise determinism | FNV-1a fingerprint of all outputs identical for 1, 16 and 3 threads |
| 7 | No NaN / Inf / overflow on adversarial input | 10k bonds: leap days, all 4 stubs, ZERO, 1 day–50 y, 0–40% coupons, face up to 1e9, ~2,500 callables |
| + | YTW ≤ YTM, price-to-worst ≤ every scenario | runtime verifier + premium/discount/expired-call tests |

Concurrency: workers take 64-bond chunks from one atomic counter (`fetch_add`, relaxed, no locks); result `i` is
written to slot `i` ⇒ output order = input order, independent of scheduling.

## 3. Bugs found and fixed (AI audit log)
1. **Solver stall counter** — Newton steps were counted as "bracket didn't halve", which disabled Newton after 3
   steps and forced bisection (40–54 iterations). Fix: count stalls only after interpolation steps → 3–6 iterations.
2. **Wrong platform assumption** — x87 `f2xm1/fyl2xp1` assembly was suggested to speed up `expl`; it does not
   compile on AArch64 (`long double` = software binary128 there). Fix: portable `std::` calls + recurrence
   `DF_i = DF_{i−1}·v⁻¹` for regular periods (one transcendental per price evaluation instead of n).
3. **Demand overflow** — iso-elastic demand anchored at the curve price gave `(P/P0)^−5 × 1e9` > Decimal128 range on
   50-year 50%-yield bonds. Fix: anchor P0 at the bond's fair value.
4. **Zero-day discount exponent** — with 30E/360 days, Mar 30 → Mar 31 is 0 days, so a 1-day bond had price
   independent of yield and YTM collapsed to −50%. Fix: exponents use actual days (ICMA yield convention), accrual
   keeps the bond's day count; regression test added.

5. **Unreachable call scenario** — a call 4 days out on a 40%-coupon bond needs a yield above +500% to match
   the price-to-worst, so the solver correctly reported "outside range" and the whole bond errored. Fix: such a
   scenario can never be the minimum yield → skip it (flag `ytm_capped` if it is the maturity leg).

## 4. Likely questions
- **Why not `double`?** 0.1 + 0.2 ≠ 0.3; summing a million 1e-6 amounts drifts. Decimal128 is exact (test proves it).
- **Why scale 1e12?** 12 dp is below a millionth of a paisa/cent on 1e9 face and leaves 26 integer digits.
- **Why is p99 ≫ p50?** Long-dated monthly and stub bonds have more flows and quasi-period walks; the box is 1 vCPU.
- **What breaks at 10×?** Transcendental throughput, per-bond allocations, CSV parsing → SoA + SIMD discounting,
  arenas, Arrow/Parquet memory-mapped input, NUMA-pinned workers.
- **Holidays?** US (SIFMA/NYSE rules with observance), TARGET2 and India fixed holidays are generated by rule,
  including Easter. Lunar festivals (Diwali, Holi, Eid) load from `data/holidays.csv` (NSE circular NSE/DS/71968).
- **Why yield-to-worst and not OAS?** YTW is the quoting convention for callable corporates/NCDs; OAS needs a
  rate-volatility model (Hull–White lattice) — next step.
