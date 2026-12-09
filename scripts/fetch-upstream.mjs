import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("../", import.meta.url));
const repositories = JSON.parse(readFileSync(new URL("upstream-lock.json", import.meta.url), "utf8"));
const [cachePath, target] = process.argv.slice(2);
const cache = cachePath ? resolve(cachePath) : join(root, "upstream");
const selected = target ? repositories.filter(entry => entry.name === target) : repositories;
if (!selected.length) throw new Error(`Unknown repository: ${target}`);

function git(cwd, args, { capture = false, allowMissing = false } = {}) {
  const result = spawnSync("git", ["-c", "credential.helper=", ...args], {
    cwd,
    encoding: "utf8",
    stdio: capture ? ["ignore", "pipe", "pipe"] : "inherit",
    env: { ...process.env, GIT_TERMINAL_PROMPT: "0" },
  });
  if (result.error) throw result.error;
  if (result.status !== 0) {
    if (allowMissing) return "";
    throw new Error(`git ${args[0]} failed in ${cwd}`);
  }
  return result.stdout?.trim() ?? "";
}

let failed = false;
for (const { name, repo, ref } of selected) {
  const url = `https://github.com/${repo}.git`;
  try {
    const directory = join(cache, name);
    if (!existsSync(directory)) {
      mkdirSync(cache, { recursive: true });
      mkdirSync(directory);
      git(directory, ["init", "--quiet", "--template="]);
      git(directory, ["remote", "add", "origin", url]);
    }
    if (!existsSync(join(directory, ".git"))) throw new Error("Existing directory is not an audit checkout");
    const remote = git(directory, ["config", "--get", "remote.origin.url"], { capture: true });
    if (remote !== url) throw new Error("Existing origin differs from the audit source");
    const current = git(directory, ["rev-parse", "--verify", "HEAD"], {
      capture: true, allowMissing: true,
    });
    if (current && current !== ref) throw new Error(`Existing revision ${current} differs from the pin`);
    if (!current) {
      git(directory, ["fetch", "--depth=1", "--no-tags", "origin", ref]);
      git(directory, ["checkout", "--quiet", "--detach", ref]);
    }
    console.log(`${name} ${ref}`);
  } catch (error) {
    console.error(`${name}: ${error.message}`);
    failed = true;
  }
}
process.exitCode = failed ? 1 : 0;
