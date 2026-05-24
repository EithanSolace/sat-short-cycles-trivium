#include "runner.h"

#include "cnf.h"
#include "solver.h"
#include "trivium.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace {

/*
How to read this file (big picture)
---------------------------------------------------------------------------------------------------------------
Goal:
  For each k, enumerate all distinct cycles whose minimal period is exactly k and count them. 

Common SAT workflow:
  1) Build constraints that enforce "state after k backward steps equals current state".
  2) Ask SAT solver for one satisfying assignment. (Then we get a start state)
  3) Derive its minimal period m (m divides k).
  4) If m == k, count it as an exact-k cycle.
  5) Add blocker clauses so this start state and related states on the same cycle will not appear again.
  6) Repeat until UNSAT (all witnesses exhausted) or timeout.

Three encodings (kBase, kDirectXor, kPreElim):
  - IncrementalUnfoldedModel (use 'native_xor' variant to decide it's kBase encoding or kDirectXor encoding):
      Explicitly creates SAT vars for each timeline state bit.
  - IncrementalPreElimModel (the kPreElim encoding):
      Keeps states as linear forms over a base variable set and materializes non-linear gates only when needed.
---------------------------------------------------------------------------------------------------------------
*/

// Helper function: list divisors of k in ascending order.
std::vector<int> DivisorsAscending(int k) {
  std::vector<int> out;
  for (int d = 1; d <= k; ++d) {
    if (k % d == 0) out.push_back(d);
  }
  return out;
}

// Helper function: to read a state from the result.
std::vector<uint8_t> ReadStateBits(const SolveResult& result, const std::vector<int>& vars) {
  std::vector<uint8_t> bits(vars.size(), 0);
  for (size_t i = 0; i < vars.size(); ++i) bits[i] = result.model[vars[i]];
  return bits;
}

// Compare terminal state with states k-d steps earlier for each divisor d of k. First match is the minimal period.
int DetectCycleFactor(const SolveResult& result, const std::vector<std::vector<int>>& timeline_states, int k) {  
  const int terminal_idx = static_cast<int>(timeline_states.size()) - 1;
  const auto terminal_bits = ReadStateBits(result, timeline_states[terminal_idx]);
  for (int d : DivisorsAscending(k)) {
    const auto candidate_bits = ReadStateBits(result, timeline_states[terminal_idx - d]);
    if (candidate_bits == terminal_bits) return d;
  }
  throw std::runtime_error("Expected at least k as cycle factor");
}

void AddTransitionForward(Cnf* cnf,
                          const TriviumSpec& cipher,
                          const std::vector<int>& curr,
                          const std::vector<int>& next,
                          bool use_native_xor) {
  // Encode one forward transition "curr -> next".
  for (int bit = 1; bit <= cipher.n; ++bit) {
    const auto& update = cipher.updates[bit];

    // Pure shift bit: next[bit] == curr[bit-1].
    if (update.empty()) {
      if (use_native_xor) {
        cnf->AddXorClause({next[bit - 1], curr[bit - 2]}, false);
      } else {
        cnf->AddEqVarVar(next[bit - 1], curr[bit - 2]);
      }
      continue;
    }

    std::vector<int> terms;
    for (const auto& mono : update) {
      if (mono.size() == 1) {
        // Linear term: directly reuse source variable.
        terms.push_back(curr[mono[0] - 1]);
      } else {
        // Non-linear term: chain AND constraints to produce one auxiliary literal.
        std::vector<int> mono_lits;
        for (int idx : mono) mono_lits.push_back(curr[idx - 1]);
        int acc = mono_lits[0];
        for (size_t p = 1; p < mono_lits.size(); ++p) {
          const int out = cnf->NewVar();
          cnf->AddAndEq(out, acc, mono_lits[p]);
          acc = out;
        }
        terms.push_back(acc);
      }
    }
    if (use_native_xor) {
      // Native XOR mode: encode full parity equation directly.
      terms.push_back(next[bit - 1]);
      cnf->AddXorClause(std::move(terms), false);
    } else {
      // Base mode: materialize XOR result then equate to target bit.
      const int expr = BuildXorVar(cnf, terms);
      cnf->AddEqVarVar(next[bit - 1], expr);
    }
  }
}

