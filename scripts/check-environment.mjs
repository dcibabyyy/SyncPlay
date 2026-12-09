import { spawnSync } from "node:child_process";

const minimumNodeMajor = 24;
const nodeOK = Number(process.versions.node.split(".")[0]) >= minimumNodeMajor;
console.log(`Node.js ${process.versions.node} (${nodeOK ? "ok" : `requires ${minimumNodeMajor}+`})`);

const git = spawnSync("git", ["--version"], { encoding: "utf8" });
console.log(git.status === 0 ? git.stdout.trim() : "Git unavailable");
const tools = ["ffmpeg", "ffprobe", "qmlscene", "arm-fmods-nto-qnx6.5.0eabi-gcc", "readelf"];
for (const tool of tools) {
  const lookup = process.platform === "win32"
    ? spawnSync("where.exe", [tool], { stdio: "ignore" })
    : spawnSync("which", [tool], { stdio: "ignore" });
  console.log(`${tool} ${lookup.status === 0 ? "found" : "unavailable"} (optional for the host tests)`);
}
if (!nodeOK || git.status !== 0) process.exitCode = 1;
