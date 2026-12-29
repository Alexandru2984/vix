// English text is the key; the page language picks the dictionary.
export const lang = globalThis.document?.documentElement.lang === "ro" ? "ro" : "en";
const dictionary = lang === "ro" ? (await import("./ro.js")).default : {};

export function t(text, values = {}) {
  return (dictionary[text] ?? text).replace(/\{(\w+)\}/g, (match, name) => (name in values ? String(values[name]) : match));
}

const numbers = new Intl.NumberFormat(lang);
export const formatNumber = (value) => numbers.format(value);

export function formatTime(totalSeconds) {
  const seconds = Math.max(0, Math.floor(Number(totalSeconds) || 0));
  return `${Math.floor(seconds / 60)}:${String(seconds % 60).padStart(2, "0")}`;
}

export function ordinal(rank) {
  if (lang === "ro") return rank === 1 ? "1" : `${rank}`;
  const suffix = { one: "st", two: "nd", few: "rd", other: "th" }[new Intl.PluralRules("en", { type: "ordinal" }).select(rank)];
  return `${rank}${suffix}`;
}
