"use strict";
(() => {
  const $ = s => document.querySelector(s), root = document.documentElement, still = matchMedia("(prefers-reduced-motion: reduce)");
  const box = $("#blood"), win = $("#view"), calm = $("#calm");
  let quiet = still.matches, last = 0, was = null, frame = 0;

  // ---- the scene ----
  let wet = Blood.init(box, $("#word").getAttribute("d"));
  // Without the blood the word is an ordinary picture, and it is one until the first of the blood is drawn.
  function dry() { wet = false; root.classList.remove("wet"); box.remove(); Drop.await(null); }
  if (!wet) dry();
  box.addEventListener("webglcontextlost", dry);
  Drop.init($("#drop"));
  function place() {
    const t = $(".word svg").getBoundingClientRect(), w = win.getBoundingClientRect(), up = scrollY;
    const size = parseFloat(getComputedStyle($(".app")).paddingTop) - 8, r = size * .41;
    Drop.layout(w.left + r * 1.95, w.top + up, r);
    Drop.watch(w.left + w.width * .62, w.top + 160);
    if (wet) try {
      Blood.layout(box.clientWidth, box.clientHeight, { x: t.left, y: t.top + up, w: t.width, h: t.height }, { l: w.left, r: w.right, y: w.top + up });
      Blood.draw(); root.classList.add("wet");
    } catch (e) { console.warn("no blood here:", e.message); dry(); }
    if (quiet) settle(); else Drop.draw();
  }
  if (wet) Blood.drinker = { top: Drop.top, take: Drop.take, get foot() { return Drop.foot; } };

  // Nothing moves then; but the word shows what it is about.
  function settle() {
    if (wet) { let n = 0; while (Blood.time < 11 && n++ < 900) Blood.turn(1 / 60); Blood.draw(); }
    Drop.await(null); Drop.draw();
  }
  function turn(now) {
    frame = quiet ? 0 : requestAnimationFrame(turn);
    const dt = Math.min((now - last) / 1000, 1 / 24); last = now;
    if (quiet || dt <= 0) return;
    if (wet) {
      Blood.turn(dt); Blood.draw();
      let above = null; for (const f of Blood.flies) if (Math.abs(f.x - Drop.x) < Drop.r * .8 && f.y < Drop.foot && f.y > Drop.foot - Drop.r * 6 && f.r > 2) above = f;
      Drop.await(above);
    }
    Drop.advance(dt); Drop.draw();
  }
  const start = () => { if (!frame && !quiet) { last = performance.now(); frame = requestAnimationFrame(turn); } };
  function hush(on) { quiet = on; calm.setAttribute("aria-pressed", on); if (on) { cancelAnimationFrame(frame); frame = 0; settle(); } else start(); }
  calm.addEventListener("click", () => hush(!quiet));
  still.addEventListener("change", () => hush(still.matches));
  document.addEventListener("visibilitychange", () => { if (document.hidden) { cancelAnimationFrame(frame); frame = 0; } else start(); });
  let due = 0; addEventListener("resize", () => { cancelAnimationFrame(due); due = requestAnimationFrame(place); });

  // ---- the hand ----
  addEventListener("pointermove", e => {
    const x = e.clientX, y = e.clientY + scrollY;
    if (wet && !quiet) Blood.point(x, y, was); was = [x, y];
    if (!quiet) Drop.watch(x, y);
    document.body.style.cursor = Drop.hit(x, y) ? "pointer" : "";
  });
  addEventListener("pointerup", e => { if (e.pointerType !== "mouse") was = null; });
  addEventListener("pointerdown", e => { if (e.pointerType !== "mouse") was = null; if (!quiet && Drop.hit(e.clientX, e.clientY + scrollY)) Drop.poke(e.clientX); });

  // ---- the views ----
  const tabs = [...document.querySelectorAll("[role=tab]")], alts = {
    messages: "bludcord showing a channel: servers on the left, messages in the middle, people on the right",
    chain: "A busy channel, and beside it only the messages of one conversation",
    call: "A voice call with four tiles over the messages of its channel",
    quick: "A search box over the channel, listing servers, channels and people",
    looks: "One window cut into five strips, each in another look: Vein, Glass, Clear, Blood and Teams" };
  function show(tab) {
    if (tab.getAttribute("aria-selected") === "true") return;
    for (const t of tabs) { const on = t === tab; t.setAttribute("aria-selected", on); t.tabIndex = on ? 0 : -1; }
    $("#says").textContent = tab.dataset.says;
    const img = new Image(1240, 800); img.alt = alts[tab.dataset.view]; img.src = `img/${tab.dataset.view}.webp`;
    img.decode().catch(() => {}).then(() => {
      if (tab.getAttribute("aria-selected") !== "true") return;
      const old = [...win.children]; if (!quiet) img.className = "in"; win.append(img);
      setTimeout(() => old.forEach(o => o.remove()), quiet ? 0 : 440);
    });
  }
  for (const t of tabs) {
    t.addEventListener("click", () => show(t));
    t.addEventListener("keydown", e => { const by = { ArrowRight: 1, ArrowLeft: -1 }[e.key]; if (by) { const n = tabs[(tabs.indexOf(t) + by + tabs.length) % tabs.length]; n.focus(); show(n); } });
  }
  addEventListener("load", () => { for (const t of tabs.slice(1)) new Image().src = `img/${t.dataset.view}.webp`; });

  // ---- which system ----
  const on = (navigator.userAgentData?.platform || navigator.platform || "") + " " + navigator.userAgent;
  const name = /android|iphone|ipad/i.test(on) ? "" : /win/i.test(on) ? "Windows" : /mac/i.test(on) ? "macOS" : /linux/i.test(on) ? "Linux" : "";
  if (name) $("#get span").textContent = `Download for ${name}`;

  calm.setAttribute("aria-pressed", quiet);
  place(); start(); document.fonts?.ready.then(place);
})();
