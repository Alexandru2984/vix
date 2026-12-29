// Hands links to the system share sheet, results together with an image, and
// copies them where the browser cannot share.
import { t } from "./i18n.js";
import { ball, crownPath, ink, puckSprite, themeFor } from "./theme.js";

function draw({ name, score, place, won, color, skin, mode, map }) {
  const canvas = document.createElement("canvas");
  canvas.width = 1080;
  canvas.height = 1080;
  const context = canvas.getContext("2d");
  const theme = themeFor(map);
  context.fillStyle = theme.court;
  context.fillRect(0, 0, 1080, 1080);
  context.fillStyle = theme.paint[0];
  context.beginPath();
  context.arc(1080, 250, 330, 0, Math.PI * 2);
  context.fill();
  context.strokeStyle = "#ffffff";
  context.lineWidth = 14;
  context.strokeRect(44, 44, 992, 992);
  const sprite = puckSprite(color, skin, 150);
  context.drawImage(sprite, 690, 190);
  if (won) {
    crownPath(context, 690 + sprite.width / 2, 150, 66);
    context.lineWidth = 26;
    context.lineJoin = "round";
    context.strokeStyle = ink;
    context.stroke();
    context.fillStyle = "#ffc21a";
    context.fill();
  }
  context.fillStyle = "#ffffff";
  context.textBaseline = "alphabetic";
  context.fontStretch = "expanded";
  context.font = "900 92px Archivo, Arial, sans-serif";
  context.fillText("VixArena", 92, 172);
  context.font = "900 330px Archivo, Arial, sans-serif";
  context.fillStyle = ball;
  context.fillText(String(score), 80, 700);
  context.fillStyle = "#ffffff";
  context.fontStretch = "normal";
  context.font = "800 62px Archivo, Arial, sans-serif";
  context.fillText(name, 92, 800, 890);
  context.font = "600 46px Archivo, Arial, sans-serif";
  context.fillText(`${mode} · ${place}`, 92, 872, 890);
  context.font = "700 46px Archivo, Arial, sans-serif";
  context.fillText(location.host, 92, 972);
  return canvas;
}

async function copy(link, done) {
  try {
    await navigator.clipboard.writeText(link);
    return done;
  } catch {
    return t("Copy this link: {link}", { link });
  }
}

// Both resolve to a message for the player, or null when they closed the sheet.
export async function shareResult(result, link) {
  const picture = (parts) => [new File(parts, "vixarena.png", { type: "image/png" })];
  // Drawing takes a moment, so it happens only where the image can be used.
  if (navigator.canShare?.({ files: picture([]) })) {
    try {
      const files = picture([await new Promise((resolve) => draw(result).toBlob(resolve, "image/png"))]);
      await navigator.share({ files, text: t("I scored {n} points. Beat that!", { n: result.score }), url: link });
      return null;
    } catch (error) {
      if (error.name === "AbortError") return null;
    }
  }
  return copy(link, t("Challenge link copied. Send it to a friend."));
}

export async function shareLink(link) {
  if (navigator.share && matchMedia("(pointer: coarse)").matches) {
    try {
      await navigator.share({ title: "VixArena", text: t("Join me on VixArena"), url: link });
      return null;
    } catch (error) {
      if (error.name === "AbortError") return null;
    }
  }
  return copy(link, t("Invite link copied"));
}
