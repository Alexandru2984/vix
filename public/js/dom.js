export const $ = (id) => document.getElementById(id);

// Builds elements from plain values; text always goes through textContent.
export function el(tag, properties = {}, ...children) {
  const element = document.createElement(tag);
  for (const [name, value] of Object.entries(properties)) {
    if (value === undefined || value === null || value === false) continue;
    if (name === "class") element.className = value;
    else if (name === "text") element.textContent = value;
    else if (name.startsWith("on")) element.addEventListener(name.slice(2), value);
    else element.setAttribute(name, value === true ? "" : value);
  }
  element.append(...children.filter((child) => child !== null && child !== undefined));
  return element;
}

// Avoids layout work when a value is written twenty times a second.
export function setText(element, value) {
  const text = String(value);
  if (element.textContent !== text) element.textContent = text;
}

let toastTimer = 0;
const toasts = [];
export function toast(message) {
  if (!message) return;
  toasts.push(message);
  if (!toastTimer) nextToast();
}
function nextToast() {
  const element = $("toast");
  const message = toasts.shift();
  element.classList.toggle("shown", Boolean(message));
  if (message) element.textContent = message;
  toastTimer = message ? setTimeout(nextToast, 2600) : 0;
}

export function openDialog(id) {
  const dialog = $(id);
  if (!dialog.open) dialog.showModal();
}
for (const dialog of document.querySelectorAll("dialog")) {
  dialog.addEventListener("click", (event) => {
    if (event.target.closest("[data-close]")) dialog.close();
    if (event.target !== dialog) return;
    const box = dialog.getBoundingClientRect();
    if (event.clientX < box.left || event.clientX > box.right || event.clientY < box.top || event.clientY > box.bottom) dialog.close();
  });
}
document.addEventListener("click", (event) => {
  const opener = event.target.closest?.("[data-open]");
  if (!opener) return;
  opener.closest("dialog")?.close();
  document.dispatchEvent(new CustomEvent("vix:open", { detail: opener.dataset.open }));
});
