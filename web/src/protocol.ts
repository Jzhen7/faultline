export type Role = "leader" | "candidate" | "follower" | "down";

export interface NodeState {
  role: Role;
  term: number;
  leader: number | null;
}

export interface MessageState {
  from: number;
  to: number;
  kind: "heartbeat" | "vote";
  sent: number;
  arrives: number;
}

export interface ClusterState {
  /** Simulated microseconds since the start. */
  now: number;
  nodes: NodeState[];
  messages: MessageState[];
  violation: boolean;
}

export type Command =
  | { type: "start"; seed: number; nodes: number }
  | { type: "advance"; microseconds: number }
  | { type: "power"; node: number; on: boolean };

export type Reply = { type: "state"; state: ClusterState } | { type: "error"; message: string };
