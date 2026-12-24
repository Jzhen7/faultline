import type { NodeState } from "./protocol";

export const machine = (id: number) => `Machine ${id + 1}`;

export function currentLeader(nodes: NodeState[]): number | null {
  let best: number | null = null;
  nodes.forEach((node, id) => {
    if (node.role === "leader" && (best === null || node.term > nodes[best].term)) best = id;
  });
  return best;
}

/** One plain-English line about what is happening. */
export function explain(nodes: NodeState[]): string {
  const on = nodes.filter((n) => n.role !== "down").length;
  const needed = Math.floor(nodes.length / 2) + 1;
  if (on < needed) {
    const count = on === 0 ? "Every machine is off" : `Only ${on} of ${nodes.length} machines are on`;
    return `${count}. A leader needs ${needed} votes, so nobody can be chosen. Refusing is the safe thing to do.`;
  }
  const leader = currentLeader(nodes);
  if (leader !== null) {
    return `${machine(leader)} is in charge. The others keep checking that it is still there.`;
  }
  const asking = nodes.findIndex((n) => n.role === "candidate");
  if (asking >= 0) {
    return `${machine(asking)} stopped hearing from a leader, so it is asking the others for votes.`;
  }
  return "Nobody is in charge. Each machine is waiting a moment in case a leader speaks up.";
}
