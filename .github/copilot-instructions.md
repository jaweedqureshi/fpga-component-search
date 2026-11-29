# Copilot project instructions

## Project purpose

Maintain a cycle-accurate SystemVerilog comparator for 64-byte electronic
component records, simulated with Verilator and checked against a C++ golden
model. Keep the workflow isolated in Docker Compose so it can be used on
macOS with Docker Desktop, including Apple Silicon and amd64 hosts.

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
  respective checks when low. MPN and flags use masked equality:
  `(record & mask) == (query & mask)`; zero masks pass as don't-care.
- SKU comparison is exact 32-bit equality; there is no SKU-prefix mask port.
  With `dual_hit_en`, the part-number condition is
  `((|mpn_mask) && mpn_match) || (sku_en && sku_match)`, so zero MPN mask
  disables the MPN candidate in dual-hit mode. Category, supplier, flags, and
  enabled ranges remain ANDed with this condition.
- Each enabled float parameter must be within its query's inclusive min/max
  range. NaN comparisons do not match. RTL uses bitwise IEEE-754 ordering
  rather than `$bitstoreal`/`real` operators.
- `rtl/record_comparator.sv` has two registered pipeline stages, no stalls,
  active-low synchronous reset, and propagates `in_valid` to `out_valid`.
- `sim/record_codec.*` maps the 64-byte packed record to those exact slices;
  MPN is ASCII in the data files and is packed into the high end of the MPN
  field. Hexadecimal masks are represented most-significant byte first in the
  files and converted to the corresponding packed bit positions.
- The testbench models both sequential stages: on each rising edge, the RTL
  transfers the previous stage-1 result to the output while capturing the
  current input comparison in stage 1. Check valid and match every cycle,
  including query boundaries, inserted bubbles, and final drain.
- The testbench drives the Phase 2 ports directly and checks every valid and
  invalid cycle across query boundaries, inserted bubbles, and final drain.
  Approach B micro-batch exclusions are represented by `in_valid=0`; they do
  not alter comparison inputs or pipeline latency. Approach A/C search routing
  is dispatcher metadata, while category wildcarding uses `category_en`.
- Directed simulation vectors cover signed zero, positive and negative
  infinity, and quiet/signaling NaNs in both records and query bounds. ASIC/
  Phase 4 readiness still requires target synthesis and area/timing checks for
  the 64-bit IEEE-754 comparator.

## Key files

- `rtl/record_comparator.sv`: RTL module and record/query comparison behavior.
- `sim/tb_phase1.cpp`: CLI parsing, Verilator driving, latency scoreboard,
  mismatch checks, and `[FOUND]`/`[NOT FOUND]` query reporting.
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
- `docker-compose.yml`: isolated project network and persistent named build
  cache; no ports or backing services.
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

Inside the container, `make test` builds and runs the testbench. `make build`
only builds; `make clean` removes `build/obj_dir`. Rebuild the image with
`--build` whenever Dockerfile or toolchain requirements change.

Run medium-scale synthetic verification with `make test-scale-10k`,
`make test-scale-100k`, or `make test-scale` inside the container.
The generator repeats seed rows with unique IDs; these runs validate scan
volume and multi-hit behavior, not realistic catalog diversity.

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
`docker compose run --rm sim`: 29 records and 36 queries passed across
1,081 clock cycles with zero RTL/golden-model mismatches.
Scale verification passed at 10,000 records / 360,037 cycles and 100,000
records / 3,600,037 cycles with zero hit-index mismatches. The latest recorded
wall-clock results were 0.068333 s and 0.629815 s, respectively, in the
current Docker environment.
