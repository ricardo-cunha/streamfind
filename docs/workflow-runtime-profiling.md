# Workflow runtime profiling

The opt-in trace records elapsed wall time using a monotonic clock. Set
`STREAMFIND_RESULT_TIMING_LOG` to an absolute JSONL path under the checkout's
`tmp/logs/` before starting the packaged service. Restart the service to change
the setting. The trace also contains existing scheduler and inventory records.

Summarize a completed run with

```powershell
sfdev script run cpp/summarize_workflow_timings.py -- tmp/logs/<log>.jsonl --session <session-id>
```

The summary selects the latest completed run in the session. Pass `--run N`
to select an earlier completed run, counting from one.

Stage durations are inclusive. Worker output publication includes the service
store publication, and worker execution includes allocation and finish.
Database queries include cancellation checks in the original measurements.
Do not add these nested totals to the enclosing durations. Tracing itself
adds overhead.

## Van Deemter measurements, Windows Release, 22 December 2026

Fresh projects, seven flow rates, 600 worker steps and 1,022 published results
per run. Both execution modes completed. These are single runs with tracing
enabled, so repeat without tracing before claiming a speedup.

| Mode | Workflow wall time | Allocation lock wait | Store publication |
| --- | ---: | ---: | ---: |
| Detailed | 190.3 s | 19.0 s | 10.3 s |
| Pipeline | 290.3 s | 50.4 s | 10.6 s |

Pipeline was slower in this comparison. The trace does not establish a general
performance ranking. Both modes retain the same number of results.

### Detailed run stages

| Stage | Calls | Total | Mean |
| --- | ---: | ---: | ---: |
| Worker round trip | 600 | 95.93 s | 159.88 ms |
| Worker execution | 600 | 91.47 s | 152.44 ms |
| Output allocation | 1,022 | 69.33 s | 67.83 ms |
| Output finish | 1,022 | 19.50 s | 19.08 ms |
| Publication request | 1,022 | 18.71 s | 18.31 ms |
| Store publication | 1,022 | 10.34 s | 10.12 ms |
| Payload digest | 1,022 | 4.96 s | 4.85 ms |
| Store commit | 1,022 | 3.94 s | 3.86 ms |
| Store allocation | 1,022 | 1.90 s | 1.86 ms |
| Allocation lock wait | 1,022 | 18.96 s | 18.55 ms |
| Handle transfer and setup | 1,022 | 0.07 s | 0.07 ms |
| Result registration | 600 | 35.26 s | 58.77 ms |
| Result description | 1,022 | 1.42 s | 1.39 ms |
| Input resolution | 674 | 15.18 s | 22.52 ms |
| Cancellation check | 976 | 22.90 s | 23.46 ms |
| Project JSON query | 979 | 22.94 s | 23.44 ms |
| Output write | 1,022 | 0.14 s | 0.14 ms |

### Detailed run by operation

Times include worker round trip and per-step registration. They exclude
input resolution and other graph bookkeeping outside the worker runner.

| Operation | Calls | Total s | Mean ms |
| --- | ---: | ---: | ---: |
| Real arithmetic | 112 | 18.64 | 166.43 |
| Prepare pair | 42 | 17.15 | 408.31 |
| Highest peak | 28 | 15.40 | 550.01 |
| Table XY to arrays | 42 | 14.21 | 338.23 |
| Summarize rows | 42 | 12.56 | 298.92 |
| Subtract reference | 56 | 10.99 | 196.26 |
| Interpolate | 42 | 8.27 | 196.99 |
| Read CSV | 42 | 6.61 | 157.43 |
| Stack rows | 35 | 6.27 | 179.03 |
| Lookup real string | 42 | 6.17 | 146.85 |
| Detect peaks | 28 | 5.48 | 195.70 |
| Paired extremum | 21 | 5.17 | 246.00 |
| Real values to array | 14 | 2.30 | 164.55 |
| Append real arrays | 14 | 1.94 | 138.64 |
| Robust baseline | 7 | 1.81 | 258.12 |
| Arrays to table | 8 | 1.62 | 202.21 |
| Common grid | 7 | 1.31 | 187.07 |
| Real value | 7 | 1.05 | 150.39 |
| Create real array | 3 | 1.10 | 367.85 |
| Create real | 7 | 0.72 | 102.92 |
| Inverse linear fit | 1 | 0.25 | 252.28 |

## Optimization priorities

1. Replace repeated database cancellation polling with the existing
   cancellation signal, preserving cancellation and shutdown behavior.
2. Reduce manager-lock hold time around result publication and allocation.
   Measure lock holders and preserve lease ownership while moving I/O.
3. Batch result registration where visibility requirements allow, and measure
   transaction cost. Pipeline mode needs investigation before it is preferred.
4. Resolve inputs from current-run references and indexed lookups where
   possible. Avoid scanning the full inventory repeatedly.
5. Re-run fresh detailed and pipeline projects with tracing disabled and
   compare correctness, cancellation, and retained results.

Raw records are in the worktree's `tmp/logs/vandeemter-workflow-timing-all.jsonl`.
The generated projects are under `tmp/projects/profile-vandeemter-*-20261222.sf`.

## Optimized run, Windows Release, 22 December 2026

The project keeps a DuckDB instance open, checks the service cancellation
signal during graph execution, and writes the launch snapshot once per run.
Result allocation and publication release the manager lock during filesystem
work. Registration and input metadata inspection avoid rehashing payloads
already validated at publication. Reads of actual payloads retain validation.

| Detailed run | Before | After |
| --- | ---: | ---: |
| Traced workflow time | 190.3 s | 82.8 s |
| Input resolution | 15.18 s | 2.10 s |
| Result registration | 35.26 s | 7.84 s |
| Output allocation | 69.33 s | 46.60 s |
| Worker round trip | 95.93 s | 66.75 s |

The traced run retained 1,022 results across 600 worker steps. A separate
fresh untraced run completed in 81.2 seconds using the persisted run history.
Both final tables contained seven rows. These are single-run observations on
this machine. The original measurements used tracing, and nested stage totals
overlap. Raw optimized records are in
`tmp/logs/optimized-workflow-timing.jsonl`.
