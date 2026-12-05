# Copilot project instructions

## Project purpose

Maintain a cycle-accurate SystemVerilog comparator for 64-byte electronic
component records, simulated with Verilator and checked against a C++ golden
model. Keep the workflow isolated in Docker Compose so it can be used on
macOS with Docker Desktop, including Apple Silicon and amd64 hosts.
The optional HTTP demo is a localhost-only interface to the existing C++
multi-lane/DMA simulator, including RTL-evaluated masked SKU matching.

## Architecture and behavior

- The record is a 512-bit little-endian packed value:
  - Bits `[15:0]`: 16-bit supplier ID.
  - Bits `[159:16]`: 144-bit flags.
  - Bits `[191:160]`: 32-bit exact SKU hash.
  - Bits `[255:192]`, `[319:256]`, `[383:320]`: three IEEE-754 float64
    parameters, respectively.
  - Bits `[495:384]`: 14-byte MPN.
  - Bits `[511:496]`: 16-bit category.
- Query criteria are separate inputs. `category_en`, `sku_en`,
  `supplier_en`, and `param0_en`/`param1_en`/`param2_en` disable their
  respective checks when low. SKU, MPN, and flags use masked equality:
  `(record & mask) == (query & mask)`; zero masks are don't-care.
- With `dual_hit_en`, the part-number condition is
  `((|mpn_mask) && mpn_match) || (sku_en && (|sku_mask) && sku_match)`, so
  zero masks disable that candidate in dual-hit mode. Category, supplier,
  flags, and enabled ranges remain ANDed with this condition.
- Each enabled float parameter must be within its query's inclusive min/max
  range. NaN comparisons do not match. RTL uses bitwise IEEE-754 ordering
  rather than `$bitstoreal`/`real` operators.
- `rtl/record_comparator.sv` has two registered pipeline stages, no stalls,
  active-low synchronous reset, and propagates `in_valid` to `out_valid`.
- `rtl/multi_lane_engine.sv` composes one comparator and one synchronous record
  bank per lane. `NUM_LANES` is configurable (the test suite builds 8 and 16);
  `MEM_DEPTH` defaults to 50,000. Records are interleaved across banks by
  global index, each bank reads one 512-bit record per cycle, and the bank's
  one-cycle read-valid feeds the comparator's two registered stages, retaining
  the three-edge bank-to-result path. Index metadata follows those valid
  stages; `done` waits until the output valid is consumed into `hit_count`.
  The top has no ready/pipeline-enable input; hold query controls stable until
  `done` and drain all valid lane results.
- `rtl/record_bank.sv` uses synchronous enabled reads/writes; the memory and
  read-data register are not reset, preserving RAM inference. Its
  `ram_style="block"` attribute is only a synthesis hint. One bank-read cycle
  precedes the comparator's two registered stages, and index metadata follows
  that same latency.
- `rtl/search_dispatcher.sv` uses mode `00` for full sweep, `01` for full-range
  chunked scan, and `10` for category slice. Approach B advances through the
  full active range in `batch_size` chunks without inserted gaps and reports
  completed chunk count. Approach C receives category-slice start/count from
  the caller; it clamps those bounds to the active record range and treats
  empty slices as zero scan groups. The caller must load records sorted by
  category and provide correct contiguous bounds. The multi-lane testbench
  builds those bounds and covers empty, single-record, oversized, and
  category-disabled fallback slices.
- Multi-lane hit indices are packed in lane order and checked against the
  golden model. `total_cycles` includes scan startup/drain reporting,
  `active_cycles` counts issue cycles, and `hit_count` is per search. A
  nonempty scan reports `total_cycles = active_cycles + 4`; an empty scan
  completes in one cycle. Batch counters include any final partial batch.
