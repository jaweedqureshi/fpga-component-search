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

There are no backing services. The optional, isolated `demo-api` service
publishes only `127.0.0.1:8080`; normal simulation runs do not publish host
ports. Compose scopes its networks and named build-cache volume to this project.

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
`[FOUND]` and `[NOT FOUND]` query results and passes 29 records across 38
queries (1,141 clock cycles), followed by successful 8-lane and 16-lane
multi-mode regressions and host-DMA A/B/C checks.

## Step 3: Run incremental tests without rebuilding the image

When only source files (`rtl/*.sv`, `sim/*.cpp`, or test vectors) change, and
the Dockerfile/toolchain has not changed, skip `--build` for faster iteration:

```sh
docker compose run --rm sim
```

- This reuses the existing container image and persistent build cache.
- It runs the test target from the Makefile inside the isolated project
  network.

**Expected result:** Incremental compilation completes and the single-lane,
multi-lane, and host-DMA testbenches pass with exit status `0`.

## Host dispatcher and simulated DMA

The Phase 3 host-DMA harness runs the engine at both 8 and 16 lanes as part of
`make test` (and therefore the default `docker compose run --rm sim`). Run it
alone with:

```sh
docker compose run --rm sim make test-dma-sim
```

The host dispatcher uploads records in configurable, 64-byte-aligned DMA
descriptors. Two staging slots model ping-pong buffering: transfer of the next
descriptor overlaps the current descriptor's synchronous bank loads. Search
modes A/B/C are each exercised; the harness checks lane-valid alignment,
engine counters, descriptor bounds, empty category slices, and complete
global hit-index sets against the C++ golden model for sequential queries.

The RTL has no hit-output ready/backpressure port. The receiver therefore
drains every lane's hit result each cycle, and `hit_fifo_capacity` must be at
least the lane count; dispatch is paused between queries while completion
entries are transferred. Empty DMA slices must use `DmaEmptySlice`; unaligned,
out-of-buffer, and incorrectly marked descriptors fail explicitly. The harness
models configurable transfer latency and hit-FIFO capacity, and reports
compute, DMA transfer, stall, and wall cycles separately. To exercise
multi-descriptor uploads and override simulator settings:

```sh
docker compose run --rm sim make test-dma-sim \
  DMA_ARGS="--scale-gen 10000 --batch-size 256 --dma-latency 8 --hit-fifo-capacity 64"
```

`--scale-gen` accepts 1 through 50,000 records. The record upload reports
descriptor count, memory-load cycles, transfer/stall cycles, and overlap
cycles; each mode reports compute and completion-DMA metrics for both lane
counts. These are deterministic simulator-cycle estimates, not PCIe bandwidth
or hardware backpressure measurements.

Latest DMA verification passed with zero hit-set mismatches. All counts below
include 39 queries (38 corpus queries plus a directed empty-category query);
Approaches A and B have the same scan work:

| Records | Lanes | Mode | Hits | Compute cycles | DMA transfer cycles | DMA stall cycles | Wall cycles |
| ---: | ---: | :---: | ---: | ---: | ---: | ---: | ---: |
| 29 | 8 | A/B | 138 | 351 | 661 | 661 | 1,012 |
| 29 | 8 | C | 138 | 301 | 661 | 661 | 962 |
| 29 | 16 | A/B | 138 | 273 | 653 | 653 | 926 |
| 29 | 16 | C | 138 | 251 | 653 | 653 | 904 |
| 50,000 | 8 | A/B | 237,939 | 243,945 | 59,952 | 59,952 | 303,897 |
| 50,000 | 8 | C | 237,939 | 159,033 | 59,952 | 59,952 | 218,985 |
| 50,000 | 16 | A/B | 237,939 | 122,070 | 45,078 | 45,078 | 167,148 |
| 50,000 | 16 | C | 237,939 | 79,616 | 45,078 | 45,078 | 124,694 |

The 50,000-record upload used 196 descriptors at batch size 256. It reported
51,568 transfer cycles, 50,000 synchronous bank-load cycles, 1,552 waiting
stall cycles, and 49,752 transfer/load overlap cycles (51,816 upload wall
cycles). At 10,000 records, both lane counts also passed with zero mismatches;
the upload used 40 descriptors and reported 9,752 overlap cycles.

## Local HTTP demo API

Start the lightweight local service from the repository root:

```sh
make run-demo-api
```

It builds the API server and the 8-/16-lane Verilated workers in a separate
`demo-api` container and publishes the API only on `127.0.0.1:8080`. It runs
in the foreground; press Ctrl-C to stop it cleanly. The ordinary
`docker compose run --rm sim` test path does not publish the port.

