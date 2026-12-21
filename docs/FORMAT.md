# Recording format

`proctape --json` writes one JSON object. The HTML report contains the same
object in `<script type="application/json" id="trace">`.

Times are nanoseconds since the start of the recording. A value that is
unknown, or has not happened yet, is `null`.

| Field | Meaning |
|---|---|
| `format` | version of this format, currently `1` |
| `command` | the command line given to proctape |
| `cwd` | directory it was started in |
| `started_at_ms` | wall-clock start, milliseconds of Unix time |
| `duration` | length of the recording |
| `procs` | all processes; the first one is the command itself |

Each process:

| Field | Meaning |
|---|---|
| `pid` | process ID; the kernel can reuse it, so use the array index as the key |
| `parent` | index in `procs` of the process that created it, `null` for the first |
| `birth` | `root`, `fork`, `vfork` or `clone` |
| `start`, `end` | lifetime; `end` is `null` if it outlived the recording |
| `exit` | exit code, `null` if it was killed or is still running |
| `killed_by`, `core` | fatal signal, and whether it dumped core |
| `cpu` | CPU time of all its threads, without its children |
| `rss_kb` | peak resident memory in KiB, of the last program it ran |
| `execs` | programs it ran: `t`, `argv`, `exe`, `cwd`, `truncated` |
| `signals` | signals it received: `t`, `sig`, `from` (sender PID, `null` for the kernel) |
| `signals_dropped` | signals not stored because there were more than 2,000 |
| `pauses` | job-control stops: `from`, `to` |
| `threads` | threads besides the main one: `tid`, `start`, `end`, `name` |

An empty `execs` means the process never called `exec` and ran as a copy of its
parent. An `argv` longer than 32 KiB is cut and marked `truncated`.
Bytes that are not valid UTF-8 become U+FFFD.

Example: the five longest processes of a build, with [jq](https://jqlang.org).

```sh
proctape -o build.json make
jq -r '.procs | sort_by(.start - .end)[:5][] | "\((.end - .start) / 1e6) ms  \(.execs[-1].argv[:3])"' build.json
```