- `sim/record_codec.*` maps the 64-byte packed record to those exact slices;
  MPN is ASCII in the data files and copied in source order to byte offsets
  48-61. With the little-endian byte packer, its first character occupies
  bits `[391:384]`; verify this within-field order against any external host
  packer. Hexadecimal masks are represented most-significant byte first in
  files and converted to the corresponding packed bit positions.
- The testbench models both sequential stages: on each rising edge, the RTL
  transfers the previous stage-1 result to the output while capturing the
  current input comparison in stage 1. Check valid and match every cycle,
  including query boundaries, inserted bubbles, unaligned slices, partial
  final batches, and final drain. Completion must follow the last hit-count
  update.
- The testbench drives the Phase 2 ports directly and checks every valid and
  invalid cycle across query boundaries, inserted bubbles, and final drain.
  Approach B micro-batch exclusions are represented by `in_valid=0`; they do
  not alter comparison inputs or pipeline latency. Approach A/C search routing
  is dispatcher metadata in the single-lane harness, while category
  wildcarding uses `category_en`. The multi-lane engine's Approach B instead
  scans the full range in chunks; the existing per-ID `micro_batch` list is
  not a hardware chunk selector.
- Directed simulation vectors cover signed zero, positive and negative
  infinity, and quiet/signaling NaNs in both records and query bounds. ASIC/
  Phase 4 readiness still requires target synthesis and area/timing checks for
  the 64-bit IEEE-754 comparator.

## Key files

- `rtl/record_comparator.sv`: RTL module and record/query comparison behavior.
- `rtl/record_bank.sv`, `rtl/search_dispatcher.sv`, and
  `rtl/multi_lane_engine.sv`: synchronous storage banks, search scheduler, and
  parameterized multi-lane top.
- `sim/tb_phase1.cpp`: CLI parsing, Verilator driving, latency scoreboard,
  mismatch checks, and `[FOUND]`/`[NOT FOUND]` query reporting.
- `sim/tb_multi_lane.cpp`: 8/16-lane Verilator runs across A/B/C, including
  lane-valid alignment, complete hit-index sets, counters, and throughput.
- `sim/multi_lane_boundary_tests.*`: directed Approach C boundary test cases.
- `sim/dma_contract.h`: host/engine descriptor, query, completion, and hit
  contract, including FIFO and empty-slice rules.
- `sim/host_dma_sim.*` and `sim/tb_dma_dispatch.cpp`: ping-pong DMA staging,
  host dispatch, and 8-/16-lane hit-set and cycle verification.
- `sim/demo_dataset.*`: CSV/JSON or deterministic record loading and the
  category-to-contiguous-slice index for Approach C, including declared empty
  category slices in JSON catalog metadata.
- `sim/query_api_server.cpp` and `sim/query_api_worker.cpp`: local HTTP query
  translation and lane-specific Verilator workers with golden-model checks.
- `scripts/demo_api_smoke.py`: HTTP load, automatic mode selection, hit-set,
  and clean-shutdown smoke test.
- `scripts/generate_bench_catalog.py` and `data/client_queries.json`: seeded
  100,000-record benchmark catalog generator and portable client query suite.
- `sim/run_benchmark_suite.py`: two-lane-count API benchmark and CSV/Markdown
  report exporter.
- `sim/record_types.hpp`: shared record and query data types.
- `sim/record_codec.hpp` / `sim/record_codec.cpp`: 512-bit record packing and
  IEEE-754 float64 bit conversion.
- `sim/data_loader.hpp` / `sim/data_loader.cpp`: CSV/JSONL input and in-memory
  synthetic record generation for `--scale-gen`.
- `sim/golden_model.hpp` / `sim/golden_model.cpp`: software match evaluation.
- `sim/verification_report.hpp` / `sim/verification_report.cpp`: hit-index
  set diagnostics and throughput reporting.
- `data/records_components.csv`: 29 synthetic component records and the seed data
  for medium-scale generated runs. Parameter values may use decimal text or
  `bits:` followed by 16 hexadecimal IEEE-754 bits.