Load a CSV catalog (dataset files must be inside `data/`) and check health:

```sh
curl -s http://127.0.0.1:8080/health
curl -s -X POST http://127.0.0.1:8080/v1/load \
  -H 'Content-Type: application/json' \
  -d '{"source":"csv","path":"data/records_components.csv"}'
```

JSON catalogs are arrays of record objects or objects with a `records` array,
with `record_id`, ASCII `mpn`, hexadecimal or integer `sku`, `category_id`,
`supplier_id`, `flags_hex`, and either a three-element `params` array or
`param0`/`param1`/`param2` fields. Parameters may be JSON numbers or exact
`bits:<16-hex-digits>` strings. An object may also declare a `categories` array
of category IDs; IDs with no records get an explicit empty `[start,end)` slice.
Deterministic generated catalogs use the same seed CSV:

```sh
curl -s -X POST http://127.0.0.1:8080/v1/load \
  -H 'Content-Type: application/json' \
  -d '{"source":"generate","count":1000,"seed_path":"data/records_components.csv"}'
```

Searches do not accept a manual approach. A known `category_id` selects C from
the category `[start,end)` index; unknown categories are exactly filtered by
the fallback sweep and return no false hits. Otherwise `batch_size` smaller
than the catalog selects B, and a catalog fitting in one batch selects A.
`lanes` is optional and accepts 8 or 16. `min_price`/`max_price` are inclusive
FP64 bounds on `param0`; `mpn` defaults to an ASCII prefix match (or provide
an explicit 112-bit `mpn_mask`), and `flags_value`/`flags_mask` accept hex
values. For example:

```sh
curl -s -X POST http://127.0.0.1:8080/v1/search \
  -H 'Content-Type: application/json' \
  -d '{"category_id":1001,"min_price":1.0,"max_price":2.0,"lanes":8}'
curl -s -X POST http://127.0.0.1:8080/v1/search \
  -H 'Content-Type: application/json' \
  -d '{"min_price":1.0,"max_price":2.0,"batch_size":8,"lanes":16}'
```

`sku_query` performs an exact 32-bit SKU lookup. `sku_prefix` accepts 1–8 hex
digits and is mutually exclusive with `sku_query`. The translator converts it
to a 32-bit pattern and mask, which the RTL comparator applies alongside the
existing MPN pattern/mask comparison. Alternatively, send `sku_query` with an
explicit hexadecimal `sku_mask`; omitting the mask means exact matching. A
zero mask is a wildcard.

Search responses include matching indices and record fields, the selected
approach and reason, `golden_model_match`, mismatch count, and compute/DMA
cycle telemetry. Each request is checked against the C++ golden model before
results are returned. Each `POST /v1/search` accepts exactly one query and
returns its result to that caller. Concurrent requests enter a bounded server
queue; `--coalesce-batch-cap`, `--coalesce-window-ms`, and
`--search-queue-cap` tune coalescing. A batch transfers the catalog once, and
identical queued predicates share one engine scan. Distinct predicates still
require separate comparator scans. Responses report `coalesced_batch_size`,
`queue_wait_ms`, lane/cycle telemetry, and `matches_included`. Set
`include_matches: false` to return counts and telemetry without large hit
arrays. Dataset loading reports record/category counts and elapsed time.

Run the end-to-end load, category-search, sweep-search, concurrent duplicate
search, unknown-category, generated-catalog, and clean-shutdown smoke test with:

```sh
docker compose run --rm sim make test-demo-api
```

## Large client-query benchmark

Generate the reproducible 50,000-record benchmark catalog and run the complete
client query suite on both lane counts:

```sh
make generate-bench-data
make run-bench-suite
```

`run-bench-suite` runs inside the existing `sim` container, starts a temporary
local API instance, loads `data/catalog_50k.json`, and executes every request
in `data/client_queries.json` with 8 and 16 lanes. The demo lane workers and
dataset index support catalogs through 100,000 records. Override
`CATALOG_SIZE` to generate another supported size; for example:

```sh
make generate-bench-data CATALOG_SIZE=100000
make run-batch-bench
```

`run-batch-bench` runs the 100,000-record suite with 16 concurrent clients
across both lane counts, omits large hit arrays, checks every request's
golden-model parity, and writes
`reports/query_execution_100k_concurrent.csv` and
`reports/query_execution_100k_concurrent_summary.md`. The generator accepts
`--count` values through 100,000. Catalogs and generated reports are ignored
outputs so they do not add large data files to Git.

