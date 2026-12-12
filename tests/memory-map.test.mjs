// Optional offline viewer checks. Run after "make all" with Node's built-in test runner.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { runInNewContext } from "node:vm";

const html = readFileSync(new URL("../docs/assets/memory-map.html", import.meta.url), "utf8");
const logic = html.match(/<script id="layout">([\s\S]+?)<\/script>/)[1];
const { readMap, describe, boundary } = runInNewContext(logic + "\n({ readMap, describe, boundary })");
const samples = JSON.parse(html.match(/<script id="samples"[^>]*>([\s\S]+?)<\/script>/)[1]);

for (const args of [
  ["guests/kernel/kernel.elf"],
  ["--real", "--ram-mib", "1", "build/hello16.bin"],
  ["--long", "--ram-mib", "9", "build/hello64.bin"],
]) {
  test("compare CLI sizing with viewer for " + args.at(-1), () => {
    const inspect = mode => execFileSync("build/nutvisor", [mode, ...args], {encoding:"utf8"});
    const layout = readMap(JSON.parse(inspect("--check-json")));
    const text = inspect("--check-map");
    assert.ok(text.includes("minimum_ram_mib=" + Math.ceil(layout.end / 1048576) +
      " trailing_bytes=" + (layout.ram - layout.end) + "\n"));
  });
}

test("built-in examples, stack page, exclusive ends and byte sources", () => {
  const layouts = samples.map(readMap);
  assert.deepEqual(layouts.map(m => Math.ceil(m.end / 1048576)), [9, 1, 9, 9]);
  const [kernel, real, , shell] = layouts;
  assert.equal(describe(kernel, 0x7fffff)[0], "Bootstrap stack");
  assert.equal(describe(kernel, 0x800000)[0], "Stack boundary");
  assert.equal(describe(kernel, 0x801000)[0], "Gap in the load map");
  assert.equal(describe(real, real.ram)[0], "Outside guest RAM");
  const load = shell.ranges.find(r => r.kind === "load");
  const split = boundary(load);
  assert.equal(split, load.guest_start + load.file_end - load.file_start);
  assert.equal(boundary(undefined), null);
  assert.equal(boundary(shell.ranges.find(r => r.kind === "reserved")), null);
  assert.equal(boundary(real.ranges[0]), null);
  assert.equal(boundary({...load, file_end: load.file_start}), null);
  assert.ok(describe(shell, split - 1)[1].startsWith("File offset 0x" + (load.file_end - 1).toString(16)));
  assert.match(describe(shell, split)[1], /^Zero-filled/);
  assert.equal(describe(shell, load.guest_end)[0], "Gap in the load map");
});

// Opt in because the sibling checkout and the compiler both affect the ELF.
if (process.env.NUTSHELL_KERNEL) {
  test("Nutshell snapshot matches the supplied test kernel", () => {
    const json = execFileSync("build/nutvisor", [
      "--check-json", "--elf", process.env.NUTSHELL_KERNEL,
    ], {encoding:"utf8"});
    assert.deepEqual(samples[3], JSON.parse(json));
  });
}

test("reject incomplete, overlapping or inconsistent layouts", () => {
  const sample = samples[0];
  for (const changes of [
    { schema_version: 2 }, { reserved: [] }, { entry: -1 },
    { guest_ram_bytes: 8 * 1048576 }, { segments: [] },
    { segments: [...sample.segments, ...sample.segments] },
    { segments: [{...sample.segments[0], zero_bytes: 1}] },
  ]) assert.throws(() => readMap({...sample, ...changes}));
});
