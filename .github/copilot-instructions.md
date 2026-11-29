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
- Query criteria are separate inputs. Category, SKU, and supplier compare
  exactly. MPN and flags use masked equality:
  `(record & mask) == (query & mask)`.
- Each float parameter must be within its query's inclusive min/max range.
  NaN comparisons do not match.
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
- Phase 1 RTL has no category/supplier enables, SKU prefix mask, or dual-hit
  mode. The golden model handles dispatcher semantics, and the testbench maps
  each record/query pair to effective strict-RTL inputs. These tests validate
  golden query outcomes and pipeline alignment, not hardware support for
  wildcard/slice, SKU-prefix, or MPN-or-SKU behavior. Carry those controls into
  the next RTL phase.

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
- `data/records_components.csv`: 24 synthetic component records and the seed data
  for medium-scale generated runs.
- `data/queries.jsonl`: found/not-found query corpus, including exact,
  inclusive-boundary, masked, and mismatch cases.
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
`docker compose run --build --rm sim`: 24 records and 20 queries passed across
501 clock cycles with zero RTL/golden-model mismatches.
Scale verification passed at 10,000 records / 200,021 cycles and 100,000
records / 2,000,021 cycles with zero hit-index mismatches. The latest recorded
wall-clock results were 0.034688 s and 0.315853 s, respectively, in the
current Docker environment.
