import { mapTouch, MockSession } from "../../core/mock-session.mjs";

const session = new MockSession();
const fixture = Uint8Array.of(16, 32, 64, 128);
for (const event of ["discover", "found", "paired", "approved"]) {
  console.log(JSON.stringify(session.dispatch(event)));
}
session.transfer("video", fixture);
session.transfer("audio", fixture);
session.transfer("microphone", fixture);
console.log(JSON.stringify(session.transfer("touch", mapTouch(400, 240, 800, 480, 640, 360))));
for (const event of ["lost", "reconnect", "found", "paired", "approved", "stop"]) {
  console.log(JSON.stringify(session.dispatch(event)));
}