- `data/queries.jsonl`: found/not-found query corpus, including exact,
  inclusive-boundary, masked, mismatch, signed-zero, infinity, and NaN cases.
- `Makefile`: local build/test/clean targets.
- `Dockerfile`: multi-stage Ubuntu 24.04 image, Verilator toolchain, and
  nlohmann JSON header dependency.
- `Dockerfile.yosys`: separate Ubuntu 24.04 Yosys image for generic synthesis
  statistics; it does not change the simulation image.
- `docker-compose.yml`: isolated simulation and synthesis services, plus a
  separate demo API service with a project-scoped network and loopback-only
  `127.0.0.1:8080` publication. Normal simulation runs publish no host ports.
- `.env.example`: Compose project-name setting. Keep `.env` local and ignored.
- `README.md`: setup, test, and cleanup instructions for developers.

## Build, test, and cleanup

Use Docker Compose as the canonical environment:

```sh
cp .env.example .env
docker compose run --build --rm sim
```

The command above builds the image and runs `make test`. For an incremental
run after source-only changes:

```sh
docker compose run --rm sim
```

Inside the container, `make test` builds/runs the single-lane regression,
both multi-lane baseline configurations, and the 8-/16-lane simulated DMA
suite. `make test-dma-sim` runs only the host-DMA harness. Use
`make test-dma-sim DMA_ARGS="--scale-gen 10000 --dma-latency 8"` to configure
the DMA exercise; `--batch-size` and `--hit-fifo-capacity` are also available.
`make test-demo-api` runs the local HTTP smoke test. From the host,
`make run-demo-api` runs the optional API container in the foreground on
`http://127.0.0.1:8080`; stop it with Ctrl-C. It automatically chooses C for
indexed categories, otherwise B when the selected batch is smaller than the
dataset, and A for a dataset fitting in one batch. The API does not accept a
caller-selected approach. Its CSV/JSON load paths are restricted to `data/`.
`make generate-bench-data` creates the ignored deterministic 50,000-record
catalog; set `CATALOG_SIZE=100000` for a 100,000-record catalog. The demo
workers are elaborated with `MEM_DEPTH=100000`; regression and Yosys defaults
remain independent. `make run-bench-suite` runs the portable 42-query suite
serially at 8 and 16 lanes; `make run-batch-bench` runs it concurrently against
100,000 records and writes ignored CSV/Markdown reports under `reports/`.
`POST /v1/search` remains one query per request. A bounded server queue
coalesces concurrent requests, loads the catalog once per worker batch, and
deduplicates identical queued predicates; distinct predicates require separate
hardware scans. Responses report batch size and queue wait, and support
`include_matches: false` for large result sets. SKU and MPN searches use
pattern/mask registers in the comparator; zero masks are wildcards. The HTTP
translator compiles `sku_prefix` into SKU pattern/mask bits. Inverted numeric
price bounds remain empty results in both RTL and the golden model.
`make build` builds the single-lane testbench; `make build-multi8` and
`make build-multi16` build the multi-lane variants. `make clean` removes
`build/obj_dir`. Rebuild the image with `--build` whenever Dockerfile or
toolchain requirements change.

Run medium-scale synthetic verification with `make test-scale-10k`,
`make test-scale-100k`, or `make test-scale` inside the container.
The generator repeats seed rows with unique IDs; these runs validate scan
volume and multi-hit behavior, not realistic catalog diversity.

Run multi-lane medium-scale verification with `make test-multi-10k`,
`make test-multi-50k`, or `make test-multi-scale`. These test both lane counts
across A/B/C and report per-mode cycle totals, hit counts, scan throughput, and
query throughput. The multi-lane binaries accept `--batch-size <records>` to
configure Approach B (default 256). Doubling lanes approximately halves sweep
cycles while doubling comparators and 512-bit bank read ports; shared query
controls also have higher fanout. These are simulation results, not synthesis
timing.