struct IncrementalUnfoldedModel {
  const TriviumSpec& cipher;
  bool use_native_xor = false;
  Cnf base;
  // timeline_states is ordered from oldest to newest: s_-depth ... s0.
  std::vector<std::vector<int>> timeline_states;

  IncrementalUnfoldedModel(const TriviumSpec& c, bool native_xor) : cipher(c), use_native_xor(native_xor) {
    // Start with only s0; deeper history is appended incrementally when k grows.
    std::vector<int> s0(cipher.n, 0);
    for (int i = 0; i < cipher.n; ++i) s0[i] = base.NewVar();
    timeline_states.push_back(std::move(s0));
  }

  int Depth() const { return static_cast<int>(timeline_states.size()) - 1; }
  const std::vector<int>& StartState() const { return timeline_states.front(); }
  // Note: Terminal state is always s0!
  const std::vector<int>& TerminalState() const { return timeline_states.back(); }

  void ExtendDepthByOne() {
    // Create one older state s_-(depth+1) and connect it to current oldest via transition.
    std::vector<int> s_new(cipher.n, 0);
    for (int i = 0; i < cipher.n; ++i) s_new[i] = base.NewVar();
    AddTransitionForward(&base, cipher, s_new, timeline_states.front(), use_native_xor);
    timeline_states.insert(timeline_states.begin(), std::move(s_new));
  }
};

// One non-linear monomial is represented as:
//   1) an output column
//   2) its input forms
struct GateForm {
  int output_col = -1;
  std::vector<std::vector<uint8_t>> input_forms;
  //     ↓           ↓
  //     |           +--- XOR of elements
  //     +--------------- AND of elements
};

struct IncrementalPreElimModel {
  const TriviumSpec& cipher;
  const int n_state; // It should be 288 for Trivium.
  const int n_and_per_step; // It should be 3 for Trivium.
  int depth = 0;
  Cnf base;  
  std::vector<int> base_sat_vars; // Layout: [s0(0-287)][nonlinear gates(288+)].
  std::vector<GateForm> gates;
  std::vector<std::vector<std::vector<uint8_t>>> state_forms;
  //     ↓           ↓           ↓
  //     |           |           +--- column index (0 to new_cols-1)
  //     |           +--------------- bit index within state (0 to 287)
  //     +--------------------------- backward depth (0 for s0, 1 for s_{-1}, etc.)

  explicit IncrementalPreElimModel(const TriviumSpec& c)
      : cipher(c), n_state(c.n), n_and_per_step(CountNonLinearMonomialsPerStep(c)) {
    const int cols = n_state; // It should be 288 for Trivium.
    base_sat_vars.reserve(cols);
    for (int i = 0; i < cols; ++i) base_sat_vars.push_back(base.NewVar()); 

    // Initially, each s0 bit is just one-hot on its dedicated base variable.
    std::vector<std::vector<uint8_t>> s0(n_state, std::vector<uint8_t>(cols, 0)); // It should be s0(288, std::vector<uint8_t>(288, 0)) for Trivium.
    for (int i = 0; i < n_state; ++i) s0[i][i] = 1;
    state_forms.push_back(std::move(s0));
  }

