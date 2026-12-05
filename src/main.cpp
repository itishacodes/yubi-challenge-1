// main.cpp — CLI entrypoint: batch valuation, invariant verification and latency benchmark.
//
//   bond_engine [--bonds FILE] [--curves FILE] [--out-dir DIR] [--threads N]
//               [--bench N] [--no-verify] [--no-table] [--quiet]
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "engine.hpp"

using namespace yubi;

namespace {

struct Options {
  std::string bonds = "data/sample_bonds.csv";
  std::string curves = "data/yield_curves.csv";
  std::string out_dir = "output";
  std::string holidays;  // optional exchange holiday file (calendar,date,description)
  unsigned threads = 0;  // 0 = hardware concurrency
  size_t bench = 0;
  bool verify = true;
  bool table = true;
  bool scaling = false;  // also run a 1-thread baseline
};

// CPU budget actually available to this process: min(hardware threads, cgroup v2 quota).
unsigned effective_cpus() {
  unsigned hw = std::max(1u, std::thread::hardware_concurrency());
  if (FILE* f = std::fopen("/sys/fs/cgroup/cpu.max", "r")) {
    char quota[32] = {0};
    long period = 0;
    if (std::fscanf(f, "%31s %ld", quota, &period) == 2 && std::string(quota) != "max" && period > 0) {
      const long q = std::atol(quota);
      if (q > 0) hw = std::min<unsigned>(hw, static_cast<unsigned>(std::max(1L, (q + period - 1) / period)));
    }
    std::fclose(f);
  }
  return hw;
}

void usage() {
  std::puts(
      "usage: bond_engine [--bonds FILE] [--curves FILE] [--holidays FILE] [--out-dir DIR] [--threads N]\n"
      "                   [--bench N] [--bench-scaling] [--no-verify] [--no-table]");
}

Options parse_args(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) { usage(); std::exit(2); }
      return argv[++i];
    };
    if (a == "--bonds") o.bonds = next();
    else if (a == "--curves") o.curves = next();
    else if (a == "--out-dir") o.out_dir = next();
    else if (a == "--holidays") o.holidays = next();
    else if (a == "--threads") o.threads = static_cast<unsigned>(std::stoul(next()));
    else if (a == "--bench") o.bench = std::stoull(next());
    else if (a == "--verify") o.verify = true;
    else if (a == "--no-verify") o.verify = false;
    else if (a == "--no-table") o.table = false;
    else if (a == "--bench-scaling") o.scaling = true;
    else if (a == "-h" || a == "--help") { usage(); std::exit(0); }
    else { std::fprintf(stderr, "unknown argument: %s\n", a.c_str()); usage(); std::exit(2); }
  }
  return o;
}

double percentile(const std::vector<uint32_t>& sorted, double p) {
  if (sorted.empty()) return 0.0;
  const size_t idx = std::min(sorted.size() - 1, static_cast<size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5));
  return static_cast<double>(sorted[idx]) / 1000.0;  // ns -> us
}

BenchRow bench_run(const std::vector<BondRecord>& bonds, const CurveSet& curves, unsigned threads) {
  std::vector<uint32_t> lat;
  const auto t0 = std::chrono::steady_clock::now();
  const auto res = value_batch(bonds, curves, threads, &lat);
  const auto t1 = std::chrono::steady_clock::now();
  const double wall = std::chrono::duration<double>(t1 - t0).count();
  std::sort(lat.begin(), lat.end());
  size_t errors = 0;
  for (const auto& r : res) errors += r.ok ? 0 : 1;
  BenchRow b;
  b.threads = threads;
  b.bonds = bonds.size();
  b.wall_s = wall;
  b.p50_us = percentile(lat, 0.50);
  b.p95_us = percentile(lat, 0.95);
  b.p99_us = percentile(lat, 0.99);
  b.max_us = lat.empty() ? 0.0 : lat.back() / 1000.0;
  b.bonds_per_sec = static_cast<double>(bonds.size()) / wall;
  b.errors = errors;
  return b;
}

}  // namespace

