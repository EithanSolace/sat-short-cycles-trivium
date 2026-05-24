#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Cipher transition specification used by the SAT encoders.
// State bits are indexed from 1..n in the mathematical description.
struct TriviumSpec {
  // Number of state bits (Trivium uses 288).
  int n = 288;
  // updates[i] is the list of monomials whose XOR equals next-state bit i.
  // A monomial is represented as a list of source indices:
  //   - size 1 => linear term (just copy that bit)
  //   - size >1 => non-linear AND of those bits
  std::vector<std::vector<std::vector<int>>> updates;
};

// Which SAT backend to invoke.
enum class SolverKind { kMiniSat, kCryptoMiniSat };
// Which encoding strategy this experimental group uses.
enum class EncodingKind { kBase, kDirectXor, kPreElim };
// Result status returned by the solver wrapper.
enum class SolveStatus { kSat, kUnsat, kTimeout };

struct SolverConfig {
  // Solver binary family.
  SolverKind kind = SolverKind::kMiniSat;
  // Executable path, e.g. "minisat" or "cryptominisat5".
  std::string path = "minisat";
  // Thread count (used by CryptoMiniSat).
  int threads = 1;
};

struct GroupConfig {
  // CSV/display label of experiment group.
  std::string name;
  // SAT encoding variant used in this group.
  EncodingKind encoding = EncodingKind::kBase;
  // Backend solver configuration.
  SolverConfig solver;
};

struct SolveResult {
  // SAT/UNSAT/timeout.
  SolveStatus status = SolveStatus::kUnsat;
  // 1-indexed model assignment (model[var_id] in {0,1}).
  // Empty when UNSAT/timeout.
  std::vector<uint8_t> model;
  // Peak RSS (KB) captured via /usr/bin/time.
  std::size_t peak_memory_kb = 0;
};

struct RunRow {
  // Current layer depth k.
  int k = 0;
  // Number of cycles whose minimal period is exactly k.
  int cycles_exact_k = 0;
  // End-to-end elapsed seconds for this k.
  double elapsed_sec = 0.0;
  // Maximum peak memory seen while enumerating this k.
  std::size_t peak_memory_kb = 0;
  // True when timeout hit before finishing enumeration for this k.
  bool timed_out = false;
};

struct GroupRunResult {
  // Group label copied from GroupConfig.
  std::string group_name;
  // Repeat index (1-based in current CLI flow).
  int run_idx = 0;
  // One row per attempted k.
  std::vector<RunRow> rows;
};
