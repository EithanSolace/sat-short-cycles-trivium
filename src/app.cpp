#include "app.h"

#include "core_types.h"
#include "runner.h"
#include "trivium.h"

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

// Print command line help and accepted options.
void PrintUsage() {
  std::cout
      << "Usage: short_cycles_sat [--k-min <int>] [--k-max <int>] [--repeats <int>] [--k-timeout-sec <int>]\n"
      << "                        [--threads-cms <int>] [--out-dir <path>] [--tmp <path>]\n"
      << "                        [--skip-control] [--skip-exp1] [--skip-exp2]\n"
      << "Runs Trivium experiment in order: control, exp1, exp2 (repeated).\n";
}

}  // namespace

int RunCliApp(int argc, char** argv) {
  /*
  CLI orchestration flow
  ----------------------
  1) Parse flags / validate.
  2) Build 1 cipher spec + N experiment groups.
  3) For each repeat, run groups in fixed order.
  4) Stream per-k rows to layer_details.csv.
  5) Stream per-group-per-run summary to run_summary.csv.
  6) Continuously refresh average_summary.csv from all completed runs.
  */

  // Default experiment parameters (can be overridden via CLI options).
  int k_min = 1;
  int k_max = 24;
  int repeats = 10;
  int k_timeout_sec = 0;
  int threads_cms = 8;
  std::filesystem::path out_dir = "results/trivium";
  std::filesystem::path tmp_dir = ".tmp/trivium";
  bool skip_control = false;
  bool skip_exp1 = false;
  bool skip_exp2 = false;

  // Minimal manual CLI parsing: unknown option or missing value => usage + exit.
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--k-min" && i + 1 < argc) {
      k_min = std::stoi(argv[++i]);
    } else if (arg == "--k-max" && i + 1 < argc) {
      k_max = std::stoi(argv[++i]);
    } else if (arg == "--repeats" && i + 1 < argc) {
      repeats = std::stoi(argv[++i]);
    } else if (arg == "--k-timeout-sec" && i + 1 < argc) {
      k_timeout_sec = std::stoi(argv[++i]);
    } else if (arg == "--threads-cms" && i + 1 < argc) {
      threads_cms = std::stoi(argv[++i]);
    } else if (arg == "--out-dir" && i + 1 < argc) {
      out_dir = argv[++i];
    } else if (arg == "--tmp" && i + 1 < argc) {
      tmp_dir = argv[++i];
    } else if (arg == "--skip-control") {
      skip_control = true;
    } else if (arg == "--skip-exp1") {
      skip_exp1 = true;
    } else if (arg == "--skip-exp2") {
      skip_exp2 = true;
    } else {
      PrintUsage();
      return 1;
    }
  }

  // Basic parameter sanity checks.
  if (k_min <= 0 || k_max < k_min || repeats <= 0 || k_timeout_sec < 0 || threads_cms <= 0) {
    PrintUsage();
    return 1;
  }

  // Check if all groups would be skipped
  if (skip_control && skip_exp1 && skip_exp2) {
    std::cerr << "Error: Cannot skip all experiment groups (--skip-control --skip-exp1 --skip-exp2).\n";
    PrintUsage();
    return 1;
  }

  // Build cipher specification once; reused by all groups/runs.
  const TriviumSpec cipher = MakeTrivium();
  std::vector<GroupConfig> groups;
  groups.reserve(3);
  // Group order is: control (if enabled) -> exp1 -> exp2
  if (!skip_control) {
    groups.push_back(GroupConfig{"control_minisat_base", EncodingKind::kBase, SolverConfig{SolverKind::kMiniSat, "minisat", 1}});
  }
  if (!skip_exp1) {
    groups.push_back(GroupConfig{"exp1_cryptominisat_direct_xor", EncodingKind::kDirectXor, SolverConfig{SolverKind::kCryptoMiniSat, "cryptominisat5", threads_cms}});
  }
  if (!skip_exp2) {
    groups.push_back(GroupConfig{"exp2_cryptominisat_preelim", EncodingKind::kPreElim, SolverConfig{SolverKind::kCryptoMiniSat, "cryptominisat5", threads_cms}});
  }

  // Results
  std::vector<GroupRunResult> all_runs;
  all_runs.reserve(static_cast<size_t>(repeats * groups.size()));
  // Ensure output and temporary directories exist.
  std::filesystem::create_directories(out_dir);
  std::filesystem::create_directories(tmp_dir);
  const auto details_csv = out_dir / "layer_details.csv";
  const auto run_summary_csv = out_dir / "run_summary.csv";
  const auto avg_summary_csv = out_dir / "average_summary.csv";

  // CSV #1: one row per (run, group, k).
  std::ofstream details_out(details_csv);
  details_out << "run,group,k,cycles_exact_k,elapsed_sec,peak_memory_kb,status\n";
  details_out.flush();

  // CSV #2: one row per (run, group), aggregating all finished k in that run.
  std::ofstream summary_out(run_summary_csv);
  summary_out << "run,group,total_cycles,total_elapsed_sec,peak_memory_kb\n";
  summary_out.flush();

  // Show in CLI so that you know it's working.
  std::cout << "Running Trivium experiment: repeats=" << repeats << ", k=" << k_min << ".." << k_max << "\n";
  // Round-robin execution: for each repeat, execute all groups in fixed order.
  for (int run = 1; run <= repeats; ++run) {
    for (const auto& g : groups) {
      std::cout << "[run " << run << "/" << repeats << "] " << g.name << "...\n";
      GroupRunResult gr =
          RunGroupOnce(cipher, g, run, k_min, k_max, k_timeout_sec, tmp_dir / g.name, [&](const RunRow& row) {
            // Live progress for one finished k-layer.
            std::cout << "  k=" << row.k << " cycles_exact_k=" << row.cycles_exact_k
                      << " elapsed_sec=" << std::fixed << std::setprecision(6) << row.elapsed_sec
                      << " peak_memory_kb=" << row.peak_memory_kb << " status=" << (row.timed_out ? "timeout" : "ok")
                      << "\n";
            std::cout.flush();

            // Persist layer-level details incrementally so partial progress is never lost.
            details_out << run << "," << g.name << "," << row.k << "," << row.cycles_exact_k << ","
                        << std::fixed << std::setprecision(6) << row.elapsed_sec << "," << row.peak_memory_kb << ","
                        << (row.timed_out ? "timeout" : "ok") << "\n";
            details_out.flush();
          });
      all_runs.push_back(gr);
      std::cout << "  total_elapsed_sec=" << std::fixed << std::setprecision(6) << TotalElapsed(gr)
                << " total_cycles=" << TotalCycles(gr)
                << " peak_memory_kb=" << PeakMemory(gr) << "\n";

      // Persist run-level aggregate right after group finishes.
      summary_out << run << "," << g.name << "," << TotalCycles(gr) << ","
                  << std::fixed << std::setprecision(6) << TotalElapsed(gr) << "," << PeakMemory(gr) << "\n";
      summary_out.flush();
      // CSV #3: Keep average summary up to date after every completed group.
      WriteAverageSummaryCsv(avg_summary_csv, all_runs, groups, k_min, k_max);
    }
  }

  details_out.close();
  summary_out.close();
  // Final rewrite to guarantee the average file reflects full run set.
  WriteAverageSummaryCsv(avg_summary_csv, all_runs, groups, k_min, k_max);

  std::cout << "\n=== AVERAGES ===\n";
  for (const auto& g : groups) {
    double sum_cycles = 0.0;
    double sum_elapsed = 0.0;
    double sum_peak = 0.0;
    int cnt = 0;
    for (const auto& r : all_runs) {
      if (r.group_name != g.name) continue;
      sum_cycles += static_cast<double>(TotalCycles(r));
      sum_elapsed += TotalElapsed(r);
      sum_peak += static_cast<double>(PeakMemory(r));
      ++cnt;
    }
    if (cnt == 0) continue;
    std::cout << g.name
              << " avg_total_cycles=" << std::fixed << std::setprecision(3) << (sum_cycles / cnt)
              << " avg_total_elapsed_sec=" << std::fixed << std::setprecision(6) << (sum_elapsed / cnt)
              << " avg_peak_memory_kb=" << std::fixed << std::setprecision(3) << (sum_peak / cnt) << "\n";
  }

  std::cout << "\nWrote:\n"
            << "  " << details_csv << "\n"
            << "  " << run_summary_csv << "\n"
            << "  " << avg_summary_csv << "\n";
  return 0;
}
