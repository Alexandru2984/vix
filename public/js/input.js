// Keyboard, touch stick and gamepad behind one direction vector.
const directions = {
  KeyW: "up", ArrowUp: "up", KeyS: "down", ArrowDown: "down",
  KeyA: "left", ArrowLeft: "left", KeyD: "right", ArrowRight: "right"
};
const abilities = { Space: "dash", ShiftLeft: "shield", ShiftRight: "shield", KeyE: "magnet" };
const padAbilities = [[0, "dash"], [1, "shield"], [2, "magnet"], [7, "dash"]];
const typing = (target) => target instanceof HTMLElement && (target.isContentEditable || /^(INPUT|TEXTAREA|SELECT)$/.test(target.tagName));

export class Input {
  constructor({ surface, stick, knob, onAbility, onEmote, onKey }) {
    this.active = false;
    this.held = new Set();
    this.touch = { x: 0, y: 0 };
    this.pointer = null;
    this.padHeld = new Set();
    this.onAbility = onAbility;
    Object.assign(this, { surface, stick, knob });

    addEventListener("keydown", (event) => {
      if (!this.active || typing(event.target) || event.ctrlKey || event.metaKey || event.altKey || document.querySelector("dialog[open]")) return;
      const direction = directions[event.code];
      const ability = abilities[event.code];
      if (direction) this.held.add(direction);
      else if (ability) {
        // Space on a focused button must not press the button as well.
        if (!event.repeat) onAbility(ability);
      } else if (/^Digit[1-6]$/.test(event.code)) {
        if (!event.repeat) onEmote(Number(event.code.at(-1)) - 1);
        return;
      } else {
        onKey(event);
        return;
      }
      event.preventDefault();
    });
    addEventListener("keyup", (event) => {
      const direction = directions[event.code];
      if (direction) this.held.delete(direction);
      if (this.active && abilities[event.code] === "dash" && !typing(event.target)) event.preventDefault();
    });
    for (const type of ["blur", "pagehide"]) addEventListener(type, () => this.reset());
    document.addEventListener("visibilitychange", () => { if (document.hidden) this.reset(); });

    surface.addEventListener("pointerdown", (event) => this.touchStart(event));
    for (const type of ["pointermove", "pointerup", "pointercancel"]) surface.addEventListener(type, (event) => this.touchMove(event));
  }

  // The stick appears under the thumb anywhere on the lower left of the court.
  touchStart(event) {
    if (!this.active || event.pointerType === "mouse" || this.pointer !== null) return;
    if (event.clientX > innerWidth * 0.55) return;
    this.pointer = event.pointerId;
    this.origin = { x: event.clientX, y: event.clientY };
    try { this.surface.setPointerCapture(event.pointerId); } catch { /* synthetic pointer */ }
    this.stick.style.left = `${event.clientX}px`;
    this.stick.style.top = `${event.clientY}px`;
    this.stick.classList.add("held");
    event.preventDefault();
  }

  touchMove(event) {
    if (event.pointerId !== this.pointer) return;
    if (event.type !== "pointermove") { this.releaseTouch(); return; }
    const reach = 46;
    let dx = event.clientX - this.origin.x;
    let dy = event.clientY - this.origin.y;
    const length = Math.hypot(dx, dy);
    if (length > reach) { dx *= reach / length; dy *= reach / length; }
    this.knob.style.transform = `translate(${dx}px, ${dy}px)`;
    this.touch = length < 7 ? { x: 0, y: 0 } : { x: dx / reach, y: dy / reach };
  }

  releaseTouch() {
    this.pointer = null;
    this.touch = { x: 0, y: 0 };
    this.stick.classList.remove("held");
    for (const property of ["left", "top"]) this.stick.style.removeProperty(property);
    this.knob.style.removeProperty("transform");
  }

  reset() {
    this.held.clear();
    this.releaseTouch();
  }

  gamepad() {
    const pad = [...(navigator.getGamepads?.() || [])].find((candidate) => candidate?.connected && candidate.axes.length >= 2);
    if (!pad) return null;
    for (const [button, ability] of padAbilities) {
      const pressed = Boolean(pad.buttons[button]?.pressed);
      if (pressed && !this.padHeld.has(button)) this.onAbility(ability);
      if (pressed) this.padHeld.add(button); else this.padHeld.delete(button);
    }
    const x = pad.axes[0] + (pad.buttons[15]?.pressed ? 1 : 0) - (pad.buttons[14]?.pressed ? 1 : 0);
    const y = pad.axes[1] + (pad.buttons[13]?.pressed ? 1 : 0) - (pad.buttons[12]?.pressed ? 1 : 0);
    return Math.hypot(x, y) > 0.18 ? { x, y } : null;
  }

  vector() {
    if (!this.active || document.querySelector("dialog[open]")) return { x: 0, y: 0 };
    let { x, y } = this.touch;
    if (this.held.size) {
      x = Number(this.held.has("right")) - Number(this.held.has("left"));
      y = Number(this.held.has("down")) - Number(this.held.has("up"));
    } else if (!x && !y) {
      ({ x, y } = this.gamepad() || { x: 0, y: 0 });
    }
    const length = Math.hypot(x, y);
    if (length > 1) { x /= length; y /= length; }
    // Coarse steps keep a resting thumb from flooding the connection.
    return { x: Math.round(x * 20) / 20, y: Math.round(y * 20) / 20 };
  }
}