Run strict RTL lint with `make lint`; this uses `verilator --lint-only -Wall`
on the single-lane top and the 8- and 16-lane multi-lane top configurations.
Run `make yosys-stat` or `docker compose run --build --rm synth` for generic
Yosys statistics. `make yosys-tech` runs the Yosys 0.33 iCE40 mapping for
8/16 lanes at 50,000 records. `make synth-check` runs the generic report where
Yosys is available or prints exact host commands when it is not. The iCE40
mapping is an architecture comparison, not a device-fit or timing report.

Use `docker compose down` to remove this project's containers/network while
retaining its named build-cache volume. `docker compose down -v` also removes
that cache. Do not remove unrelated Docker resources or other projects'
volumes.

## Keeping this handoff current

- Treat this file as the portable Copilot handoff for future work on another
  machine.
- When changing architecture, record layout, comparison semantics, toolchain,
  environment variables, Compose services, or build/test commands, update this
  file and the relevant README sections in the same change.
- Keep commands and behavior aligned with the actual `Makefile`, Dockerfile,
  Compose configuration, RTL, and testbench. Do not preserve stale
  verification claims; rerun the documented container test after changes and
  update the README's recorded result when test coverage or results change.
- Keep the environment project-scoped. Do not add host ports or backing
  services unless the project requirements call for them. Keep generated build
  output in the named volume rather than binding heavy build directories from
  the host.
- Prefer focused tests for changed behavior. Report a blocked Docker
  verification clearly instead of claiming it passed.

The data-driven simulation was verified with
`docker compose run --rm sim`: 29 records and 38 queries passed across
1,141 clock cycles with zero RTL/golden-model mismatches.
The default `make test` now also runs the host-DMA simulator at 8 and 16 lanes;
both passed all three modes with zero hit-set mismatches, including its
directed empty-slice and invalid-descriptor checks. `make test-dma-sim` passed
with generated 10,000- and 50,000-record datasets. At 50,000 records, each
configuration uploaded 196 descriptors with 49,752 transfer/load overlap
cycles. The latest 50,000-record DMA simulation reported 303,897 wall cycles
for A/B and 218,985 for C at 8 lanes; at 16 lanes it reported 167,148 for A/B
and 124,694 for C, with zero mismatches.
The HTTP smoke test passed CSV and JSON dataset load and deterministic
generation, category and unscoped searches on both lane counts,
unknown-category fallback, golden-model parity, and clean server shutdown.
The API uses a loopback-only published port and leaves the normal
simulation/test commands unpublished.
Strict `make lint` passed for the comparator and 8-/16-lane multi-lane
configurations with zero warnings. The isolated Yosys 0.33 container parsed
the RTL and reported one `$mem_v2` per lane in the generic flow. An iCE40
architecture mapping is also available, but no specific device fit or timing
result is available.
The generic hierarchy reports 1,401 cells for 8 lanes and 2,705 for 16 lanes.
Yosys 0.33 needs deferred `read_verilog` plus `chparam` before `hierarchy`;
the direct `hierarchy -chparam` sequence asserts in that packaged version.
The `synth_ice40` report at 50,000 records maps to 6,656 `SB_RAM40_4K` blocks
for either lane count; LUT4 counts are 48,485 (8 lanes) and 98,391 (16 lanes).
This exceeds a single iCE40 device's BRAM capacity. Non-fatal warnings cover
lane-local arrays lowered to registers and an ABC combinational-network note;
the synthesis check reports no structural problems.
Single-lane scale verification passed at 10,000 records / 360,037 cycles and
100,000 records / 3,600,037 cycles. Multi-lane hit-set verification passed at
10,000 and 50,000 records for 8 and 16 lanes across A/B/C. At 50,000 records,
Approach A/B used 237,652 total cycles (237,500 active) with 8 lanes and
118,902 (118,750 active) with 16; Approach C used 158,993 (158,844 active)
and 79,576 (79,427 active), respectively.