int main(int argc, char** argv) {
  const Options opt = parse_args(argc, argv);
  const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
  const unsigned threads = opt.threads ? opt.threads : effective_cpus();
  int exit_code = 0;

  try {
    std::printf("==============================================================================\n");
    std::printf(" Yubi High-Precision Bond Pricing Engine  |  Decimal128 (__int128, 1e-12, half-even)\n");
    std::printf(" threads=%u  hardware_concurrency=%u  cgroup_cpu_budget=%u\n", threads, hw, effective_cpus());
    std::printf("==============================================================================\n");

    if (!opt.holidays.empty()) {
      const size_t n = load_holiday_file(opt.holidays);
      std::printf("[load] %zu exchange holidays from %s (US=%zu EU=%zu IN=%zu)\n", n, opt.holidays.c_str(),
                  custom_holiday_count(Calendar::US), custom_holiday_count(Calendar::EU), custom_holiday_count(Calendar::IN));
    }
    const CurveSet curves = load_curves_csv(opt.curves);
    const std::vector<BondRecord> bonds = load_bonds_csv(opt.bonds);
    std::printf("[load] %zu curves from %s, %zu bonds from %s\n", curves.size(), opt.curves.c_str(), bonds.size(),
                opt.bonds.c_str());

    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<ValuationResult> results = value_batch(bonds, curves, threads);
    const double val_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    size_t ok = 0;
    for (const auto& r : results) ok += r.ok ? 1 : 0;
    std::printf("[value] %zu/%zu bonds valued in %.3f ms (prices per 100 face; SRC: CRV=curve+spread, MKT=market clean)\n\n",
                ok, results.size(), val_ms);
    if (opt.table) print_table(std::cout, results, bonds);
    std::cout.flush();

    {  // exchange holiday file coverage: warn (never fail) when rolled payments run past its last year
      std::vector<std::string> ids;
      int year = 0;
      for (const auto& r : results) {
        if (r.holiday_coverage_year > 0) { ids.push_back(r.id); year = r.holiday_coverage_year; }
      }
      if (!ids.empty()) {
        std::printf("\n[warn] %zu bonds roll payment dates after %d, the last year in the exchange holiday file;\n"
                    "       later festival holidays are unknown, so those rolls use rule-based holidays only:\n       ",
                    ids.size(), year);
        for (size_t i = 0; i < ids.size() && i < 8; ++i) std::printf("%s%s", i ? ", " : "", ids[i].c_str());
        std::printf("%s\n", ids.size() > 8 ? ", ..." : "");
      }
    }

    std::filesystem::create_directories(opt.out_dir);
    write_json(opt.out_dir + "/valuations.json", results);
    write_csv(opt.out_dir + "/valuations.csv", results);
    std::printf("\n[export] %s/valuations.json, %s/valuations.csv\n", opt.out_dir.c_str(), opt.out_dir.c_str());

    std::optional<InvariantReport> inv;
    std::vector<BenchRow> bench_rows;
    if (opt.verify) {
      const InvariantReport rep = verify_invariants(bonds, results, curves, threads);
      inv = rep;
      std::printf("\n[verify] invariants over %zu sample bonds\n", rep.bonds);
      std::printf("  Dirty == Clean + Accrued (<=1e-11)     : %s (%zu failures)\n", rep.identity_fail ? "FAIL" : "PASS", rep.identity_fail);
      std::printf("  YTM round-trip (<=1e-10)               : %s (%zu failures)\n", rep.roundtrip_fail ? "FAIL" : "PASS", rep.roundtrip_fail);
      std::printf("  Strict price-yield monotonicity        : %s (%zu failures)\n", rep.monotonic_fail ? "FAIL" : "PASS", rep.monotonic_fail);
      std::printf("  Demand elasticity law + FD (<=1e-6)    : %s (%zu failures)\n", rep.elasticity_fail ? "FAIL" : "PASS", rep.elasticity_fail);
      std::printf("  Yield-to-worst <= yield-to-maturity    : %s (%zu callable bonds)\n", rep.ytw_fail ? "FAIL" : "PASS", rep.callable);
      std::printf("  Call option >= 0, lattice <= PTW       : %s (%zu failures)\n", rep.tree_fail ? "FAIL" : "PASS", rep.tree_fail);
      std::printf("  No NaN / Inf / overflow                : %s (%zu failures)\n", rep.nonfinite_fail ? "FAIL" : "PASS", rep.nonfinite_fail);
      std::printf("  Valuation errors                       : %zu\n", rep.valuation_errors);
      std::printf("  Bitwise determinism (alt thread count) : %s\n", rep.deterministic ? "PASS" : "FAIL");
      std::printf("  OVERALL                                : %s\n", rep.passed() ? "PASS" : "FAIL");
      if (!rep.passed()) exit_code = 1;
    }

    if (opt.bench > 0) {
      std::vector<std::string> ids;
      for (const auto& [id, c] : curves) ids.push_back(id);
      const auto gen0 = std::chrono::steady_clock::now();
      const std::vector<BondRecord> synth = generate_bonds(opt.bench, 0x5EEDB0DDULL, false, ids);
      const double gen_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gen0).count();
      std::printf("\n[bench] %zu synthetic bonds generated in %.1f ms (full pipeline per bond: schedule ->\n"
                  "        accrued -> Decimal128 dirty price -> Newton-Brent YTM -> risk -> demand elasticity)\n",
                  synth.size(), gen_ms);
      std::printf("  %-8s %10s %10s %10s %10s %10s %14s %7s\n", "threads", "wall(s)", "p50(us)", "p95(us)", "p99(us)",
                  "max(us)", "bonds/sec", "errors");
      std::vector<unsigned> configs = {threads};
      if (opt.scaling && threads > 1) configs.insert(configs.begin(), 1u);
      for (unsigned t : configs) {
        const BenchRow b = bench_run(synth, curves, t);
        bench_rows.push_back(b);
        std::printf("  %-8u %10.3f %10.2f %10.2f %10.2f %10.2f %14.0f %7zu\n", b.threads, b.wall_s, b.p50_us, b.p95_us,
                    b.p99_us, b.max_us, b.bonds_per_sec, b.errors);
      }
    }
    char env[256];
    std::snprintf(env, sizeof env, "Environment: %s, threads=%u, hardware_concurrency=%u, cgroup CPU budget=%u, compiler GCC %d.%d",
#if defined(__x86_64__)
                  "x86-64",
#elif defined(__aarch64__)
                  "AArch64",
#else
                  "unknown arch",
#endif
                  threads, hw, effective_cpus(), __GNUC__, __GNUC_MINOR__);
    write_html(opt.out_dir + "/report.html", results, bonds, inv ? &*inv : nullptr, bench_rows, env);
    std::printf("\n[report] %s/report.html (printable)\n", opt.out_dir.c_str());
  } catch (const std::exception& e) {
    std::fprintf(stderr, "fatal: %s\n", e.what());
    return 2;
  }
  return exit_code;
}
