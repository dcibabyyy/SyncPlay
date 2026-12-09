const transitions = Object.freeze({
  idle: { discover: "discovering" },
  discovering: { found: "pairing", lost: "disconnected", stop: "idle" },
  pairing: { paired: "authenticating", lost: "disconnected", stop: "idle" },
  authenticating: { approved: "streaming", rejected: "disconnected", lost: "disconnected", stop: "idle" },
  streaming: { lost: "disconnected", stop: "idle" },
  disconnected: { reconnect: "discovering", stop: "idle" },
});

export class MockSession {
  #state = "idle";
  #counts = { video: 0, audio: 0, touch: 0, microphone: 0 };

  get snapshot() {
    return { mode: "synthetic", state: this.#state, ...this.#counts };
  }

  dispatch(event) {
    if (typeof event !== "string" || !Object.hasOwn(transitions[this.#state], event)) {
      throw new Error(`Invalid transition from ${this.#state}`);
    }
    this.#state = transitions[this.#state][event];
    if (this.#state === "idle" || this.#state === "discovering") {
      this.#counts = { video: 0, audio: 0, touch: 0, microphone: 0 };
    }
    return this.snapshot;
  }

  transfer(channel, payload) {
    if (this.#state !== "streaming") throw new Error("Session is inactive");
    if (!Object.hasOwn(this.#counts, channel)) throw new Error("Unknown mock channel");
    if (channel === "touch") {
      if (!Array.isArray(payload) || payload.length !== 2 ||
          !payload.every(value => Number.isFinite(value) && value >= 0 && value <= 1)) {
        throw new TypeError("Touch coordinates must be normalized");
      }
    } else if (!(payload instanceof Uint8Array) || payload.length === 0) {
      throw new TypeError("Expected nonempty synthetic media");
    }
    this.#counts[channel]++;
    return this.snapshot;
  }
}

export function mapTouch(x, y, width, height, imageWidth, imageHeight) {
  if (![x, y].every(Number.isFinite) ||
      ![width, height, imageWidth, imageHeight].every(value => Number.isFinite(value) && value > 0)) {
    throw new RangeError("Invalid view or image geometry");
  }
  const scale = Math.min(width / imageWidth, height / imageHeight);
  const renderedWidth = imageWidth * scale;
  const renderedHeight = imageHeight * scale;
  const imageX = (x - (width - renderedWidth) / 2) / renderedWidth;
  const imageY = (y - (height - renderedHeight) / 2) / renderedHeight;
  if (imageX < 0 || imageX > 1 || imageY < 0 || imageY > 1) return null;
  return [imageX, imageY];
}
