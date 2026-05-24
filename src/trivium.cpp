#include "trivium.h"

TriviumSpec MakeTrivium() {
  // Trivium has 288 bits split into 3 registers.
  // Only three "head" bits have non-trivial update formulas in this representation;
  // the other bits are simple shifts: s_i' = s_{i-1} for i != 1, 94, 178.
  TriviumSpec c;
  c.updates.resize(c.n + 1);
  // Bit 1 update: s1' = s288 xor (s287 & s286) xor s243 xor s69
  c.updates[1] = {{288}, {287, 286}, {243}, {69}};
  // Bit 94 update: s94' = s93 xor (s92 & s91) xor s171 xor s66
  c.updates[94] = {{93}, {92, 91}, {171}, {66}};
  // Bit 178 update: s178' = s177 xor (s176 & s175) xor s264 xor s162
  c.updates[178] = {{177}, {176, 175}, {264}, {162}};
  return c;
}

// (head, tail) pairs can help us derive each register in inverse direction:
// s_i = s'_{i+1} for i != 1, 94
// s_288 = s'_1 xor (s287 & s286) xor s243 xor s69
// s_93 = s'_94 xor (s92 & s91) xor s171 xor s66
// s_177 = s'_178 xor (s176 & s175) xor s264 xor s162
std::vector<std::pair<int, int>> InverseHeadTailPairsTrivium() { return {{1, 288}, {94, 93}, {178, 177}}; }

int CountNonLinearMonomialsPerStep(const TriviumSpec& cipher) {
  int count = 0;
  for (int i = 1; i <= cipher.n; ++i) {
    for (const auto& mono : cipher.updates[i]) {
      // Degree > 1 means this term requires an AND gate variable.
      if (mono.size() > 1) ++count;
    }
  }
  // count == 3 for Trivium
  return count;
}

std::string BitsToKey(const std::vector<uint8_t>& bits) {
  // Compact stable representation for unordered_set de-duplication.
  std::string key;
  key.reserve(bits.size());
  for (uint8_t b : bits) key.push_back(b ? '1' : '0');
  return key;
}
