import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const minimumNodeMajor = 24;
if (Number(process.versions.node.split(".")[0]) < minimumNodeMajor) {
  console.error(`SyncPlay host tools require Node.js ${minimumNodeMajor} or later.`);
  process.exit(1);
}
const syncPlayRoot = fileURLToPath(new URL("../", import.meta.url));
const result = spawnSync(process.execPath, ["--test", "tests/*.test.mjs"], {
  cwd: syncPlayRoot,
  stdio: "inherit",
});
if (result.error) console.error(result.error.message);
process.exitCode = result.status ?? 1;
