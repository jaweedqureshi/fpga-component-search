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
`[FOUND]` and `[NOT FOUND]` query results and passes 29 records across 36
queries (1,081 clock cycles).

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
records repeat the 29 seed records, these runs stress scan volume and
multi-hit handling rather than realistic catalog diversity.

Latest recorded scale verification: **PASS** at 10,000 records in 360,037
cycles (0.068333 s, 5.27 million record-query checks/s, 526.83 queries/s)
and at 100,000 records in 3,600,037 cycles (0.629815 s, 5.72 million
record-query checks/s, 57.16 queries/s). All 36 query hit-index sets matched
the golden model at both sizes. Timing is specific to the host and Docker
environment.

After the build cache has been initialized, the testbench also accepts
alternate input paths:

```sh
docker compose run --rm sim ./build/obj_dir/Vrecord_comparator \
  --records data/records_components.csv --queries data/queries.jsonl
```

## Data and verification layout

- `data/records_components.csv` contains 29 synthetic records with the columns
  `record_id, mpn, sku, category_id, supplier_id, flags_hex, param0, param1,
  param2`. MPN values are ASCII (up to 14 bytes), SKU and flags are hexadecimal,
  and category/supplier IDs are decimal. Parameter fields accept decimal
  values or `bits:` followed by 16 hexadecimal IEEE-754 bits for exact special
  values and NaN payloads.
- `data/queries.jsonl` contains one JSON object per query. Its query keys use
  the RTL port names (`category_en`, `category_query`, `mpn_query`,
  `mpn_mask`, the three `paramN_en`/`paramN_min`/`paramN_max` groups,
  `sku_en`, `sku_query`, `flags_value`, `flags_mask`, `supplier_en`, and
  `supplier_query`), plus `query_id`, `description`, and `expect_found`.
  MPN query strings are ASCII; MPN masks and flag values/masks are hexadecimal.
  The corpus also demonstrates `search_mode` values `"A"` (full scan/unknown
  category), `"B"` (micro-batch), and `"C"` (category slice), plus
  `micro_batch`, wildcard category/SKU/supplier values, and `dual_hit_en`
  routing. Parameter bounds accept decimal numbers or the same `bits:` encoding
  used in the CSV. Q13/Q14 isolate MPN-prefix-only and exact-SKU-only searches.
  Q18/Q20-Q23 cover the MPN-or-SKU branches, including both candidates
  matching one record, multiple results, and neither candidate matching.
  Q24-Q36 cover non-dual SKU-only mode, signed zero, infinities, quiet and
  signaling NaNs in records and bounds, and inclusive enabled parameter
  boundaries.
  SKU comparison in this RTL phase is exact 32-bit equality; SKU-prefix
  matching is not implemented because no SKU mask port is present.
- C++ verification is split into `sim/record_codec.*` for record packing and
  float bit conversion, `sim/data_loader.*` for CSV/JSONL input,
  `sim/golden_model.*` for reference matching, `sim/verification_report.*` for
  hit-index diagnostics and benchmark summaries, and `sim/tb_phase1.cpp` for
  Verilator driving and cycle-scoreboard collection. `--scale-gen count` uses
  the selected records CSV (the default component corpus) as deterministic
  synthetic templates.

## Phase 2 comparison behavior and implementation notes

- The RTL keeps the 512-bit record layout and two registered stages. New
  `category_en`, `sku_en`, `supplier_en`, and `param0_en`/`param1_en`/
  `param2_en` ports pass their respective checks when low. MPN and flags
  remain masked comparisons; an all-zero mask passes as don't-care. In
  `dual_hit_en` mode, the part-number condition is
  `((|mpn_mask) && mpn_match) || (sku_en && sku_match)`, so a zero MPN mask
  disables only the MPN candidate while SKU uses exact 32-bit equality.
- `sim/golden_model.cpp` applies the same checks. The testbench drives the
  query ports directly; Approach B micro-batch exclusions are represented by
  `in_valid=0`, preserving the fixed pipeline schedule. Approach A/C dispatcher
  routing remains software metadata; category wildcard behavior is controlled
  by `category_en`, while category slice selection itself is not a separate
  RTL port.
- Floating-point ranges use bitwise IEEE-754 ordering logic rather than
  `$bitstoreal`/`real` operators, with NaN values rejected and inclusive range
  endpoints. Directed vectors cover signed zeros, infinities, quiet/signaling
  NaNs in records and bounds, and enabled inclusive endpoints. ASIC/Phase 4
  readiness still requires target synthesis and area/timing checks.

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

Last recorded container verification: **PASS**, 29 records and 36 queries
matched the C++ golden model across 1,081 clock cycles. Scale verification also
passed at 10,000 and 100,000 records with zero hit-index mismatches.
