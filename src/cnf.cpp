#include "cnf.h"

#include <stdexcept>
#include <utility>

// Allocate variables as 1,2,3,... (DIMACS style).
int Cnf::NewVar() { return ++vars; }

// Store clause by move to avoid extra copies.
void Cnf::AddClause(std::vector<int> clause) { clauses.push_back(std::move(clause)); }

int Cnf::TrueVar() {
  // Create one dedicated variable constrained by unit clause (true_var).
  if (true_var == 0) {
    true_var = NewVar();
    AddClause({true_var});
  }
  return true_var;
}

void Cnf::AddEqVarLit(int var, int lit) {
  // var -> lit
  AddClause({-var, lit});
  // lit -> var
  AddClause({var, -lit});
}

void Cnf::AddEqVarVar(int a, int b) { AddEqVarLit(a, b); }

void Cnf::AddAndEq(int out_var, int lit_a, int lit_b) {
  // out_var -> lit_a
  AddClause({-out_var, lit_a});
  // out_var -> lit_b
  AddClause({-out_var, lit_b});
  // (lit_a AND lit_b) -> out_var
  AddClause({out_var, -lit_a, -lit_b});
}

int Cnf::AddXor2Vars(int a, int b) {
  // Introduce out = a XOR b with 4 CNF clauses.
  const int out = NewVar();
  AddClause({a, b, -out});
  AddClause({-a, -b, -out});
  AddClause({-a, b, out});
  AddClause({a, -b, out});
  return out;
}

void Cnf::AddXorClause(std::vector<int> lits, bool rhs) {
  // Empty XOR equals 0, so XOR()=1 is contradiction (empty clause).
  if (lits.empty()) {
    if (rhs) AddClause({});
    return;
  }
  // Convert XOR(lits)=1 into XOR(lits,true)=0 by appending a true literal.
  if (!rhs) lits.push_back(TrueVar());
  xor_clauses.push_back({std::move(lits)});
}

int BuildXorVar(Cnf* cnf, const std::vector<int>& vars) {
  if (vars.empty()) throw std::runtime_error("BuildXorVar requires at least one variable");
  if (vars.size() == 1) return vars[0];
  // Build left-associated xor chain: (((v1 xor v2) xor v3) ...).
  int acc = vars[0];
  for (size_t i = 1; i < vars.size(); ++i) acc = cnf->AddXor2Vars(acc, vars[i]);
  return acc;
}

void AddBlockerUnfolded(Cnf* cnf, const std::vector<int>& anchor_vars, const std::vector<uint8_t>& state_bits) {
  // Block one concrete assignment:
  // if bit is 1 add -var, if bit is 0 add +var, then OR all terms.
  // This clause is false only on that exact assignment.
  std::vector<int> clause;
  clause.reserve(state_bits.size());
  for (size_t i = 0; i < state_bits.size(); ++i) clause.push_back(state_bits[i] ? -anchor_vars[i] : anchor_vars[i]);
  cnf->AddClause(std::move(clause));
}
