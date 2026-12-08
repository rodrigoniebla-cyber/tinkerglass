// core.display's fix for a pointer DJI's flight tutorial does not initialise (tutorial.h).
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { hostC } from "../../../../host/testing.ts";
import { fileURLToPath } from "node:url";

const { after, before, test } = hostC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = mkdtempSync(join(tmpdir(), "tutorial-"));
const BIN = join(TMP, "tutorial");
before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-o", BIN, resolve(HERE, "tutorial_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

test("clears the one pointer, and only in the code it knows", () => {
  assert.equal(execFileSync(BIN).toString().trim(), "OK");
});
