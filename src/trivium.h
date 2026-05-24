#pragma once

#include "core_types.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Build the Trivium transition specification used by this experiment.
TriviumSpec MakeTrivium();
// (head, tail) pairs for the inverse-update view of Trivium's three shift registers.
std::vector<std::pair<int, int>> InverseHeadTailPairsTrivium();
// Count number of non-linear monomials (AND terms) per transition step.
int CountNonLinearMonomialsPerStep(const TriviumSpec& cipher);
// Convert 0/1 bit vector into "0101..." key for hash/set usage.
std::string BitsToKey(const std::vector<uint8_t>& bits);