  void ExtendDepthByOne() {
    // Expanding depth require extra columns (to represent new non-linear gates, 3 gates a depth for Trivium).
    const int old_cols = static_cast<int>(base_sat_vars.size());
    // For intuition:
    // depth == 0：new_cols = 288 (for s0)
    // depth == 1：new_cols = 288 + 1 × 3
    // depth == 2：new_cols = 288 + 2 × 3
    // ...
    const int new_cols = n_state + (depth + 1) * n_and_per_step; // So new_cols should be old_cols + 3 for Trivium.
    if (new_cols > old_cols) { // It should be satisfied at every step for Trivium.
      for (auto& step_forms : state_forms) {
        for (auto& row : step_forms) row.resize(new_cols, 0);
      }
      for (auto& gate : gates) {
        for (auto& in_form : gate.input_forms) in_form.resize(new_cols, 0);
      }
      for (int c = old_cols; c < new_cols; ++c) base_sat_vars.push_back(base.NewVar());
    }

    const auto& current = state_forms.back();
    std::vector<std::vector<uint8_t>> prev(n_state, std::vector<uint8_t>(new_cols, 0));
    const auto head_tail = InverseHeadTailPairsTrivium();
    std::unordered_set<int> tails;
    for (const auto& [h, t] : head_tail) {
      (void)h;
      tails.insert(t);
    }
    // Inverse shift for non-tail positions.
    for (int i = 1; i <= n_state - 1; ++i) {
      if (tails.find(i) != tails.end()) continue;
      prev[i - 1] = current[i];
    }
    // For tail positions, recover each tail bit from inverse equation at register head.
    int gate_local = 0;
    for (const auto& [head, tail] : head_tail) { // Let's say, [1, 288]
      const auto& update = cipher.updates[head]; // We get s1' = s288 xor (s287 & s286) xor s243 xor s69.
      std::vector<uint8_t> tail_form = current[head - 1]; // 1) We get s1'.
      bool saw_tail_linear_term = false;
      for (const auto& mono : update) {
        if (mono.size() == 1 && mono[0] == tail) {
          saw_tail_linear_term = true;
          continue;
        }
        if (mono.size() == 1) {
          // XOR-in known linear source form.
          const auto& src = prev[mono[0] - 1];
          for (int c = 0; c < new_cols; ++c) tail_form[c] ^= src[c]; // 3) We get s1' xor (s287 & s286) xor s243. 4) We get s1' xor (s287 & s286) xor s243 xor s69. That is s288!
        } else {
          // Non-linear monomial becomes one gate column; keep its input forms.
          const int out_col = n_state + depth * n_and_per_step + gate_local++;
          GateForm gate;
          gate.output_col = out_col;
          for (int idx : mono) gate.input_forms.push_back(prev[idx - 1]);
          gates.push_back(std::move(gate));
          tail_form[out_col] ^= 1; // 2) We get s1' xor (s287 & s286).
        }
      }
      if (!saw_tail_linear_term) throw std::runtime_error("Inverse equation missing dedicated tail term");
      prev[tail - 1] = std::move(tail_form);
    }
    if (gate_local != n_and_per_step) throw std::runtime_error("Inverse preelimination gate count mismatch");

    state_forms.push_back(std::move(prev));
    ++depth;
  }
};

