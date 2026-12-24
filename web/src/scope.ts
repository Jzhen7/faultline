import type { ClusterState } from "./protocol";

const INK = "#12211f";
const LINE = "#35504a";
const CREAM = "#efe8d2";
const DIM = "#9db3a9";
const AMBER = "#ffb52e";
const FONT = '"Barlow Condensed", sans-serif';

export interface Point {
  x: number;
  y: number;
}

export function layout(count: number, width: number, height: number) {
  const radius = Math.min(width, height) * 0.105;
  const ring = Math.min(width, height) / 2 - radius * 2.1;
  const nodes: Point[] = Array.from({ length: count }, (_, i) => {
    const angle = -Math.PI / 2 + (i * 2 * Math.PI) / count;
    return {
      x: width / 2 + ring * Math.cos(angle),
      y: height / 2 + ring * Math.sin(angle),
    };
  });
  return { nodes, radius };
}

/** Draws the cluster. Every state differs in shape and label, never in colour alone. */
export function draw(
  ctx: CanvasRenderingContext2D,
  width: number,
  height: number,
  state: ClusterState,
  showMessages: boolean,
) {
  const { nodes, radius } = layout(state.nodes.length, width, height);
  ctx.fillStyle = INK;
  ctx.fillRect(0, 0, width, height);

  ctx.lineWidth = 1.5;
  for (let a = 0; a < nodes.length; a++) {
    for (let b = a + 1; b < nodes.length; b++) {
      const cut = state.nodes[a].role === "down" || state.nodes[b].role === "down";
      ctx.strokeStyle = LINE;
      ctx.globalAlpha = cut ? 0.45 : 1;
      ctx.setLineDash(cut ? [2, 9] : []);
      ctx.beginPath();
      ctx.moveTo(nodes[a].x, nodes[a].y);
      ctx.lineTo(nodes[b].x, nodes[b].y);
      ctx.stroke();
    }
  }
  ctx.globalAlpha = 1;
  ctx.setLineDash([]);

  if (showMessages) {
    for (const m of state.messages) {
      const t = (state.now - m.sent) / Math.max(1, m.arrives - m.sent);
      const x = nodes[m.from].x + (nodes[m.to].x - nodes[m.from].x) * t;
      const y = nodes[m.from].y + (nodes[m.to].y - nodes[m.from].y) * t;
      const size = radius * 0.13;
      ctx.fillStyle = m.kind === "vote" ? AMBER : CREAM;
      ctx.beginPath();
      if (m.kind === "vote") {
        ctx.moveTo(x, y - size * 2);
        ctx.lineTo(x + size * 2, y);
        ctx.lineTo(x, y + size * 2);
        ctx.lineTo(x - size * 2, y);
      } else {
        ctx.arc(x, y, size, 0, Math.PI * 2);
      }
      ctx.fill();
    }
  }

  ctx.textAlign = "center";
  ctx.textBaseline = "middle";
  state.nodes.forEach((node, id) => {
    const { x, y } = nodes[id];
    const circle = (r: number) => {
      ctx.beginPath();
      ctx.arc(x, y, r, 0, Math.PI * 2);
    };
    const leads = node.role === "leader";
    const down = node.role === "down";

    circle(radius);
    ctx.fillStyle = leads ? AMBER : INK;
    ctx.fill();
    ctx.lineWidth = down ? 1.5 : 3;
    ctx.strokeStyle = leads || node.role === "candidate" ? AMBER : down ? DIM : CREAM;
    ctx.setLineDash(down ? [4, 6] : node.role === "candidate" ? [radius * 0.3, radius * 0.2] : []);
    ctx.stroke();
    ctx.setLineDash([]);
    if (leads) {
      circle(radius * 1.2);
      ctx.stroke();
    }

    ctx.fillStyle = leads ? INK : down ? DIM : CREAM;
    ctx.font = `600 ${radius * 0.95}px ${FONT}`;
    ctx.fillText(String(id + 1), x, y + radius * 0.05);
    if (down) {
      ctx.beginPath();
      ctx.moveTo(x - radius * 0.7, y + radius * 0.7);
      ctx.lineTo(x + radius * 0.7, y - radius * 0.7);
      ctx.stroke();
    }

    const label = { leader: "Leader", candidate: "Asking for votes", follower: "Following", down: "Off" };
    const size = Math.max(14, radius * 0.4);
    // The top machine's label goes above it, clear of the links. The rest get a solid backing.
    const labelY = id === 0 ? y - radius * 1.58 : y + radius * 1.58;
    ctx.font = `600 ${size}px ${FONT}`;
    const wide = ctx.measureText(label[node.role]).width + size * 0.6;
    ctx.fillStyle = INK;
    ctx.fillRect(x - wide / 2, labelY - size * 0.7, wide, size * 1.4);
    ctx.fillStyle = leads ? AMBER : down ? DIM : CREAM;
    ctx.fillText(label[node.role], x, labelY);
  });
}
