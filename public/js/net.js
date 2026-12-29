// WebSocket lifecycle: connects when a match starts, reconnects while one is
// running and stays silent in the lobby.
export class Connection {
  constructor({ onMessage, onStatus }) {
    this.onMessage = onMessage;
    this.onStatus = onStatus;
    this.socket = null;
    this.join = null;
    this.attempts = 0;
    this.retryTimer = 0;
    this.pingTimer = 0;
    addEventListener("online", () => { if (this.join && !this.socket) this.open(); });
  }

  // `join` builds the join message, so every reconnect carries a fresh token.
  start(join) {
    this.join = join;
    this.attempts = 0;
    if (this.socket?.readyState === WebSocket.OPEN) this.send(join());
    else this.open();
  }

  stop() {
    this.join = null;
    clearTimeout(this.retryTimer);
    clearInterval(this.pingTimer);
    const { socket } = this;
    this.socket = null;
    if (socket?.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ type: "leave" }));
    socket?.close();
  }

  open() {
    clearTimeout(this.retryTimer);
    this.socket?.close();
    this.onStatus(this.attempts ? "reconnecting" : "connecting");
    const socket = new WebSocket(`${location.protocol === "https:" ? "wss:" : "ws:"}//${location.host}/ws`);
    this.socket = socket;
    socket.addEventListener("open", () => {
      if (this.socket !== socket) return;
      this.send(this.join());
      this.ping();
      clearInterval(this.pingTimer);
      this.pingTimer = setInterval(() => this.ping(), 2000);
    });
    socket.addEventListener("message", (event) => {
      if (this.socket !== socket) return;
      let message;
      try { message = JSON.parse(event.data); } catch { return; }
      if (message.type === "welcome") {
        this.attempts = 0;
        this.onStatus("online");
      }
      this.onMessage(message);
    });
    socket.addEventListener("close", () => {
      if (this.socket !== socket) return;
      this.socket = null;
      clearInterval(this.pingTimer);
      if (!this.join) return;
      this.attempts++;
      this.onStatus("reconnecting", this.attempts);
      const delay = Math.min(10_000, 400 * 2 ** this.attempts) * (0.7 + Math.random() * 0.6);
      this.retryTimer = setTimeout(() => this.open(), delay);
    });
  }

  ping() { this.send({ type: "ping", t: Math.round(performance.now()) }); }

  send(message) {
    if (this.socket?.readyState === WebSocket.OPEN) this.socket.send(JSON.stringify(message));
  }
}
