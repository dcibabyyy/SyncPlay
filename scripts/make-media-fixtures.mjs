import { spawnSync } from "node:child_process";
import { mkdirSync } from "node:fs";
import { fileURLToPath } from "node:url";

const ffmpeg = process.argv[2] || "ffmpeg";
const fixtures = fileURLToPath(new URL("../fixtures/", import.meta.url));
mkdirSync(fixtures, { recursive: true });

function encode(args) {
  const result = spawnSync(ffmpeg, ["-hide_banner", "-loglevel", "error", "-nostdin", "-y", ...args], {
    cwd: fixtures,
    stdio: "inherit",
  });
  if (result.error) throw result.error;
  if (result.status !== 0) throw new Error(`FFmpeg failed with status ${result.status}`);
}

encode([
  "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=30",
  "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000",
  "-t", "3", "-af", "volume=0.25", "-map_metadata", "-1",
  "-c:v", "libx264", "-threads:v", "1", "-profile:v", "baseline",
  "-level:v", "3.1", "-pix_fmt", "yuv420p", "-c:a", "aac",
  "-fflags", "+bitexact", "-movflags", "+faststart", "test-pattern.mp4",
]);
encode([
  "-i", "test-pattern.mp4", "-map", "0:v:0", "-an", "-map_metadata", "-1",
  "-c:v", "copy", "-fflags", "+bitexact", "-movflags", "+faststart", "test-video.mp4",
]);
encode([
  "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000",
  "-t", "1", "-af", "volume=0.25", "-map_metadata", "-1",
  "-c:a", "pcm_s16le", "-fflags", "+bitexact", "test-tone.wav",
]);
