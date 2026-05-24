#include "solver.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>

namespace {

// Emit DIMACS CNF file with optional "x ... 0" native XOR lines
// (accepted by CryptoMiniSat).
bool WriteDimacs(const Cnf& cnf, const std::filesystem::path& file) {
  std::ofstream out(file);
  if (!out) return false;
  out << "p cnf " << cnf.vars << " " << (cnf.clauses.size() + cnf.xor_clauses.size()) << "\n";
  for (const auto& clause : cnf.clauses) {
    for (int lit : clause) out << lit << " ";
    out << "0\n";
  }
  for (const auto& x : cnf.xor_clauses) {
    out << "x";
    for (int lit : x.lits) out << lit << " ";
    out << "0\n";
  }
  return true;
}

std::size_t ParsePeakMemoryKbFile(const std::filesystem::path& mem_file) {
  // /usr/bin/time -f '%M' writes peak RSS in KB; we keep the last parsed number.
  std::ifstream in(mem_file);
  if (!in) return 0;
  std::size_t peak_kb = 0;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream iss(line);
    std::size_t candidate = 0;
    if (iss >> candidate) peak_kb = candidate;
  }
  return peak_kb;
}

SolveResult ParseMiniSatOutput(const std::filesystem::path& out_file, int num_vars) {
  std::ifstream in(out_file);
  if (!in) throw std::runtime_error("Failed to read MiniSat output");
  std::string token;
  in >> token;
  if (!in) throw std::runtime_error("Unexpected MiniSat output");
  if (token == "UNSAT") return SolveResult{SolveStatus::kUnsat, {}};
  if (token != "SAT") throw std::runtime_error("Unexpected MiniSat status token");

  // MiniSat model is parsed into a 1-indexed bit vector.
  std::vector<uint8_t> model(num_vars + 1, 0);
  while (in >> token) {
    if (token == "v") continue;
    const int lit = std::stoi(token);
    if (lit == 0) continue;
    model[std::abs(lit)] = lit > 0 ? 1 : 0;
  }
  return SolveResult{SolveStatus::kSat, std::move(model)};
}

SolveResult ParseCryptoMiniSatOutput(const std::filesystem::path& out_file, int num_vars) {
  std::ifstream in(out_file);
  if (!in) throw std::runtime_error("Failed to read CryptoMiniSat output");
  std::string line;
  bool is_sat = false;
  bool is_unsat = false;
  std::vector<uint8_t> model(num_vars + 1, 0);

  // Accept both "s SATISFIABLE"/"v ..." style and simplified SAT/UNSAT lines.
  while (std::getline(in, line)) {
    if (line.rfind("s ", 0) == 0 || line == "SAT" || line == "UNSAT") {
      if (line.find("UNSAT") != std::string::npos) is_unsat = true;
      if (line.find("SAT") != std::string::npos && line.find("UNSAT") == std::string::npos) is_sat = true;
      continue;
    }
    if (line.rfind("v ", 0) == 0) {
      std::size_t pos = 2;
      while (pos < line.size()) {
        while (pos < line.size() && line[pos] == ' ') ++pos;
        if (pos >= line.size()) break;
        std::size_t next = pos;
        while (next < line.size() && line[next] != ' ') ++next;
        const int lit = std::stoi(line.substr(pos, next - pos));
        if (lit != 0) model[std::abs(lit)] = lit > 0 ? 1 : 0;
        pos = next;
      }
    }
  }

  if (is_unsat) return SolveResult{SolveStatus::kUnsat, {}};
  if (is_sat) return SolveResult{SolveStatus::kSat, std::move(model)};
  throw std::runtime_error("Unexpected CryptoMiniSat output");
}

}  // namespace

SolveResult RunSolver(const SolverConfig& solver,
                      const Cnf& cnf,
                      const std::filesystem::path& work_dir,
                      int timeout_sec) {
  /*
  External solver boundary
  ------------------------
  This project does not link SAT libraries directly. It shells out to solver binaries:
    - MiniSat for plain CNF
    - CryptoMiniSat for CNF + native XOR clauses

  Per call we:
    1) write `instance.cnf`
    2) run solver with optional `timeout`
    3) parse SAT/UNSAT/model
    4) parse peak memory from `/usr/bin/time`
  */

  // Per-invocation files.
  const auto cnf_file = work_dir / "instance.cnf";
  const auto out_file = work_dir / "solver.out";
  const auto mem_file = work_dir / "solver.mem";
  std::filesystem::create_directories(work_dir);

  if (!WriteDimacs(cnf, cnf_file)) throw std::runtime_error("Failed to write DIMACS");
  // Safety check: MiniSat cannot parse native XOR clauses.
  if (solver.kind == SolverKind::kMiniSat && !cnf.xor_clauses.empty()) {
    throw std::runtime_error("MiniSat backend cannot handle native XOR clauses");
  }

  // The command.
  const std::string timeout_prefix = (timeout_sec > 0) ? ("timeout " + std::to_string(timeout_sec) + " ") : "";
  std::string cmd;
  if (solver.kind == SolverKind::kMiniSat) {
    cmd = "/usr/bin/time -f '%M' -o " + mem_file.string() + " " + timeout_prefix + solver.path + " " +
          cnf_file.string() + " " + out_file.string() + " > /dev/null 2>&1";
  } else if (solver.kind == SolverKind::kCryptoMiniSat) {
    cmd = "/usr/bin/time -f '%M' -o " + mem_file.string() + " " + timeout_prefix + solver.path + " --verb 0 --threads " +
          std::to_string(std::max(1, solver.threads)) + " " + cnf_file.string() + " > " + out_file.string() + " 2>/dev/null";
  } else {
    throw std::runtime_error("Unsupported solver kind");
  }  

  // Execute solver as external process.
  const int rc = std::system(cmd.c_str());
  const int exit_code = (rc == -1) ? -1 : WEXITSTATUS(rc);
  const std::size_t peak_kb = ParsePeakMemoryKbFile(mem_file);
  // `timeout` command exits with code 124 on timeout.
  if (exit_code == 124) return SolveResult{SolveStatus::kTimeout, {}, peak_kb};

  // Parse output.
  if (solver.kind == SolverKind::kMiniSat) {
    auto res = ParseMiniSatOutput(out_file, cnf.vars);
    res.peak_memory_kb = peak_kb;
    return res;
  } else if (solver.kind == SolverKind::kCryptoMiniSat) {
    auto res = ParseCryptoMiniSatOutput(out_file, cnf.vars);
    res.peak_memory_kb = peak_kb;
    return res;
  } else {
    throw std::runtime_error("Unsupported solver kind");
  }
}
