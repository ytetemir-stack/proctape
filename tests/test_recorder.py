#!/usr/bin/env python3
"""End-to-end tests: run real commands under proctape and check the recording.

Usage: python3 tests/test_recorder.py ./proctape
"""
import json
import os
import pty
import signal
import subprocess
import sys
import tempfile
import time
import unittest

PROCTAPE = os.path.abspath(sys.argv.pop(1) if len(sys.argv) > 1 else "./proctape")


def run(*args, **kwargs):
    kwargs.setdefault("timeout", 60)
    return subprocess.run([PROCTAPE, *args], capture_output=True, **kwargs)


def is_running(pid):
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(")", 1)[1].split()[0] != "Z"
    except FileNotFoundError:
        return False


class RecorderTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        self.out = os.path.join(self.dir, "out.json")

    def load(self):
        with open(self.out, encoding="utf-8") as f:
            trace = json.load(f)
        self.check_consistent(trace)
        return trace

    def record(self, *command, options=(), **kwargs):
        self.result = run("-q", "-o", self.out, *options, "--", *command, **kwargs)
        return self.load()

    def shell(self, script, **kwargs):
        return self.record("bash", "-c", script, **kwargs)

    def python(self, script, **kwargs):
        return self.record(sys.executable, "-c", script, **kwargs)

    def check_consistent(self, trace):
        """Facts that hold for every recording."""
        procs = trace["procs"]
        self.assertIsNone(procs[0]["parent"])
        for i, p in enumerate(procs):
            if i:
                self.assertIsNotNone(p["parent"])
                self.assertNotEqual(p["parent"], i)
            end = trace["duration"] if p["end"] is None else p["end"]
            self.assertLessEqual(p["start"], end)
            self.assertLessEqual(end, trace["duration"])
            times = [e["t"] for e in p["execs"]]
            self.assertEqual(times, sorted(times))
            if p["end"] is not None:
                self.assertNotEqual(p["exit"] is None, p["killed_by"] is None)
            for t in p["threads"]:
                self.assertGreaterEqual(t["start"], p["start"])

    def find(self, trace, program):
        found = [p for p in trace["procs"] if p["execs"]
                 and os.path.basename(p["execs"][-1]["argv"][0]) == program]
        self.assertEqual(len(found), 1, f"{program}: {found}")
        return found[0]

    # Exit status and output files

    def test_exit_status_is_passed_through(self):
        trace = self.shell("exit 7")
        self.assertEqual(self.result.returncode, 7)
        self.assertEqual(trace["procs"][0]["exit"], 7)

    def test_death_by_signal_is_128_plus_n(self):
        trace = self.shell("kill -KILL $$")
        self.assertEqual(self.result.returncode, 137)
        self.assertEqual(trace["procs"][0]["killed_by"], "SIGKILL")
        self.assertIsNone(trace["procs"][0]["exit"])

    def test_command_not_found(self):
        r = run("-o", self.out, "no-such-command-here")
        self.assertEqual(r.returncode, 127)
        self.assertIn(b"No such file", r.stderr)
        self.assertFalse(os.path.exists(self.out))

    def test_command_not_executable(self):
        self.assertEqual(run("-o", self.out, "/etc/passwd").returncode, 126)

    def test_unwritable_output_fails_before_running(self):
        flag = os.path.join(self.dir, "flag")
        r = run("-o", self.dir + "/missing/x.html", "touch", flag)
        self.assertEqual(r.returncode, 125)
        self.assertFalse(os.path.exists(flag))

    def test_no_command(self):
        r = run()
        self.assertEqual(r.returncode, 125)
        self.assertIn(b"Usage:", r.stderr)

    def test_existing_report_is_replaced(self):
        with open(self.out, "w") as f:
            f.write("x" * 100000)
        self.record("true")

    def test_failed_start_keeps_existing_report(self):
        with open(self.out, "w") as f:
            f.write("old")
        run("-o", self.out, "no-such-command-here")
        with open(self.out) as f:
            self.assertEqual(f.read(), "old")

    def test_html_contains_the_trace(self):
        path = os.path.join(self.dir, "r.html")
        run("-o", path, "echo", "</script><script>alert(1)</script>")
        with open(path, encoding="utf-8") as f:
            page = f.read()
        self.assertNotIn("__PROCTAPE_TRACE__", page)
        self.assertNotIn("alert(1)</script>", page)
        data = page.split('id="trace">')[1].split("</script>")[0]
        self.assertEqual(json.loads(data)["command"][1],
                         "</script><script>alert(1)</script>")
        self.assertTrue(page.rstrip().endswith("</html>"))

    def test_json_to_stdout(self):
        r = run("-j", "-o", "-", "true")
        self.assertEqual(len(json.loads(r.stdout)["procs"]), 1)

    def test_tree(self):
        r = run("-t", "bash", "-c", "true & (exit 3) & sleep 0.01; wait", cwd=self.dir)
        text = r.stderr.decode()
        self.assertIn("`-- sleep 0.01", text)
        self.assertIn("(fork) bash", text)
        self.assertIn("exit 3", text)
        self.assertEqual(os.listdir(self.dir), [])

    def test_streams_are_untouched(self):
        r = run("-q", "-o", self.out, "tr", "a-z", "A-Z", input=b"hello")
        self.assertEqual((r.stdout, r.stderr), (b"HELLO", b""))

    # Processes

    def test_pipeline_has_one_parent(self):
        trace = self.shell("echo x | cat | wc -c")
        self.assertEqual(self.find(trace, "cat")["parent"], 0)
        self.assertEqual(self.find(trace, "wc")["parent"], 0)

    def test_nested_parents(self):
        trace = self.shell("bash -c 'sleep 0.01; true'; true")
        sleep = self.find(trace, "sleep")
        middle = trace["procs"][sleep["parent"]]
        self.assertEqual(middle["execs"][0]["argv"], ["bash", "-c", "sleep 0.01; true"])
        self.assertEqual(middle["parent"], 0)

    def test_exec_chain_stays_one_process(self):
        trace = self.record("sh", "-c", "exec env sleep 0.01")
        self.assertEqual(len(trace["procs"]), 1)
        self.assertEqual([e["argv"][0] for e in trace["procs"][0]["execs"]],
                         ["sh", "env", "sleep"])

    def test_fork_without_exec(self):
        trace = self.python("import os\nif os.fork() == 0: os._exit(5)\nos.wait()")
        self.assertEqual(len(trace["procs"]), 2)
        self.assertEqual(trace["procs"][1]["execs"], [])
        self.assertEqual(trace["procs"][1]["exit"], 5)
        self.assertEqual(trace["procs"][1]["birth"], "fork")

    def test_cwd_and_exe(self):
        trace = self.shell("cd / && sleep 0.01; true")
        image = self.find(trace, "sleep")["execs"][0]
        self.assertEqual(image["cwd"], "/")
        self.assertTrue(image["exe"].startswith("/"))

    def test_resources(self):
        trace = self.python("import time\nx = bytearray(50 << 20)\n"
                            "while time.process_time() < 0.2: pass")
        self.assertGreater(trace["procs"][0]["cpu"], 0.2e9)
        self.assertLess(trace["procs"][0]["cpu"], 2e9)
        self.assertGreater(trace["procs"][0]["rss_kb"], 50 << 10)

    def test_many_processes(self):
        trace = self.shell("for i in $(seq 300); do /bin/true & done; wait")
        children = [p for p in trace["procs"] if p["parent"] == 0 and p["execs"]]
        self.assertGreaterEqual(len(children), 300)
        self.assertTrue(all(p["birth"] != "clone" for p in children))

    # Command lines are arbitrary bytes

    def test_odd_arguments(self):
        trace = self.record("true", 'q"\\', "new\nline", "", "\U0001f600", b"\xff\xc0\xaf")
        self.assertEqual(trace["procs"][0]["execs"][0]["argv"][1:],
                         ['q"\\', "new\nline", "", "\U0001f600", "\ufffd" * 3])

    def test_long_command_line_is_cut(self):
        trace = self.record("true", *["x" * 1000] * 100)
        image = trace["procs"][0]["execs"][0]
        self.assertTrue(image["truncated"])
        self.assertLess(len(image["argv"]), 40)

    def test_no_args(self):
        trace = self.shell("sleep 0.01; echo secret", options=["--no-args"])
        self.assertEqual(self.find(trace, "sleep")["execs"][0]["argv"], ["sleep"])
        self.assertEqual(trace["procs"][0]["execs"][0]["argv"], ["bash"])
        with open(self.out) as f:
            self.assertNotIn("secret", f.read())

    # Signals

    def test_signal_and_sender(self):
        trace = self.shell("sleep 5 & sleep 0.1; kill -TERM $!; wait")
        victim = next(p for p in trace["procs"] if p["killed_by"])
        self.assertEqual(victim["killed_by"], "SIGTERM")
        self.assertEqual(victim["signals"][0]["sig"], "SIGTERM")
        self.assertEqual(victim["signals"][0]["from"], trace["procs"][0]["pid"])

    def test_signals_are_capped(self):
        trace = self.python("import os, signal\n"
                            "signal.signal(signal.SIGUSR1, lambda *a: None)\n"
                            "for i in range(2500): os.kill(os.getpid(), signal.SIGUSR1)")
        self.assertEqual(self.result.returncode, 0)
        self.assertEqual(len(trace["procs"][0]["signals"]), 2000)
        self.assertEqual(trace["procs"][0]["signals_dropped"], 500)

    def test_stop_and_continue(self):
        trace = self.shell("sleep 0.5 & p=$!; sleep 0.1; kill -STOP $p; sleep 0.2;"
                           "kill -CONT $p; wait")
        stopped = [p for p in trace["procs"] if p["pauses"]]
        self.assertEqual(len(stopped), 1)
        pause = stopped[0]["pauses"][0]
        self.assertGreater(pause["to"] - pause["from"], 0.15e9)
        self.assertEqual(stopped[0]["exit"], 0)

    def test_sigterm_is_forwarded(self):
        p = subprocess.Popen([PROCTAPE, "-q", "-o", self.out, "sleep", "30"])
        time.sleep(0.4)
        p.terminate()
        self.assertEqual(p.wait(10), 143)
        self.assertEqual(self.load()["procs"][0]["killed_by"], "SIGTERM")

    def test_signal_state_is_inherited(self):
        script = "grep -E 'Sig(Blk|Ign)' /proc/self/status"
        def ignore_child():
            signal.signal(signal.SIGCHLD, signal.SIG_IGN)
        plain = subprocess.run(["sh", "-c", script], capture_output=True, preexec_fn=ignore_child)
        self.shell("true")
        traced = run("-q", "-o", self.out, "sh", "-c", script, preexec_fn=ignore_child)
        self.assertEqual(traced.stdout, plain.stdout)

    # Threads

    def test_threads(self):
        trace = self.python("import threading, time\n"
                            "ts = [threading.Thread(target=time.sleep, args=(0.05,)) for _ in range(5)]\n"
                            "[t.start() for t in ts]")
        self.assertEqual(len(trace["procs"]), 1)
        self.assertEqual(len(trace["procs"][0]["threads"]), 5)
        self.assertTrue(all(t["end"] for t in trace["procs"][0]["threads"]))

    def test_fork_from_a_thread(self):
        trace = self.python("import threading, subprocess\n"
                            "t = threading.Thread(target=subprocess.run, args=(['sleep', '0.01'],))\n"
                            "t.start(); t.join()")
        self.assertEqual(self.find(trace, "sleep")["parent"], 0)

    def test_exec_from_a_thread(self):
        trace = self.python("import threading, os, time\n"
                            "threading.Thread(target=os.execvp, args=('sh', ['sh', '-c', 'exit 4'])).start()\n"
                            "time.sleep(5)")
        self.assertEqual(self.result.returncode, 4)
        self.assertEqual(len(trace["procs"]), 1)
        self.assertEqual(len(trace["procs"][0]["execs"]), 2)
        self.assertIsNotNone(trace["procs"][0]["threads"][0]["end"])

    # Background processes that outlive the command

    def test_waits_for_background_processes(self):
        trace = self.shell("sleep 0.4 & exit 2")
        self.assertEqual(self.result.returncode, 2)
        self.assertEqual(self.find(trace, "sleep")["exit"], 0)
        self.assertGreater(trace["duration"], 0.4e9)

    def check_left_running(self, trace):
        sleep = self.find(trace, "sleep")
        self.assertIsNone(sleep["end"])
        self.assertTrue(is_running(sleep["pid"]))
        os.kill(sleep["pid"], signal.SIGTERM)

    def test_detach(self):
        trace = self.shell("sleep 20 >/dev/null 2>&1 & read -t 0.2 <> <(:); true",
                           options=["--detach"], timeout=10)
        self.check_left_running(trace)

    def test_interrupt_after_exit_stops_recording(self):
        p = subprocess.Popen([PROCTAPE, "-q", "-o", self.out, "bash", "-c", "sleep 20 & exit 0"])
        time.sleep(0.5)
        p.send_signal(signal.SIGINT)
        self.assertEqual(p.wait(10), 0)
        self.check_left_running(self.load())

    # Through a real terminal

    def in_terminal(self, *command):
        pid, fd = pty.fork()
        if pid == 0:
            os.execv(PROCTAPE, [PROCTAPE, "-q", "-o", self.out, *command])
        self.addCleanup(os.close, fd)
        time.sleep(0.6)
        return pid, fd

    def test_ctrl_c_arrives_once(self):
        script = ("import signal, time\nn = []\n"
                  "signal.signal(signal.SIGINT, lambda *a: n.append(1))\n"
                  "end = time.time() + 1.2\n"
                  "while time.time() < end: time.sleep(0.05)\n"
                  "raise SystemExit(10 + len(n))")
        pid, fd = self.in_terminal(sys.executable, "-c", script)
        os.write(fd, b"\x03")
        self.assertEqual(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), 11)
        self.assertEqual(self.load()["procs"][0]["signals"][0]["sig"], "SIGINT")

    def test_ctrl_z_and_continue(self):
        # The terminal only stops groups that are not orphaned, so the group
        # needs a parent in the same session: a small stand-in for a shell.
        pid, fd = pty.fork()
        if pid == 0:
            child = os.fork()
            if child == 0:
                os.setpgid(0, 0)
                signal.signal(signal.SIGTTOU, signal.SIG_IGN)
                os.tcsetpgrp(0, os.getpgrp())
                signal.signal(signal.SIGTTOU, signal.SIG_DFL)
                os.execv(PROCTAPE, [PROCTAPE, "-q", "-o", self.out, "sleep", "1"])
            _, status = os.waitpid(child, os.WUNTRACED)
            if not os.WIFSTOPPED(status):
                os._exit(99)
            time.sleep(0.3)
            os.killpg(child, signal.SIGCONT)
            _, status = os.waitpid(child, 0)
            os._exit(os.waitstatus_to_exitcode(status))
        self.addCleanup(os.close, fd)
        time.sleep(0.6)
        os.write(fd, b"\x1a")
        self.assertEqual(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), 0)
        self.assertEqual(self.load()["procs"][0]["exit"], 0)


if __name__ == "__main__":
    unittest.main()