/*
Unfolded model (direct timeline vars)
-------------------------------------
At depth k, we have variables for:
  s_-k, s_-(k-1), ... , s_-1, s0
and transition constraints between adjacent states.

Then we add endpoint equality s_-k == s0.
Each SAT model corresponds to a cycle candidate.

Why blockers are added to both `work` and `model->base`:
  - `work` avoids rediscovery within current k.
  - `model->base` carries exclusions forward so larger k reuse prior progress.
*/
RunRow RunOneKIncrementalUnfolded(const TriviumSpec& cipher,
                                  int k,
                                  const SolverConfig& solver,
                                  int k_timeout_sec,
                                  std::unordered_set<std::string>* globally_marked,
                                  const std::filesystem::path& solver_tmp_dir,
                                  IncrementalUnfoldedModel* model) {
  // Ensure base model contains enough history for this k.
  while (model->Depth() < k) model->ExtendDepthByOne();

  // `work` is per-k mutable copy; `model->base` keeps global blockers for reuse.
  Cnf work = model->base;
  const auto& s_start = model->StartState();
  const auto& s_terminal = model->TerminalState();  // s0

  for (int i = 0; i < cipher.n; ++i) {
    // Endpoint equality: s_-k == s0.
    if (model->use_native_xor) {
      work.AddXorClause({s_terminal[i], s_start[i]}, false);
    } else {
      work.AddEqVarVar(s_terminal[i], s_start[i]);
    }
  }

  const auto started = std::chrono::steady_clock::now();
  int exact_cycles = 0;
  std::size_t peak_memory_kb = 0;
  while (true) {
    int remain = 0;
    if (k_timeout_sec > 0) {
      const auto now = std::chrono::steady_clock::now();
      const double elapsed_so_far = std::chrono::duration_cast<std::chrono::duration<double>>(now - started).count();
      remain = std::max(1, static_cast<int>(std::ceil(k_timeout_sec - elapsed_so_far)));
      if (remain <= 0) return RunRow{k, exact_cycles, elapsed_so_far, peak_memory_kb, true};
    }

    // Enumerate all solutions by iterative SAT + blocker clauses.
    const SolveResult result = RunSolver(solver, work, solver_tmp_dir / ("k" + std::to_string(k)), remain);
    peak_memory_kb = std::max(peak_memory_kb, result.peak_memory_kb);
    if (result.status == SolveStatus::kTimeout) {
      const auto ended = std::chrono::steady_clock::now();
      const double elapsed = std::chrono::duration_cast<std::chrono::duration<double>>(ended - started).count();
      return RunRow{k, exact_cycles, elapsed, peak_memory_kb, true};
    }
    if (result.status == SolveStatus::kUnsat) break;

    const int m = DetectCycleFactor(result, model->timeline_states, k);
    if (m == k) ++exact_cycles;
    const int terminal_idx = static_cast<int>(model->timeline_states.size()) - 1;
    for (int j = 0; j < m; ++j) {
      const auto bits = ReadStateBits(result, model->timeline_states[terminal_idx - j]);
      const std::string key = BitsToKey(bits);
      if (globally_marked->insert(key).second) {
        // Add blocker to both current work CNF and persistent base CNF so
        // later k values never rediscover this state.
        AddBlockerUnfolded(&work, s_terminal, bits);
        AddBlockerUnfolded(&model->base, s_terminal, bits);
      }
    }
  }

  const auto ended = std::chrono::steady_clock::now();
  const double elapsed = std::chrono::duration_cast<std::chrono::duration<double>>(ended - started).count();
  return RunRow{k, exact_cycles, elapsed, peak_memory_kb, false};
}

uint8_t EvalLinearForm(const std::vector<uint8_t>& coeff, const std::vector<uint8_t>& base_assignment) {
  // Evaluate XOR of selected columns.
  uint8_t out = 0;
  for (size_t i = 0; i < coeff.size(); ++i) {
    if (coeff[i]) out ^= base_assignment[i];
  }
  return out;
}