The catalog has deterministic weighted category distributions, unique SKU and
MPN identifiers, shared MPN families, two deterministic `DUAL-` MPN records,
finite FP64 parameter values, and an explicit empty category. The client suite
covers category-only, exact SKU/MPN, partial SKU/MPN prefixes, combined
filters, full sweeps, micro-batches, unknown and empty categories, and
impossible/inverted price ranges. Both `DUAL001` and `DUAL002` return exactly
two records. The API's worker checks every returned hit set against the C++
golden model before the runner records `PASS`.

The runner exports spreadsheet-ready rows to
`reports/query_execution_report.csv` and aggregate results to
`reports/query_execution_summary.md`. Each CSV row includes the raw request,
lane count, selected approach and reason, category slice or batch plan, scan
count, compute/DMA/wall cycles, HTTP wall time, completion state, hit samples,
golden-model parity, coalesced batch size, and queue wait. Use
`--concurrency N` to send requests concurrently; for concurrency greater than
one, hit arrays are omitted by default while the worker still verifies the
complete hit set against the golden model.

Latest serial 50,000-record benchmark verification: **PASS**, all 84 query
executions (42 templates on each lane count) had zero golden-model mismatches.
Each partial SKU prefix
returned 256 hardware-matched records, and both dual-hit queries returned
exactly two on both lane counts. The 8-lane run reported 221,609 total wall
cycles and 54,562 DMA transfer cycles; the 16-lane run reported 124,702 total
wall cycles and 41,070 DMA transfer cycles. Large category-only searches
returned 12,000, 8,000, and 6,000 hits, and the declared empty category
completed as an empty C slice.

Latest concurrent 100,000-record benchmark: **PASS**, 84/84 requests had
golden-model parity across 8 and 16 lanes. The average coalesced batch sizes
were 6.33 (8 lanes) and 6.81 (16 lanes); average queue wait was 155.829 ms
and 71.523 ms respectively. The generated report is
`reports/query_execution_100k_concurrent_summary.md`.

Run strict RTL lint on both comparator and multi-lane tops (including 8- and
16-lane elaborations):

```sh
docker compose run --rm sim make lint
```

This uses `verilator --lint-only -Wall` without global warning suppressions.

Run the optional generic synthesis and memory-cell check:

```sh
docker compose run --build --rm synth
# or: make yosys-stat
```

The separate `synth` service builds from `Dockerfile.yosys` and installs Yosys;
the existing `sim` service and its Verilator image remain unchanged.
`make synth-check` runs a generic comparator report plus memory reports for
8- and 16-lane `multi_lane_engine` configurations at depth 50,000. Its
statistics are not a device-specific BRAM/URAM mapping or timing report.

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
cycles (0.070672 s, 5.09 million record-query checks/s, 509.40 queries/s)
and at 100,000 records in 3,600,037 cycles (0.615726 s, 5.85 million
record-query checks/s, 58.47 queries/s). All 36 query hit-index sets matched
the golden model at both sizes. Timing is specific to the host and Docker
environment.

Run the multi-lane scale checks for all three scheduling modes:

```sh
docker compose run --rm sim make test-multi-scale
```

This runs 10,000- and 50,000-record datasets on both 8- and 16-lane
configurations. `make test-multi-10k` and `make test-multi-50k` select one
scale. The multi-lane testbench runs every query in Approach A (full range),
Approach B (full range divided into configurable chunks; default 256 records,
with no inserted gaps), and Approach C. C++ sorts the in-memory load by
category and supplies the contiguous category slice bounds; wildcard-category
queries use the full range. The existing per-record `micro_batch` list remains
a software-dispatcher feature and is not the hardware chunk selector. The
multi-lane binaries accept `--batch-size <records>` to override the 256-record
default for Approach B.

The RTL uses one synchronous 512-bit record bank per lane, interleaved by
record index. Each bank has one-cycle read latency, followed by the
comparator's two registered stages. Hit indices are valid-aligned per-lane
packed indices. `active_cycles` counts scan issue cycles. For nonempty scans,
`total_cycles` is `active_cycles + 4`: `done` waits until the final comparator
output has been counted by `hit_count`, then asserts on the following cycle.
An empty scan completes in one cycle. `hit_count` and `batches_completed` reset
for each search; batch counts include a trailing partial batch. The 8-lane
and 16-lane builds verify each lane's `out_valid` alignment every cycle and
compare complete hit-index sets. Approach C clamps requested bounds to
`active_record_count`, treats an empty range as zero scan groups, and the
testbench checks empty, single-record, oversized, unaligned, and
category-disabled fallback slices back-to-back.

