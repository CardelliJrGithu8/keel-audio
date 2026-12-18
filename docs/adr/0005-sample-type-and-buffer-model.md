# ADR-0005: float32 canonical, double per unit, planar buffers

Status: Accepted (2026-09-03)

## Context

R-BUF-01 asks for float32 and float64 support, interleaved and planar layouts, zero-copy views and SIMD alignment. Hosts deliver planar float32 (and sometimes float64) buffers; devices deliver interleaved integer or float. Supporting every combination everywhere doubles the test and benchmark surface and slows the graph with runtime layout branches.

## Options

- **A. float32 is the canonical sample type of the graph, buses and engines; DSP units are templated on `float`/`double` and use double internally where numerically necessary; an optional double-precision graph build exists for products that need it; planar is the only internal layout, interleaved exists at I/O edges with conversion kernels.**
- **B. Fully generic runtime: sample type and layout are runtime properties of every buffer and node.** Maximum flexibility; per-access branches and combinatorial testing.
- **C. float64 everywhere.** Halves SIMD throughput and doubles memory traffic for negligible benefit in most products.

## Decision

Option A.

- `audio::View<T>`, `ConstView<T>`, `Buffer<T>` are templates over `T ∈ {float, double}`; `Interleaved<T>` is an edge type only.
- `graph::Plan` and engines are instantiated for `float`; `KEEL_GRAPH_SAMPLE=double` builds a double variant for offline or mastering products. Plans never mix sample types.
- Filters, resamplers, accumulators and coefficient computations use double where the numerical argument demands it (documented per unit); the SVF is preferred over transposed direct forms in float for low-frequency stability.
- Framework-owned buffers are 64-byte aligned and padded to the widest vector; host buffers are treated as unaligned unless proven otherwise at configuration time; kernels handle both.
- Additional representations (fixed point, half precision) are not supported; the template parameter is the extension point.

## Consequences

- One canonical path to optimise and test; double support is real but bounded.
- Interleaved processing is a conversion at the edge, never a kernel variant.
- Products needing mixed precision inside one graph split it into separate plans.

## Revisit when

A product requires a mixed-precision graph, or half-precision becomes relevant for accelerator offload (R-PERF-06).
