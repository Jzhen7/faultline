import load from "./generated/faultline.mjs";
import type { Command, Reply } from "./protocol";

const post = (reply: Reply) => self.postMessage(reply);
const simulator = load();

self.onmessage = async ({ data }: MessageEvent<Command>) => {
  try {
    const wasm = await simulator;
    if (data.type === "start") {
      wasm.ccall("fl_start", null, ["number", "number"], [data.seed, data.nodes]);
    } else if (data.type === "advance") {
      wasm.ccall("fl_advance", null, ["number"], [data.microseconds]);
    } else {
      wasm.ccall("fl_set_running", "number", ["number", "number"], [data.node, data.on ? 1 : 0]);
      // The fault lands one microsecond from now. Step past it, so it shows even while paused.
      wasm.ccall("fl_advance", null, ["number"], [1]);
    }
    post({ type: "state", state: JSON.parse(wasm.ccall("fl_state", "string", [], [])) });
  } catch (error) {
    post({ type: "error", message: String(error) });
  }
};
