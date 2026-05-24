#pragma once

#include <cstdint>
#include <vector>

// In-memory CNF(+XOR) builder.
// Literals follow DIMACS convention: positive => variable is true, negative => variable is false.
struct Cnf {
  struct XorClause {
    // XOR over all literals in `lits` equals 0.
    std::vector<int> lits;
  };

  // Current max variable id.
  int vars = 0;
  // Lazily-created variable constrained to true.
  int true_var = 0;
  // Standard CNF clauses (OR of literals).
  std::vector<std::vector<int>> clauses;
  // native XOR clauses (NOTE: ONLY FOR CryptoMiniSat!)
  std::vector<XorClause> xor_clauses;

  // Allocate and return a fresh variable id.
  int NewVar();
  // Append a plain OR-clause.
  void AddClause(std::vector<int> clause);
  // Return a variable guaranteed to be true (creates it on first call).
  int TrueVar();
  // Encode var <-> lit.
  void AddEqVarLit(int var, int lit);
  // Encode a <-> b.
  void AddEqVarVar(int a, int b);
  // Encode out_var <-> (lit_a AND lit_b).
  void AddAndEq(int out_var, int lit_a, int lit_b);
  // Introduce out = a XOR b and return out. (MiniSat is annoying here right?)
  int AddXor2Vars(int a, int b);
  // Add XOR(lits) = rhs. Note: rhs=false is converted internally. (NOTE: ONLY FOR CryptoMiniSat!)
  void AddXorClause(std::vector<int> lits, bool rhs);
};

// A helper function to build a variable equal to XOR of `vars` (left-associative chain). (MiniSat is annoying here right?)
int BuildXorVar(Cnf* cnf, const std::vector<int>& vars);
// Add a blocker clause to forbid one concrete full assignment of `anchor_vars`.
void AddBlockerUnfolded(Cnf* cnf, const std::vector<int>& anchor_vars, const std::vector<uint8_t>& state_bits);
