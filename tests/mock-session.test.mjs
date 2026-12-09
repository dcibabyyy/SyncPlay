import assert from "node:assert/strict";
import { test } from "node:test";
import { mapTouch, MockSession } from "../core/mock-session.mjs";

const fixture = Uint8Array.of(12, 34, 56);

function connect(session, firstEvent = "discover") {
  for (const event of [firstEvent, "found", "paired", "approved"]) session.dispatch(event);
}

test("discovers, pairs and transfers synthetic video, audio, microphone and touch", () => {
  const session = new MockSession();
  assert.equal(session.dispatch("discover").state, "discovering");
  assert.equal(session.dispatch("found").state, "pairing");
  assert.equal(session.dispatch("paired").state, "authenticating");
  assert.throws(() => session.transfer("video", fixture), /inactive/);
  assert.equal(session.dispatch("approved").state, "streaming");
  for (const channel of ["video", "audio", "microphone"]) session.transfer(channel, fixture);
  assert.deepEqual(session.transfer("touch", [0.1, 0.9]), {
    mode: "synthetic", state: "streaming", video: 1, audio: 1, touch: 1, microphone: 1,
  });
});

test("rejects simultaneous attempts, invalid media, and inherited names", () => {
  const session = new MockSession();
  session.dispatch("discover");
  assert.throws(() => session.dispatch("discover"), /Invalid transition/);
  assert.throws(() => session.dispatch("constructor"), /Invalid transition/);
  session.dispatch("stop");
  connect(session);
  assert.throws(() => session.transfer("video", new Uint8Array()), /nonempty/);
  assert.throws(() => session.transfer("audio", "sample"), /nonempty/);
  assert.throws(() => session.transfer("touch", [NaN, 0]), /normalized/);
  assert.throws(() => session.transfer("__proto__", fixture), /Unknown/);
  assert.equal(session.snapshot.video, 0);
});

test("rejection and link loss close the transfer gate until a fresh attempt", () => {
  const session = new MockSession();
  for (const event of ["discover", "found", "paired", "rejected"]) session.dispatch(event);
  assert.throws(() => session.transfer("audio", fixture), /inactive/);
  connect(session, "reconnect");
  session.transfer("audio", fixture);
  session.dispatch("lost");
  assert.throws(() => session.transfer("audio", fixture), /inactive/);
  connect(session, "reconnect");
  assert.equal(session.snapshot.audio, 0);
  assert.equal(session.dispatch("stop").state, "idle");
  assert.throws(() => session.transfer("microphone", fixture), /inactive/);
});

test("cancels cleanly during each setup stage", () => {
  for (const setup of [["discover"], ["discover", "found"], ["discover", "found", "paired"]]) {
    const session = new MockSession();
    for (const event of setup) session.dispatch(event);
    assert.equal(session.dispatch("stop").state, "idle");
    connect(session);
    assert.equal(session.snapshot.state, "streaming");
  }
});

test("maps aspect-fit touch and rejects unused margins and invalid geometry", () => {
  assert.deepEqual(mapTouch(400, 240, 800, 480, 640, 360), [0.5, 0.5]);
  assert.deepEqual(mapTouch(0, 15, 800, 480, 640, 360), [0, 0]);
  assert.deepEqual(mapTouch(800, 465, 800, 480, 640, 360), [1, 1]);
  assert.equal(mapTouch(400, 5, 800, 480, 640, 360), null);
  assert.equal(mapTouch(5, 240, 800, 480, 480, 480), null);
  assert.throws(() => mapTouch(0, 1, 800, 0, 640, 360), /Invalid/);
});