Latest multi-lane verification passed with zero hit-set mismatches:

| Records | Lanes | Approach A/B cycles (active) | Approach C cycles (active) |
| ---: | ---: | ---: | ---: |
| 29 | 8 | 304 (152) | 261 (112) |
| 29 | 16 | 228 (76) | 211 (62) |
| 10,000 | 8 | 47,652 (47,500) | 31,927 (31,778) |
| 10,000 | 16 | 23,902 (23,750) | 16,043 (15,894) |
| 50,000 | 8 | 237,652 (237,500) | 158,993 (158,844) |
| 50,000 | 16 | 118,902 (118,750) | 79,576 (79,427) |

These are simulated cycle counts, not post-synthesis timing. Doubling lanes
roughly halves sweep cycles while doubling comparator instances and 512-bit
bank read ports, and increases fanout on shared query controls. Category
slicing saves cycles when the queried category is a small contiguous range;
the host must keep records category-sorted and supply correct slice bounds.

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
  `sku_en`, `sku_query`, `sku_mask`, `flags_value`, `flags_mask`,
  `supplier_en`, and `supplier_query`), plus `query_id`, `description`, and
  `expect_found`.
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
  boundaries. Q37/Q38 cover partial and zero-mask SKU matching.
- C++ verification is split into `sim/record_codec.*` for record packing and
  float bit conversion, `sim/data_loader.*` for CSV/JSONL input,
  `sim/golden_model.*` for reference matching, `sim/verification_report.*` for
  hit-index diagnostics and benchmark summaries, `sim/tb_phase1.cpp` for the
  single-lane scoreboard, and `sim/tb_multi_lane.cpp` for multi-lane,
  per-mode hit-set and lane-valid verification. Directed Approach C boundary
  cases are defined in `sim/multi_lane_boundary_tests.*`; the multi-lane
  bench also checks unaligned slices, final partial batches, and completion
  after hit-count accumulation.
  `--scale-gen count` uses the selected records CSV (the default component
  corpus) as deterministic synthetic templates.

## Phase 2 comparison behavior and implementation notes

- The 512-bit record slices are category `[511:496]`, MPN `[495:384]`,
  param2 `[383:320]`, param1 `[319:256]`, param0 `[255:192]`, SKU `[191:160]`,
  flags `[159:16]`, and supplier `[15:0]`. `sim/record_codec.cpp` packs bytes
  little-endian: supplier at bytes 0-1, flags 2-19, SKU 20-23, param0-2
  24-47, MPN 48-61, and category 62-63. MPN bytes are copied in source order;
  confirm that this within-field byte order matches the host's intended
  prefix/mask convention.
- `multi_lane_engine` accepts a search only while `busy` is low and has no
  ready or pipeline-enable input; lane results stream continuously on
  `lane_out_valid`. Keep query/control inputs stable through `done`.
- The RTL keeps the 512-bit record layout and two registered comparator
  stages. New
  `category_en`, `sku_en`, `supplier_en`, and `param0_en`/`param1_en`/
  `param2_en` ports pass their respective checks when low. MPN and flags
  remain masked comparisons. SKU uses the same masked-equality operation,
  `(record & sku_mask) == (sku_query & sku_mask)`. An all-zero mask passes as
  don't-care in normal matching. In `dual_hit_en` mode, the part-number
  condition ORs both masked candidates, and zero masks disable their respective
  candidates.
- `sim/golden_model.cpp` applies the same checks. The testbench drives the
  query ports directly; Approach B micro-batch exclusions are represented by
  `in_valid=0`, preserving the fixed pipeline schedule. Approach A/C dispatcher
  routing in the single-lane harness remains software metadata. The
  multi-lane top accepts explicit category slice start/count bounds; its
  caller provides those bounds from category-sorted records.
- Floating-point ranges use bitwise IEEE-754 ordering logic rather than
  `$bitstoreal`/`real` operators, with NaN values rejected and inclusive range
  endpoints. Directed vectors cover signed zeros, infinities, quiet/signaling
  NaNs in records and bounds, and enabled inclusive endpoints. ASIC/Phase 4
  readiness still requires target synthesis and area/timing checks.

## Synthesis and memory inference notes

