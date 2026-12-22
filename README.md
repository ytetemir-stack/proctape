# proctape

![proctape: see every process a command started, on a timeline](docs/media/cover.jpg)

Run any command and see every process it created, on an interactive timeline.

```sh
proctape make -j4        # writes proctape.html, open it in a browser
```

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/timeline-dark.png">
  <img alt="Timeline of a parallel build: one bar per process, nested by parent, coloured by program" src="docs/timeline-light.png">
</picture>

Why is this build slow? Which step of the script failed? What does this
installer actually run? `proctape` answers by recording forks, execs, exits,
signals and threads with `ptrace`, and saving them as one HTML file that works
offline. It is about 1,200 lines of C11 with no dependencies, plus a viewer in
plain JavaScript that is embedded into the binary.

[docs/example.html](docs/example.html) is a real recording: download it and open
it in a browser.

## Demo

[![Watch the video (30 s)](docs/media/proctape-demo.gif)](docs/media/proctape-demo.mp4)

[Watch the video (30 s)](docs/media/proctape-demo.mp4)

<p>
  <a href="docs/media/zoom.jpg"><img src="docs/media/zoom.jpg" width="49%" alt="A zoomed timeline with the details of one compiler process"></a>
  <a href="docs/media/tree.jpg"><img src="docs/media/tree.jpg" width="49%" alt="The text tree of a script, with the failed step highlighted"></a>
</p>

<sub>Real recordings: a parallel build of <a href="https://github.com/ytetemir-stack/c-shell">c-shell</a> and a small script with a missing file. The report is the actual HTML page; the windows and the cursor are drawn, and waiting is cut.</sub>

## The critical path

In a parallel build most processes do not matter: something else was slower
anyway. The **Critical path** button dims them and leaves the chain that decided
the total time, with the time spent per program.

![The same build with only the critical path highlighted](docs/critical-path.png)

It is found by walking back from the end: the child that finished last is the
one its parent was waiting for, so follow it, then continue from the moment it
was started. This is an estimate based on lifetimes. `proctape` does not see what
a process was really blocked on.

## What it shows

- The process tree, with each `exec` as its own segment: `sh` that turns into
  `env` that turns into `python3` is one bar of three colours
- Exit codes and fatal signals, and a filter for failed processes
- Signals, with the PID that sent them, and Ctrl+Z style pauses
- Threads, CPU time and peak memory of each process
- The full command line of every process, ready to copy
- A sortable table, dark mode, keyboard control

Zoom by dragging across the timeline or with Ctrl + wheel; double-click a bar to
fit it to the screen.

For a quick look without a browser there is a text tree:

```console
$ proctape --tree sh -c 'gzip -k notes.txt; sort missing | head -1'
sort: cannot read: missing: No such file or directory
sh -c gzip -k notes.txt; sort missing | head -1  [26701] 14.6 ms
|-- gzip -k notes.txt  [26702] 3.6 ms
|-- sort missing  [26703] 8.2 ms, exit 2
`-- head -1  [26704] 8.0 ms
proctape: 4 processes in 14.6 ms
```

## Build and install

Linux and a C11 compiler are all you need.

```sh
make
sudo make install      # /usr/local/bin/proctape and a man page
```

```
-o, --output FILE  where to save (default: proctape.html, - for stdout);
                   a name ending in .json selects JSON
-j, --json         write JSON instead of HTML
-t, --tree         also print the process tree to stderr; without -o,
                   no file is written
-d, --detach       stop recording when the command exits, even if it
                   left background processes behind
-n, --no-args      record program names only, not their arguments
-q, --quiet        no summary line
```

The exit status of the command is passed through, so `proctape` can be put in
front of a command in a script. The JSON is described in
[docs/FORMAT.md](docs/FORMAT.md).

**Before you share a recording:** it contains full command lines and directory
names. If something passes passwords or tokens as arguments, use `--no-args`.

## How it works

```
 proctape                                      the command
    │ fork ───────────────────────────────────► waits on a pipe
    │ PTRACE_SEIZE + TRACEFORK, TRACEVFORK,
    │   TRACECLONE, TRACEEXEC, TRACEEXIT
    │ close the pipe ─────────────────────────► execvp()
    │
    │ ◄── fork / exec / exit / signal stops ─── and all descendants,
    │     read /proc, PTRACE_CONT ────────────► attached by the kernel
    ▼
 struct trace ──► JSON ──► HTML viewer
```

| File | Job |
|---|---|
| `src/tracer.c` | the ptrace event loop |
| `src/procfs.c` | command line, CPU time and memory from `/proc` |
| `src/trace.h` | the recording in memory |
| `src/report_*.c` | JSON, HTML and text output |
| `web/viewer.html` | the timeline |

Some details that took care:

- **System calls run at full speed.** Tracees stop only when a process is
  created, execs, exits or gets a signal, unlike under `strace`.
- **Events arrive out of order.** A child can report its first stop, or even
  its death, before its parent's fork event is read. The child is recorded on
  first sight and linked to its creator later.
- **Job control keeps working.** `PTRACE_SEIZE` with `PTRACE_LISTEN` leaves a
  stopped process stopped and still lets `SIGCONT` wake it. With the older
  `PTRACE_ATTACH` a tracer cannot do this properly.
- **Ctrl+C is not delivered twice.** The terminal signals the whole process
  group, so `proctape` forwards only signals that were sent to it alone
  (`si_code` tells which).
- **A thread can call `exec`.** The kernel then kills the other threads and
  gives the caller the PID of the main one.
- **Reports are safe to open.** Command lines are arbitrary bytes, so they are
  cleaned up to valid UTF-8, `<` is escaped in the embedded JSON, and the viewer
  inserts text only through `textContent`.

### Overhead

Median of 5 runs on a 4-core virtual machine:

| Command | Alone | `proctape` | `strace -f` |
|---|---|---|---|
| `make -B` of a small C project | 0.73 s | 0.75 s | 3.06 s |
| 1,000 × `/bin/true` in a loop | 1.32 s | 1.80 s | 5.66 s |

The cost is per process, about half a millisecond, not per system call.
(`strace -f` logs every system call here, which is a bigger job.)

## Limits

- An `exec` that failed is not recorded, because the kernel reports only
  successful ones.
- `sudo` and other set-user-ID programs do not gain privileges under a tracer.
- A process that is already being traced, such as one under `gdb`, cannot be
  recorded.
- Processes started by a daemon on request (`docker run`, `systemctl start`)
  are the daemon's children, not the command's.

For deeper questions, see
[`strace`](https://strace.io) for system calls,
[`tracexec`](https://github.com/kxxt/tracexec) for exec details in a terminal
UI, and [`perf`](https://perf.wiki.kernel.org) for where CPU time goes.

## Tests

```sh
make test          # 35 end-to-end tests of the recorder, needs Python 3.9+
make asan          # the same under AddressSanitizer and UBSan
make test-viewer   # 8 tests of the report in Chromium, needs Playwright
```

CI builds with gcc and clang.
