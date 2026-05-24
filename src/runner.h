#pragma once

#include "core_types.h"

#include <filesystem>
#include <functional>
#include <vector>

// Run one group once. Call `on_row_finished` whenever one k-layer is completed.
GroupRunResult RunGroupOnce(const TriviumSpec& cipher,
                            const GroupConfig& group,
                            int run_idx,
                            int k_min,
                            int k_max,
                            int k_timeout_sec,
                            const std::filesystem::path& tmp_root,
                            const std::function<void(const RunRow&)>& on_row_finished = nullptr);

// Aggregate helpers over one GroupRunResult.
double TotalElapsed(const GroupRunResult& run);
int TotalCycles(const GroupRunResult& run);
std::size_t PeakMemory(const GroupRunResult& run);

// Rewrite average summary csv from all completed runs.
// The file contains:
//   1) per-group per-k averages
//   2) per-group overall averages
void WriteAverageSummaryCsv(const std::filesystem::path& out_file,
                            const std::vector<GroupRunResult>& all_runs,
                            const std::vector<GroupConfig>& groups,
                            int k_min,
                            int k_max);