- `rtl/record_bank.sv` describes a 512-bit-wide memory with clocked writes and
  synchronous, enabled reads. The memory array and read-data register are not
  reset; reset only clears the valid pipeline. The existing
  `ram_style = "block"` attribute is a synthesis hint (not a portable guarantee
  or a requirement for simulation). Choose BRAM versus URAM with the target
  FPGA flow and its device-specific constraints.
- A bank read is registered for one cycle. The registered bank data/valid then
  enter the comparator's two registered stages; `multi_lane_engine.sv` delays
  record indices using the same valid stages to align with the resulting
  three-edge bank-read-to-result path. Completion waits until all three valid
  stages are empty and the final output hit count has been accumulated.
- Lane-to-bank indexing uses constant shifts/masks for power-of-two lane
  counts; non-power-of-two configurations retain constant division/modulo
  fallbacks.
- At the default 50,000-record depth, storage holds 25,600,000 bits (3.2 MB)
  before implementation overhead. The 8-lane configuration uses 6,250 words
  per bank; 16 lanes use 3,125 words per bank. Actual BRAM/URAM counts depend
  on the device's primitive widths, depths, and packing.
- Each lane has a 512-bit bank output and replicated query/control inputs.
  The shared 512-bit load bus and query fields (`mpn_mask`, `flags_mask`, and
  parameter bounds) have broad fanout across banks or comparators. Three
  enabled float ranges evaluate six 64-bit ordering comparisons per lane in
  the combinational match path. These buses and comparisons may affect area
  and clock frequency; Verilator cycle counts and Yosys generic cell
  statistics do not establish timing closure.
- `make yosys-stat` invokes the isolated Yosys service and preserves the
  generic `$mem_v2` reports. `make yosys-tech` runs Yosys 0.33's `synth_ice40`
  mapping at 50,000 records for 8 and 16 lanes. This estimates iCE40-family
  primitives; it does not select a device or establish fit or timing.

Latest Yosys 0.33 `stat` results after `memory_dff; memory_collect`:

| Lanes | Per-bank depth | `$mem_v2` cells | Generic hierarchy cells |
| ---: | ---: | ---: | ---: |
| 8 | 6,250 | 8 | 1,401 |
| 16 | 3,125 | 16 | 2,705 |

Yosys merged each synchronous bank read-data register into its memory cell.
The 7 unique, non-fatal warnings (19 occurrences per elaboration) report
unpacked lane-index/address/data arrays being lowered to registers; the record
storage itself remains `$mem_v2`. Generic `stat` reports zero mapped memory
bits at this stage because the memories remain abstract cells. The reported
cell totals are not FPGA primitive counts.

The generic 50,000-record hierarchy reports also show 291 `$mux` cells at
8 lanes and 555 at 16 lanes; memories are still abstract `$mem_v2` cells at
that stage. Per-module generic counts are 10 cells per `record_bank` (including
one `$mem_v2`), 69 for `search_dispatcher`, and 136 per `record_comparator`.
The comparator count doubles from 8 to 16 instances (1,088 to 2,176 cells).
The `multi_lane_engine` module reports 181 and 333 cells respectively,
including its submodule instances.

Run the mapped report with:

```sh
make yosys-tech
# Or, inside the already-built synth service:
docker compose run --rm synth make synth-ice40-check
```

Yosys maps the 512-bit banks to `SB_RAM40_4K` blocks and maps surrounding logic
to iCE40 LUTs, carry cells, and flip-flops. Latest `synth_ice40` results:

| Lanes | Total cells | Wire bits | `SB_RAM40_4K` | `SB_LUT4` | `SB_CARRY` | `SB_DFF*` family |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 65,209 | 334,768 | 6,656 | 48,485 | 4,222 | 5,846 |
| 16 | 123,635 | 457,740 | 6,656 | 98,391 | 7,888 | 10,700 |

The RAM-block count remains constant because total storage stays at 50,000
records; doubling lanes increases comparator and control logic. The 6,656
blocks greatly exceed a single iCE40 device's BRAM capacity, so this is an
architecture-mapping comparison, not a feasible device fit. The final mapped
netlist absorbs multiplexing into RAM and LUT cells, so it has no separate
`$mux` count. Six 64-bit ordering comparisons per comparator lane and the
wide shared query/control buses are major logic and fanout considerations.
Yosys reports 7 unique, non-fatal lane-array lowering warnings (19 occurrences)
plus an ABC combinational-network warning; it reports zero structural problems.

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

Last recorded container verification: **PASS**, 29 records and 38 queries
matched the C++ golden model across 1,141 clock cycles. Scale verification also
passed at 10,000 and 100,000 records with zero hit-index mismatches.
