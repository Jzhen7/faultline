import { useCallback, useEffect, useRef, useState } from "react";
import { currentLeader, explain, machine } from "./explain";
import type { ClusterState, Command, NodeState, Reply } from "./protocol";
import { draw, layout } from "./scope";

const NODES = 5;
const SPEEDS = [
  { label: "1/50", value: 0.02 },
  { label: "1/20", value: 0.05 },
  { label: "1/5", value: 0.2 },
  { label: "Real time", value: 1 },
];

const newSeed = () => crypto.getRandomValues(new Uint32Array(1))[0];

const ROLE_TEXT = {
  leader: "Leader",
  candidate: "Asking for votes",
  follower: "Following",
  down: "Off",
} as const;

export function App() {
  const canvas = useRef<HTMLCanvasElement>(null);
  const worker = useRef<Worker | null>(null);
  const latest = useRef<ClusterState | null>(null);
  const [nodes, setNodes] = useState<NodeState[] | null>(null);
  const [violation, setViolation] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [playing, setPlaying] = useState(true);
  const [speed, setSpeed] = useState(0.05);
  const run = useRef({ playing, speed });
  run.current = { playing, speed };

  const send = useCallback((command: Command) => worker.current?.postMessage(command), []);

  useEffect(() => {
    const w = new Worker(new URL("./worker.ts", import.meta.url), { type: "module" });
    worker.current = w;
    const calm = matchMedia("(prefers-reduced-motion: reduce)");
    let waiting = true; // One request at a time, so a slow machine never builds up a queue.
    let before = performance.now();
    let frame = 0;

    w.onmessage = ({ data }: MessageEvent<Reply>) => {
      waiting = false;
      if (data.type === "error") {
        setError(data.message);
        return;
      }
      latest.current = data.state;
      setViolation(data.state.violation);
      // React only re-renders when a machine changes, not on every frame.
      setNodes((old) =>
        JSON.stringify(old) === JSON.stringify(data.state.nodes) ? old : data.state.nodes,
      );
    };
    w.onerror = (event) => setError(event.message || "The simulator could not start.");
    send({ type: "start", seed: newSeed(), nodes: NODES });

    const tick = (time: number) => {
      frame = requestAnimationFrame(tick);
      const state = latest.current;
      const c = canvas.current;
      const ctx = c?.getContext("2d");
      if (state && c && ctx) {
        const scale = Math.min(devicePixelRatio, 2);
        const { clientWidth: width, clientHeight: height } = c;
        if (c.width !== Math.round(width * scale) || c.height !== Math.round(height * scale)) {
          c.width = Math.round(width * scale);
          c.height = Math.round(height * scale);
        }
        ctx.setTransform(scale, 0, 0, scale, 0, 0);
        draw(ctx, width, height, state, !calm.matches);
      }
      if (waiting) return;
      const elapsed = Math.min(time - before, 100);
      before = time;
      if (run.current.playing && elapsed > 0) {
        waiting = true;
        const microseconds = Math.round(elapsed * 1000 * run.current.speed);
        send({ type: "advance", microseconds });
      }
    };
    frame = requestAnimationFrame(tick);
    return () => {
      cancelAnimationFrame(frame);
      w.terminate();
    };
  }, [send]);

  const toggle = (id: number) => {
    const node = latest.current?.nodes[id];
    if (node) send({ type: "power", node: id, on: node.role === "down" });
  };

  const onScopeClick = (event: React.MouseEvent<HTMLCanvasElement>) => {
    const box = event.currentTarget.getBoundingClientRect();
    const { nodes: points, radius } = layout(NODES, box.width, box.height);
    const hit = points.findIndex(
      (p) =>
        Math.hypot(event.clientX - box.left - p.x, event.clientY - box.top - p.y) < radius * 1.3,
    );
    if (hit >= 0) toggle(hit);
  };

  const leader = nodes && currentLeader(nodes);
  const status = error
    ? `The simulator could not run in this browser. ${error}`
    : nodes
      ? explain(nodes)
      : "Starting the simulator.";

  return (
    <main>
      <header>
        <h1>Faultline</h1>
        <p>
          These five machines must always agree on one leader. Switch off the leader and see how long
          they take to replace it.
        </p>
      </header>

      <section className="scope" aria-label="Cluster">
        <canvas
          ref={canvas}
          onClick={onScopeClick}
          role="img"
          aria-label="Five machines in a ring. The switches below show and control the same machines."
        />
        <p className="status" role="status">
          {status}
        </p>
        {violation && (
          <p className="alarm" role="alert">
            Two machines led at the same time. That should never happen, and it is a bug.
          </p>
        )}
      </section>

      <section className="console" aria-label="Controls">
        <ul>
          {(nodes ?? []).map((node, id) => (
            <li key={id} data-role={node.role}>
              <span className="lamp" aria-hidden="true" />
              <span className="name">{machine(id)}</span>
              <span className="role">{ROLE_TEXT[node.role]}</span>
              <button
                type="button"
                onClick={() => toggle(id)}
                aria-label={`${node.role === "down" ? "Restart" : "Kill"} ${machine(id)}`}
              >
                {node.role === "down" ? "Restart" : "Kill"}
              </button>
            </li>
          ))}
        </ul>

        <div className="actions">
          <button
            type="button"
            className="big"
            disabled={leader === null}
            onClick={() => leader !== null && toggle(leader)}
          >
            Kill the leader
          </button>
          <button type="button" onClick={() => setPlaying(!playing)}>
            {playing ? "Pause" : "Play"}
          </button>
          <button
            type="button"
            onClick={() => send({ type: "start", seed: newSeed(), nodes: NODES })}
          >
            Start over
          </button>
        </div>

        <fieldset>
          <legend>Speed</legend>
          {SPEEDS.map((option) => (
            <label key={option.value}>
              <input
                type="radio"
                name="speed"
                checked={speed === option.value}
                onChange={() => setSpeed(option.value)}
              />
              <span>{option.label}</span>
            </label>
          ))}
        </fieldset>

        <dl className="key">
          <dt className="dot" aria-hidden="true" />
          <dd>“I am still here”</dd>
          <dt className="diamond" aria-hidden="true" />
          <dd>Votes</dd>
        </dl>
      </section>

      <footer>
        <p>
          This is a simulation running in your browser. So far this page only shows how
          leaders are chosen; the database itself runs in the simulator and comes here next. <a href="https://github.com/Jzhen7/faultline">Source code</a>
        </p>
      </footer>
    </main>
  );
}
