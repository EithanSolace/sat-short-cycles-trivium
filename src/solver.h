#pragma once

#include "cnf.h"
#include "core_types.h"

#include <filesystem>

// Write CNF to disk, call external SAT solver process, parse result/model/memory usage.
// `work_dir` stores temporary instance/output files for one solve invocation.
// `timeout_sec` <= 0 means no timeout.
SolveResult RunSolver(const SolverConfig& solver,
                      const Cnf& cnf,
                      const std::filesystem::path& work_dir,
                      int timeout_sec);
