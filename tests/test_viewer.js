// Checks the HTML report in a real browser.
// Usage: node tests/test_viewer.js ./proctape   (needs the playwright package)
"use strict";

const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { chromium } = require("playwright");

const proctape = path.resolve(process.argv[2] || "./proctape");
const dir = fs.mkdtempSync(path.join(os.tmpdir(), "proctape-"));
const ms = 1e6;

function record(name, ...command) {
  const file = path.join(dir, name + ".html");
  execFileSync(proctape, ["-q", "-o", file, "--", ...command]);
  return file;
}

/* A page showing a hand-written trace: [parent, start, end, argv, extra]. */
const template = fs.readFileSync(path.join(__dirname, "../web/viewer.html"), "utf8");
function synthetic(name, list) {
  const procs = list.map(([parent, start, end, argv, extra], i) => ({
    pid: 100 + i, parent, birth: "fork", start: start * ms, end: end * ms, exit: 0, killed_by: null,
    core: false, cpu: ms, rss_kb: 2048, signals: [], signals_dropped: 0, pauses: [], threads: [],
    execs: argv ? [{ t: start * ms, argv, exe: "/bin/" + argv[0], cwd: "/", truncated: false }] : [], ...extra,
  }));
  const trace = { format: 1, command: list[0][3], cwd: "/", started_at_ms: 0, duration: list[0][2] * ms, procs };
  const file = path.join(dir, name + ".html");
  fs.writeFileSync(file, template.replace("__PROCTAPE_TRACE__", () => JSON.stringify(trace)));
  return file;
}

const tests = {
  async "shows the process tree"(open) {
    const page = await open(record("tree", "bash", "-c", "sleep 0.05 & (exit 3) & wait; true"));
    assert.equal(await page.locator(".row").count(), 3);
    assert.match(await page.locator(".row").first().innerText(), /^▼\s*bash -c/);
    assert.equal(await page.locator(".row .after", { hasText: "exit 3" }).count(), 1);
    assert.equal(await page.locator(".row", { hasText: "(fork)" }).count(), 1);
  },

  async "treats command lines as text"(open) {
    const evil = "</script><img src=x onerror=window.hacked=1>";
    const page = await open(record("evil", "true", evil));
    await page.locator(".row .label").click();
    assert.ok((await page.locator("#side pre").innerText()).includes(evil));
    assert.equal(await page.locator("img").count(), 0);
    assert.equal(await page.evaluate(() => window.hacked), undefined);
  },

  async "finds the critical path"(open) {
    const page = await open(synthetic("critical", [
      [null, 0, 100, ["make"]],
      [0, 5, 40, ["short"]],
      [0, 5, 60, ["long"]],
      [2, 10, 50, ["inner"]],
      [0, 62, 95, ["link"]],
    ]));
    const steps = await page.evaluate(() => critical.map(s => [s.proc.program, s.from / 1e6, s.to / 1e6]));
    assert.deepEqual(steps, [
      ["make", 0, 5], ["long", 5, 10], ["inner", 10, 50], ["long", 50, 60],
      ["make", 60, 62], ["link", 62, 95], ["make", 95, 100],
    ]);
    await page.click("#critical");
    await page.waitForFunction(() => document.querySelectorAll(".bar.crit").length === 7);
  },

  async "critical path of a real run has no gaps"(open) {
    const page = await open(record("gaps", "bash", "-c", "for i in 1 2 3; do (sleep 0.02; true) & done; wait; ls | cat | wc"));
    const { path: steps, root } = await page.evaluate(() => ({
      path: critical.map(s => [s.from, s.to]), root: [procs[0].start, procs[0].stop],
    }));
    assert.equal(steps[0][0], root[0]);
    assert.equal(steps[steps.length - 1][1], root[1]);
    for (let i = 1; i < steps.length; i++) assert.equal(steps[i][0], steps[i - 1][1]);
  },

  async "filters, folds and keeps ancestors"(open) {
    const page = await open(synthetic("filter", [
      [null, 0, 100, ["make"]], [0, 1, 50, ["cc", "a.c"]], [1, 2, 40, ["as"]],
      [0, 1, 50, ["cc", "b.c"], { exit: 1 }],
    ]));
    const names = () => page.locator(".row .text").allInnerTexts();
    await page.fill("#search", "AS");
    await page.waitForFunction(() => document.querySelectorAll(".row").length === 3);
    assert.deepEqual(await names(), ["make", "cc a.c", "as"]);
    await page.fill("#search", "");
    await page.click("#failed");
    await page.waitForFunction(() => document.querySelectorAll(".row").length === 2);
    assert.deepEqual(await names(), ["make", "cc b.c"]);
    await page.click("#failed");
    await page.click("#collapse");
    await page.waitForFunction(() => document.querySelectorAll(".row").length === 3);
    assert.deepEqual(await names(), ["make", "cc a.c", "cc b.c"]);
  },

  async "zooms with the mouse and the keyboard"(open) {
    const page = await open(synthetic("zoom", [[null, 0, 100, ["make"]], [0, 40, 60, ["cc"]]]));
    const span = () => page.evaluate(() => [view.from / 1e6, view.to / 1e6]);
    const box = await page.locator("#axis").boundingBox();
    const y = box.y + box.height + 60;
    await page.mouse.move(box.x + box.width * .25, y);
    await page.mouse.down();
    await page.mouse.move(box.x + box.width * .75, y, { steps: 4 });
    await page.mouse.up();
    const [from, to] = await span();
    assert.ok(Math.abs(from - 25) < 1 && Math.abs(to - 75) < 1, `${from}..${to}`);
    await page.keyboard.press("0");
    assert.deepEqual(await span(), [0, 100]);
    await page.keyboard.press("ArrowDown");
    await page.keyboard.press("ArrowDown");
    assert.match(await page.locator("#side h2").innerText(), /cc/);
  },

  async "table lists and sorts every process"(open) {
    const page = await open(synthetic("table", [
      [null, 0, 100, ["make"]], [0, 1, 11, ["cc"]], [0, 2, 52, ["ld"], { exit: null, killed_by: "SIGSEGV" }],
    ]));
    await page.click("#as-table");
    await page.click("th >> text=Lasted");
    assert.deepEqual(await page.locator("tbody td.cmd").allInnerTexts(), ["make", "ld", "cc"]);
    assert.equal(await page.locator("td", { hasText: "killed by SIGSEGV" }).count(), 1);
  },

  async "stays usable with 20,000 processes"(open) {
    const list = [[null, 0, 20001, ["make"]]];
    for (let i = 1; i < 20000; i++) list.push([i % 10 ? i - i % 10 : 0, i, i + 1, ["cc", "file" + i]]);
    const page = await open(synthetic("big", list));
    assert.ok(await page.locator(".row").count() < 100);
    const time = await page.evaluate(() => { const t = performance.now(); renderRows(); return performance.now() - t; });
    assert.ok(time < 500, `a redraw took ${time} ms`);
  },
};

(async () => {
  const browser = await chromium.launch();
  let failures = 0;
  for (const [name, test] of Object.entries(tests)) {
    const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
    const errors = [];
    page.on("pageerror", e => errors.push(e));
    page.setDefaultTimeout(5000);
    try {
      await test(async file => {
        await page.goto("file://" + file);
        await page.waitForSelector(".row");
        return page;
      });
      assert.deepEqual(errors, []);
      console.log("ok   " + name);
    } catch (e) {
      failures++;
      console.log("FAIL " + name + "\n" + e.message);
    }
    await page.close();
  }
  await browser.close();
  fs.rmSync(dir, { recursive: true });
  process.exit(failures ? 1 : 0);
})();
