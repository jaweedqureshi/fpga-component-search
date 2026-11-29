# Component Record Comparator — Containerized Verilator Workflow

This project simulates a two-stage SystemVerilog component-record comparator
against a C++ golden model using Verilator in an isolated Docker Compose
environment.

## Step 1: Prerequisites and first setup

- Docker Desktop running locally on macOS, or another Docker Engine with Docker
  Compose v2. The Ubuntu base image supports `arm64` and `amd64`.
- On Apple Silicon, use Docker Desktop for Apple Silicon. If Docker reports
  virtualization problems, check that `sysctl kern.hv_support` returns `1`.
- Create a local `.env` file from the example:

  ```sh
  cp .env.example .env
  ```

There are no app ports or backing services. Compose scopes its network and
named build-cache volume to this project.

## Step 2: Build and run the simulation

Use this command after changing `Dockerfile` or `docker-compose.yml`, or when
you want a clean build-and-run pass inside an ephemeral container:

```sh
docker compose run --build --rm sim
```

- `--build` rebuilds the container image if the Dockerfile or build context
  changed.
- `--rm` removes the temporary `sim` container when it finishes.
- The named build-cache volume persists across runs to keep Verilator and C++
  compilation fast.

**Expected result:** Verilator compiles the SystemVerilog RTL and C++
testbench, runs the simulation, and exits with status `0` with zero
mismatches against the golden model. The current sample corpus reports
`[FOUND]` and `[NOT FOUND]` query results and passes 24 records across 20
queries (501 clock cycles).

## Step 3: Run incremental tests without rebuilding the image

When only source files (`rtl/*.sv`, `sim/*.cpp`, or test vectors) change, and
the Dockerfile/toolchain has not changed, skip `--build` for faster iteration:

```sh
docker compose run --rm sim
```

- This reuses the existing container image and persistent build cache.
- It runs the test target from the Makefile inside the isolated project
  network.

**Expected result:** Incremental compilation completes and the testbench
passes with exit status `0`.

Run the medium-scale synthetic benchmarks on demand:

```sh
docker compose run --rm sim make test-scale-10k
docker compose run --rm sim make test-scale-100k
```

Or run both scale sizes with `docker compose run --rm sim make test-scale`.
The generator repeats the loaded seed records in memory, retaining the seed
IDs for the initial records and assigning unique IDs to generated copies.
Each run compares every record against every query and reports wall time,
clock cycles, record-query checks per second, query throughput, total hits,
and up to ten matching record indices per passing query. Since generated
records repeat the 24 seed records, these runs stress scan volume and
multi-hit handling rather than realistic catalog diversity.

Latest recorded scale verification: **PASS** at 10,000 records in 200,021
cycles (0.034688 s, 5.77 million record-query checks/s, 576.56 queries/s)
and at 100,000 records in 2,000,021 cycles (0.315853 s, 6.33 million
record-query checks/s, 63.32 queries/s). All 20 query hit-index sets matched
the golden model at both sizes. Timing is specific to the host and Docker
environment.

After the build cache has been initialized, the testbench also accepts
alternate input paths:

```sh
docker compose run --rm sim ./build/obj_dir/Vrecord_comparator \
  --records data/records_components.csv --queries data/queries.jsonl
```

## Data and verification layout

- `data/records_components.csv` contains 24 synthetic records with the columns
  `record_id, mpn, sku, category_id, supplier_id, flags_hex, param0, param1,
  param2`. MPN values are ASCII (up to 14 bytes), SKU and flags are hexadecimal,
  and category/supplier IDs are decimal.
- `data/queries.jsonl` contains one JSON object per query. Its query keys use
  the RTL port names (`category_query`, `mpn_query`, `mpn_mask`, the three
  `paramN_min`/`paramN_max` pairs, `sku_query`, `flags_value`, `flags_mask`,
  and `supplier_query`), plus `query_id`, `description`, and `expect_found`.
  MPN query strings are ASCII; MPN masks, optional 32-bit `sku_mask`, and flag
  values/masks are hexadecimal.
  The corpus also demonstrates `search_mode` values `"A"` (full scan/unknown
  category), `"B"` (micro-batch), and `"C"` (category slice), plus
  `micro_batch`, wildcard category/SKU/supplier values, and `dual_hit` routing.
  Q13/Q14 isolate MPN-prefix-only and exact-SKU-only searches; Q18 demonstrates
  both branches of MPN-or-SKU routing; Q19 checks masked SKU-prefix matching;
  Q20 checks that dual-hit returns no match when both candidates miss.
- C++ verification is split into `sim/record_codec.*` for record packing and
  float bit conversion, `sim/data_loader.*` for CSV/JSONL input,
  `sim/golden_model.*` for reference matching, `sim/verification_report.*` for
  hit-index diagnostics and benchmark summaries, and `sim/tb_phase1.cpp` for
  Verilator driving and cycle-scoreboard collection. `--scale-gen count` uses
  the selected records CSV (the default component corpus) as deterministic
  synthetic templates.

## Phase 1 behavioral differences

- The RTL remains a Phase 1 strict-AND comparator: category and supplier are
  exact comparisons, SKU is an exact 32-bit comparison, and there are no
  enable, SKU-mask, or dual-hit mode ports. It does support MPN and flags
  masks, plus inclusive parameter ranges.
- The C++ golden model evaluates wildcard, SKU-prefix, and MPN-or-SKU
  semantics. To check the unchanged RTL pipeline, the testbench turns each
  record/query pair into effective inputs: wildcard category/supplier become
  that record's values, a matching SKU prefix becomes the record's exact SKU,
  and dual-hit routing selects inputs that represent the golden branch result.
  Thus these cases verify the golden/dispatcher behavior and RTL pipeline
  alignment, not hardware implementation of the new dispatcher predicates.
- Approach C category slices are enforced in the golden model and in
  per-record effective category inputs. Approach B micro-batches are filtered
  before golden and RTL matching.
- Carry into the next RTL phase: add the required category/supplier enable
  behavior, masked/prefix SKU matching, and explicit MPN-or-SKU routing. The
  current RTL has no pins or logic for those semantics.

## Step 4: Clean up the project network

When you finish a work session, remove this project's containers and Compose
network while keeping the compiled build cache:

```sh
docker compose down
```

To also remove the named build-cache volume and force a clean rebuild next
time:

```sh
docker compose down -v
```

**Expected result:** Project containers and the project-scoped network are
removed cleanly (`docker compose ps` shows no running services).

## Copilot handoff

See [`.github/copilot-instructions.md`](.github/copilot-instructions.md) for
the project architecture, source-of-truth commands, validation expectations,
and instructions to keep this handoff current as the project changes.

Last recorded container verification: **PASS**, 24 records and 20 queries
matched the C++ golden model across 501 clock cycles.