/*
Pre-elimination model (symbolic linear forms)
---------------------------------------------
Instead of giving each historical state bit an explicit SAT variable, we keep:
  state_forms[d][bit] = XOR-linear combination over base variables
for s_-d.

Non-linear monomials cannot stay symbolic, so each one is represented by a
gate column (and then materialized into AND constraints before solving).

For a fixed k:
  - Build endpoint constraints linking symbolic s_-k to explicit endpoint vars.
  - Enforce endpoint vars == s0 vars, thus s_-k == s0.
  - Enumerate and block solutions exactly like unfolded model.
*/
RunRow RunOneKIncrementalPreElim(const TriviumSpec& cipher,
                                 int k,
                                 const SolverConfig& solver,
                                 int k_timeout_sec,
                                 std::unordered_set<std::string>* globally_marked,
                                 const std::filesystem::path& solver_tmp_dir,
                                 IncrementalPreElimModel* model) {
  // Grow symbolic inverse model up to requested depth.
  while (model->depth < k) model->ExtendDepthByOne();

  Cnf work = model->base;
  std::vector<int> s0_vars(cipher.n, 0);
  for (int i = 0; i < cipher.n; ++i) s0_vars[i] = model->base_sat_vars[i];

  // Convert a linear form into one SAT literal:
  //   - empty form => constant 0 (represented as -TrueVar)
  //   - single var => reuse
  //   - multi-var xor => introduce aux variable with native XOR constraint
  auto get_linear_lit = [&](const std::vector<uint8_t>& form) -> int {
    std::vector<int> vars;
    vars.reserve(form.size());
    for (size_t c = 0; c < form.size(); ++c) {
      if (form[c]) vars.push_back(model->base_sat_vars[static_cast<int>(c)]);
    }
    if (vars.empty()) return -work.TrueVar();
    if (vars.size() == 1) return vars[0];
    const int y = work.NewVar();
    vars.push_back(y);
    work.AddXorClause(std::move(vars), false);
    return y;
  };

  // Materialize each stored non-linear monomial as AND constraints.
  for (const auto& gate : model->gates) {
    std::vector<int> input_lits;
    input_lits.reserve(gate.input_forms.size());
    for (const auto& in_form : gate.input_forms) input_lits.push_back(get_linear_lit(in_form));
    const int out_var = model->base_sat_vars[gate.output_col];
    if (input_lits.size() == 1) {
      work.AddEqVarLit(out_var, input_lits[0]);
    } else {
      int acc = input_lits[0];
      for (size_t i = 1; i < input_lits.size(); ++i) {
        const bool last = (i + 1 == input_lits.size());
        const int and_out = last ? out_var : work.NewVar();
        work.AddAndEq(and_out, acc, input_lits[i]);
        acc = and_out;
      }
    }
  }

  // Endpoint constraints for this k: enforce s_-k == s0.
  for (int bit = 0; bit < cipher.n; ++bit) {
    const int lit_k = get_linear_lit(model->state_forms[k][bit]);
    work.AddEqVarLit(model->base_sat_vars[bit], lit_k);
  }

  const auto started = std::chrono::steady_clock::now();
  int exact_cycles = 0;
  std::size_t peak_memory_kb = 0;
  while (true) {
    int remain = 0;
    if (k_timeout_sec > 0) {
      const auto now = std::chrono::steady_clock::now();
      const double elapsed_so_far = std::chrono::duration_cast<std::chrono::duration<double>>(now - started).count();
      remain = std::max(1, static_cast<int>(std::ceil(k_timeout_sec - elapsed_so_far)));
      if (remain <= 0) return RunRow{k, exact_cycles, elapsed_so_far, peak_memory_kb, true};
    }

    const SolveResult result = RunSolver(solver, work, solver_tmp_dir / ("k" + std::to_string(k)), remain);
    peak_memory_kb = std::max(peak_memory_kb, result.peak_memory_kb);
    if (result.status == SolveStatus::kTimeout) {
      const auto ended = std::chrono::steady_clock::now();
      const double elapsed = std::chrono::duration_cast<std::chrono::duration<double>>(ended - started).count();
      return RunRow{k, exact_cycles, elapsed, peak_memory_kb, true};
    }
    if (result.status == SolveStatus::kUnsat) break;

    std::vector<uint8_t> base_assignment(model->base_sat_vars.size(), 0);
    for (size_t c = 0; c < model->base_sat_vars.size(); ++c) base_assignment[c] = result.model[model->base_sat_vars[c]];

    // Evaluate symbolic state form into concrete bits under current model assignment.
    auto eval_state = [&](int step_idx) {
      std::vector<uint8_t> bits(cipher.n, 0);
      for (int bit = 0; bit < cipher.n; ++bit) bits[bit] = EvalLinearForm(model->state_forms[step_idx][bit], base_assignment);
      return bits;
    };

    const auto terminal_bits = eval_state(0);
    int m = k;
    for (int d : DivisorsAscending(k)) {
      if (eval_state(d) == terminal_bits) {
        m = d;
        break;
      }
    }
    if (m == k) ++exact_cycles;

    for (int j = 0; j < m; ++j) {
      const auto bits = (j == 0) ? terminal_bits : eval_state(j);
      const std::string key = BitsToKey(bits);
      if (globally_marked->insert(key).second) {
        AddBlockerUnfolded(&work, s0_vars, bits);
        AddBlockerUnfolded(&model->base, s0_vars, bits);
      }
    }
  }

  const auto ended = std::chrono::steady_clock::now();
  const double elapsed = std::chrono::duration_cast<std::chrono::duration<double>>(ended - started).count();
  return RunRow{k, exact_cycles, elapsed, peak_memory_kb, false};
}

}  // namespace

