# An Efficient CryptoMiniSat-Based Solution for Finding Short Cycles in Trivium 

The executable runs 3 groups in round-robin order `control->exp1->exp2` for each repeat and writes:

- per-layer details
- per-run summary
- average summary

## Build Docker image

Run inside `proj/`:

```bash
docker build -t sat-short-cycles-trivium .
```

## Run full experiment in Docker

This is the command used in this paper:

```bash
docker run --rm \
  -v "$PWD/results:/workspace/results" \
  -v "$PWD/.tmp:/workspace/.tmp" \
  sat-short-cycles-trivium \
  ./build_release/short_cycles_sat \
    --k-min 1 --k-max 24 \
    --repeats 30 \
    --k-timeout-sec 0 \
    --threads-cms 8 \
    --out-dir results/trivium \
    --tmp .tmp/trivium
```

## Quick smoke test

```bash
docker run --rm \
  -v "$PWD/results:/workspace/results" \
  -v "$PWD/.tmp:/workspace/.tmp" \
  sat-short-cycles-trivium \
  ./build_release/short_cycles_sat \
    --k-min 1 --k-max 5 \
    --repeats 1 \
    --k-timeout-sec 10 \
    --threads-cms 8 \
    --out-dir results/trivium_quickcheck \
    --tmp .tmp/trivium_quickcheck
```

## Output files

The `--out-dir` directory contains:

- `layer_details.csv`
- `run_summary.csv`
- `average_summary.csv`

## Program defaults

- `--k-min 1`
- `--k-max 24`
- `--repeats 10`
- `--k-timeout-sec 0` (no timeout per layer)
- `--threads-cms 8`
- `--out-dir results/trivium`
- `--tmp .tmp/trivium`
- `--skip-control` is not used
- `--skip-exp1` is not used
- `--skip-exp2` is not used
