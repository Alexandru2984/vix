// The player code: a random secret that proves who reserved a name and who has
// already played today's challenge. There is no account behind it.
import { local, readJson } from "./storage.js";

const alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
const codeKey = "vix.key";
const namesKey = "vix.names";
const replyTimeoutMs = 6000;

// Accepts what people type: any case, with or without dashes, O for 0.
export function parseCode(text) {
  const code = String(text ?? "").toUpperCase().replace(/[\s-]/g, "").replace(/O/g, "0").replace(/[IL]/g, "1");
  return code.length === 20 && [...code].every((letter) => alphabet.includes(letter)) ? code : null;
}
export const formatCode = (code) => code.match(/.{5}/g).join("-");

export function playerCode() {
  const saved = parseCode(local.getItem(codeKey));
  if (saved) return saved;
  const code = [...crypto.getRandomValues(new Uint8Array(20))].map((byte) => alphabet[byte % 32]).join("");
  local.setItem(codeKey, code);
  return code;
}

export function changeCode(code) {
  if (code === playerCode()) return;
  local.setItem(codeKey, code);
  local.removeItem(namesKey);
}

const plain = (name) => name.toLowerCase().replace(/[^\p{L}\p{N}]/gu, "");
export const reservedNames = () => Object.values(readJson(local, namesKey) || {}).filter((name) => typeof name === "string");
export const isReserved = (name) => reservedNames().some((reserved) => plain(reserved) === plain(name));

// Works outside a match too, so it uses a short connection of its own.
// Resolves to the name as the server stored it; rejects with its error.
export async function reserveName(name) {
  const socket = new WebSocket(`${location.protocol === "https:" ? "wss:" : "ws:"}//${location.host}/ws`);
  try {
    const reserved = await new Promise((resolve, reject) => {
      const unavailable = () => reject(new Error("reservations unavailable"));
      setTimeout(unavailable, replyTimeoutMs);
      socket.addEventListener("close", unavailable);
      socket.addEventListener("open", () => socket.send(JSON.stringify({ type: "reserve_name", name, key: playerCode() })));
      socket.addEventListener("message", ({ data }) => {
        const message = JSON.parse(data);
        if (message.type === "name_reserved") resolve(message.name);
        else if (message.type === "error") reject(new Error(message.message));
      });
    });
    if (!isReserved(reserved)) local.setItem(namesKey, JSON.stringify([...reservedNames(), reserved]));
    return reserved;
  } finally {
    socket.close();
  }
}