GroupRunResult RunGroupOnce(const TriviumSpec& cipher,
                            const GroupConfig& group,
                            int run_idx,
                            int k_min,
                            int k_max,
                            int k_timeout_sec,
                            const std::filesystem::path& tmp_root,
                            const std::function<void(const RunRow&)>& on_row_finished) {
  // Execution policy:
  // one run uses one persistent incremental model, then sweeps k from low to high.
  // This makes later k cheaper because earlier constraints and blockers are reused.
  // One marked-state set per run/group: prevents duplicate counting across k.
  GroupRunResult result;
  result.group_name = group.name;
  result.run_idx = run_idx;
  std::unordered_set<std::string> marked_states;

  const auto run_tmp = tmp_root / ("run" + std::to_string(run_idx));
  if (group.encoding == EncodingKind::kPreElim) {
    // Pre-elimination path uses inverse symbolic model.
    IncrementalPreElimModel model(cipher);
    for (int k = k_min; k <= k_max; ++k) {
      RunRow row = RunOneKIncrementalPreElim(cipher, k, group.solver, k_timeout_sec, &marked_states, run_tmp / "preelim", &model);
      result.rows.push_back(row);
      if (on_row_finished) on_row_finished(row);
      if (row.timed_out) break;
    }
    return result;
  }

  const bool native_xor = (group.encoding == EncodingKind::kDirectXor);
  // Base/direct-xor path uses explicit unfolded timeline model.
  IncrementalUnfoldedModel model(cipher, native_xor);
  for (int k = k_min; k <= k_max; ++k) {
    RunRow row = RunOneKIncrementalUnfolded(cipher, k, group.solver, k_timeout_sec, &marked_states, run_tmp / (native_xor ? "direct-xor" : "base"), &model);
    result.rows.push_back(row);
    if (on_row_finished) on_row_finished(row);
    if (row.timed_out) break;
  }
  return result;
}

double TotalElapsed(const GroupRunResult& run) {
  // Sum elapsed time over completed k rows.
  double s = 0.0;
  for (const auto& r : run.rows) s += r.elapsed_sec;
  return s;
}

int TotalCycles(const GroupRunResult& run) {
  // Sum exact-k cycle counts over completed k rows.
  int c = 0;
  for (const auto& r : run.rows) c += r.cycles_exact_k;
  return c;
}

std::size_t PeakMemory(const GroupRunResult& run) {
  // Maximum peak memory among rows.
  std::size_t p = 0;
  for (const auto& r : run.rows) p = std::max(p, r.peak_memory_kb);
  return p;
}

void WriteAverageSummaryCsv(const std::filesystem::path& out_file,
                            const std::vector<GroupRunResult>& all_runs,
                            const std::vector<GroupConfig>& groups,
                            int k_min,
                            int k_max) {
  // Rewrite file from scratch so it is always self-consistent.
  std::ofstream out(out_file);
  out << "group,avg_total_cycles,avg_total_elapsed_sec,avg_peak_memory_kb\n";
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
    out << g.name << "," << std::fixed << std::setprecision(3) << (sum_cycles / cnt) << ","
        << std::fixed << std::setprecision(6) << (sum_elapsed / cnt) << ","
        << std::fixed << std::setprecision(3) << (sum_peak / cnt) << "\n";
  }

  out << "\n";
  out << "group,k,avg_cycles_exact_k,avg_elapsed_sec,avg_peak_memory_kb\n";
  for (const auto& g : groups) {
    for (int k = k_min; k <= k_max; ++k) {
      double sum_c = 0.0;
      double sum_e = 0.0;
      double sum_m = 0.0;
      int cnt = 0;
      for (const auto& r : all_runs) {
        if (r.group_name != g.name) continue;
        auto it = std::find_if(r.rows.begin(), r.rows.end(), [&](const RunRow& row) { return row.k == k; });
        if (it == r.rows.end()) continue;
        sum_c += static_cast<double>(it->cycles_exact_k);
        sum_e += it->elapsed_sec;
        sum_m += static_cast<double>(it->peak_memory_kb);
        ++cnt;
      }
      if (cnt == 0) continue;
      out << g.name << "," << k << "," << std::fixed << std::setprecision(3) << (sum_c / cnt) << ","
          << std::fixed << std::setprecision(6) << (sum_e / cnt) << ","
          << std::fixed << std::setprecision(3) << (sum_m / cnt) << "\n";
    }
  }
}
