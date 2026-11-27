// The dashboard page: people from /api/people, commands to /api/command, each scored person's
// walking-speed trend from /api/trend/ID. Names are put into the page only as text
// (textContent, value), never as HTML.
"use strict";

const EXPIRE_DAYS = 7;  // people/people.hpp, Options::expireDays
const BODY_LENGTH_PER_HEIGHT = 0.78;  // gait-core baseline.cpp; unchecked, see PLAN.md
const SVG = "http://www.w3.org/2000/svg";
let people = [];
let trends = {};  // by id: the parsed /api/trend/ID, or an Error
let busy = false;

// From the origin, which never holds a user name or password: a page opened as
// http://user:pass@host/ cannot fetch a path relative to itself.
function url(path) {
  return location.origin + path;
}

function el(tag, props, ...children) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(props || {})) {
    if (k === "class") e.className = v;
    else if (k.startsWith("on")) e.addEventListener(k.slice(2), v);
    else if (v !== undefined && v !== null && v !== false) e.setAttribute(k, v === true ? "" : v);
  }
  for (const c of children) if (c !== null && c !== undefined) e.append(c);
  return e;
}

function when(seconds) {
  if (!seconds) return "–";
  return new Date(seconds * 1000).toLocaleString(undefined, { dateStyle: "medium", timeStyle: "short" });
}

function day(seconds) {
  return new Date(seconds * 1000).toLocaleDateString(undefined, { dateStyle: "medium" });
}

function label(p) {
  return p.name ? `${p.name} (${p.id})` : p.id;
}

function say(text, kind) {
  const m = document.getElementById("message");
  m.textContent = text;
  m.className = kind || "";
}

async function command(verb, id, arg, done) {
  if (busy) return;
  busy = true;
  document.querySelectorAll("button").forEach((b) => (b.disabled = true));
  try {
    const body = new URLSearchParams({ verb, id, arg: arg || "" });
    const r = await fetch(url("/api/command"), {
      method: "POST",
      headers: { "X-Gait-Dashboard": "1", "Content-Type": "application/x-www-form-urlencoded" },
      body,
    });
    let answer = {};
    try { answer = await r.json(); } catch (e) { answer = { error: `HTTP ${r.status}` }; }
    if (r.ok && answer.ok) say(done, "done");
    else say(`Not done: ${answer.error || "HTTP " + r.status}`, "error");
  } catch (e) {
    say(`Not done: ${e.message}`, "error");
  } finally {
    busy = false;
    await load(true);
  }
}


// ---- the walking-speed trend ----------------------------------------------------------------

function svg(tag, attrs, ...children) {
  const e = document.createElementNS(SVG, tag);
  for (const [k, v] of Object.entries(attrs || {})) if (v !== undefined && v !== null) e.setAttribute(k, v);
  for (const c of children) if (c !== null && c !== undefined) e.append(c);
  return e;
}

const DIRECTION = { "L>R": "Left to right", "R>L": "Right to left" };
const KIND = { spell: "long spells of walking", single: "single crossings" };
const PART = { baseline: "baseline", between: "between", recent: "recent" };

function shortDay(ms) {
  return new Date(ms).toLocaleDateString(undefined, { month: "short", day: "numeric" });
}

// Three to five round values within lo..hi.
function ticks(lo, hi) {
  const raw = (hi - lo) / 4;
  const p = Math.pow(10, Math.floor(Math.log10(raw)));
  const step = [1, 2, 2.5, 5, 10].map((m) => m * p).find((s) => s >= raw);
  const out = [];
  for (let v = Math.ceil(lo / step) * step; v <= hi + step * 1e-9; v += step) out.push(+v.toFixed(10));
  return out;
}

function stateText(cell) {
  const b = cell.baseline, r = cell.recent;
  const base = b.state === "full" ? "baseline full" : b.state === "provisional" ? `baseline provisional (${b.crossings} walks)` : `${b.crossings} of 10 walks for a baseline`;
  if (b.state !== "full") return base;
  return `${base}; recent ${r.state === "full" ? "full" : `${r.crossings} of 20 walks`}`;
}

// What this panel's numbers mean, for the ⓘ tooltip. Only the size of a change is put against
// published figures; the speed itself is never compared with clinical cut-offs ("Rules for the
// score" 2): it counts only motion across the picture and uses an unchecked height factor.
//   Perera et al. 2006: about 0.05 m/s is a small meaningful change, 0.10 m/s a substantial one.
//   Studenski et al. 2011, Montero-Odasso et al. 2005: slower walking goes with more falls,
//   hospital stays, loss of independence and shorter survival in older adults.
function clinicalNote(cell, unit) {
  const b = cell.baseline, r = cell.recent, out = [];
  if (b.state !== "full") {
    out.push(`No comparison yet: a baseline needs 20 walks over at least 3 stretches of walking (now ${b.crossings}).`);
  } else if (r.state !== "full") {
    out.push(`No comparison yet: the baseline is set; the latest walks need 20 more over at least 3 stretches (now ${r.crossings}).`);
  } else {
    const d = (r.speed.value - b.speed.value) * unit.k, way = d < 0 ? "slower" : "faster";
    const inRange = b.speed.low !== null && b.speed.low <= r.speed.value && r.speed.value <= b.speed.high;
    const pct = ((r.speed.value - b.speed.value) / b.speed.value) * 100;
    if (unit.metres) {
      const size = Math.abs(d) < 0.05 ? "smaller than 0.05 m/s, the smallest change that studies of older adults count as meaningful"
        : Math.abs(d) < 0.10 ? "about the size that studies call a small but meaningful change (0.05 m/s)"
        : "the size that studies call a substantial change (0.10 m/s or more)";
      out.push(`The latest walks are about ${Math.abs(d).toFixed(2)} m/s ${way} than the baseline (${pct > 0 ? "+" : ""}${pct.toFixed(0)}%): ${size}.`);
    } else {
      out.push(`The latest walks are ${Math.abs(pct).toFixed(0)}% ${way} than the baseline. Set a height to put this against the m/s figures from studies.`);
    }
    out.push(`That is ${inRange ? "within" : "outside"} this person's usual range. ` + (cell.changes.some((c) => c.metric === "speed")
      ? "The app reports it as a change: it is outside the usual range and large enough."
      : `The app reports a change only when the latest walks are outside the usual range and differ by at least ${unit.metres ? "0.10 m/s" : "20%"}.`));
  }
  out.push("Why walking speed matters: in large studies of older adults, people who walk more slowly have more falls, hospital stays and loss of independence, " +
    "and a lasting drop of about 0.10 m/s is a substantial change (Perera 2006; Studenski 2011). A short dip can also come from tiredness, footwear, " +
    "carrying something or simply a busy day, which is why only a lasting change across several stretches of walking is reported.");
  out.push("This speed comes from one camera and short indoor paths, so compare it only with this person's own walks, not with clinical norms. " +
    "It is a wellness trend, not a diagnosis; if a change worries you, talk to a doctor.");
  return out;
}

// One panel: a cell's points over the person's shared time and speed axes.
function panel(cell, axes, unit) {
  const W = 300, H = 160, L = 40, R = 8, T = 18, B = 20;
  const x = (ms) => L + (axes.t1 === axes.t0 ? (W - L - R) / 2 : ((ms - axes.t0) / (axes.t1 - axes.t0)) * (W - L - R));
  const y = (v) => T + (1 - (v * unit.k - axes.lo) / (axes.hi - axes.lo)) * (H - T - B);
  const fmt = (v) => (v * unit.k).toFixed(2);
  const title = `${DIRECTION[cell.direction]}, ${KIND[cell.kind]}`;
  const box = el("div", { class: "panel" });
  const plot = svg("svg", { viewBox: `0 0 ${W} ${H}`, role: "img", "aria-label": `${title}: walking speed over time, ${cell.points.length} points` });

  for (const v of axes.ticks) {
    const py = T + (1 - (v - axes.lo) / (axes.hi - axes.lo)) * (H - T - B);
    plot.append(svg("line", { class: "grid", x1: L, x2: W - R, y1: py, y2: py }));
    plot.append(svg("text", { class: "tick", x: L - 5, y: py + 3, "text-anchor": "end" }, v.toFixed(2)));
  }
  plot.append(svg("text", { class: "tick", x: L - 5, y: 9, "text-anchor": "end" }, unit.short));
  const days = axes.t1 - axes.t0 > 86400000 ? [axes.t0, axes.t1] : [axes.t0];
  days.forEach((ms, i) => plot.append(svg("text", { class: "tick", x: x(ms), y: H - 5, "text-anchor": days.length === 1 ? "middle" : i ? "end" : "start" }, shortDay(ms))));

  // No band or baseline line before there is a baseline (10 walks, "Rules for the score" 3):
  // a range from 3 bouts of a few walks would claim more than it knows.
  const b = cell.baseline.speed, r = cell.recent.speed;
  const hasBaseline = cell.baseline.state !== "not enough walks";
  if (hasBaseline && b.low !== null && b.high !== null) plot.append(svg("rect", { class: "band", x: L, width: W - L - R, y: y(b.high), height: Math.max(1, y(b.low) - y(b.high)) }));
  if (hasBaseline && b.value !== null) plot.append(svg("line", { class: "base", x1: L, x2: W - R, y1: y(b.value), y2: y(b.value) }));
  const recent = cell.points.filter((p) => p.part === "recent");
  if (r.value !== null && recent.length) {
    const x0 = x(recent[0].ms), x1 = x(recent[recent.length - 1].ms);
    plot.append(svg("line", { class: "recent", x1: x0 - (x0 === x1 ? 6 : 0), x2: x1 + (x0 === x1 ? 6 : 0), y1: y(r.value), y2: y(r.value) }));
  }

  const tip = el("div", { class: "tip", hidden: true });
  const show = (p, cx, cy) => {
    tip.replaceChildren(el("strong", {}, `${fmt(p.speed)} ${unit.short}`), " · ",
      `${p.crossings} walk${p.crossings === 1 ? "" : "s"}`, el("br"),
      el("span", { class: "muted" }, `${when(p.ms / 1000)} · ${PART[p.part]}`));
    tip.hidden = false;
    const at = plot.getBoundingClientRect(), outer = box.getBoundingClientRect(), scale = at.width / W;
    const left = at.left - outer.left - box.clientLeft + cx * scale, top = at.top - outer.top - box.clientTop + cy * scale;
    tip.style.top = `${top - 46}px`;
    tip.style.left = `${left}px`;
    tip.style.transform = cx > W / 2 ? "translateX(-100%)" : "none";
  };
  const hide = () => { tip.hidden = true; };
  for (const p of cell.points) {
    const cx = x(p.ms), cy = y(p.speed);
    const hit = svg("circle", { class: "hit", cx, cy, r: 12, tabindex: 0, "aria-label": `${shortDay(p.ms)}: ${fmt(p.speed)} ${unit.short}, ${p.crossings} walks, ${PART[p.part]}` });
    hit.addEventListener("pointerenter", () => show(p, cx, cy));
    hit.addEventListener("pointerleave", hide);
    hit.addEventListener("focus", () => show(p, cx, cy));
    hit.addEventListener("blur", hide);
    plot.append(hit, svg("circle", { class: "dot" + (p.part === "between" ? " between" : ""), cx, cy, r: 4 }));
  }

  const badges = el("div", { class: "badges" });
  for (const c of cell.changes) {
    if (c.metric !== "speed") continue;
    const diff = (r.value - b.value) * unit.k;
    badges.append(el("span", { class: "badge warn" },
      `Speed changed: ${c.percent > 0 ? "+" : ""}${c.percent.toFixed(0)}% against own baseline` + (unit.metres ? ` (about ${diff > 0 ? "+" : ""}${diff.toFixed(2)} m/s)` : "")));
  }
  if (cell.changes.some((c) => c.metric === "stride")) {
    const c = cell.changes.find((c) => c.metric === "stride");
    badges.append(el("span", { class: "badge warn" }, `Stride time changed: ${c.percent > 0 ? "+" : ""}${c.percent.toFixed(0)}%`));
  }

  const table = el("table", {},
    el("tr", {}, el("th", {}, "Date"), el("th", {}, unit.short), el("th", {}, "Walks"), el("th", {}, "Part")),
    ...cell.points.map((p) => el("tr", {}, el("td", {}, when(p.ms / 1000)), el("td", {}, fmt(p.speed)), el("td", {}, String(p.crossings)), el("td", {}, PART[p.part]))));

  // (i): what the numbers mean; on hover or focus, and on click for touch screens
  const note = el("div", { class: "tip info", hidden: true, role: "tooltip", id: `note-${Math.random().toString(36).slice(2)}` },
    ...clinicalNote(cell, unit).map((t) => el("p", {}, t)));
  const info = el("button", { type: "button", class: "info", "aria-label": `What this means: ${title}`, "aria-describedby": note.id }, "i");
  let pinned = false;
  const showNote = () => { note.hidden = false; };
  const hideNote = () => { if (!pinned) note.hidden = true; };
  info.addEventListener("pointerenter", showNote);
  info.addEventListener("pointerleave", hideNote);
  info.addEventListener("focus", showNote);
  info.addEventListener("blur", () => { pinned = false; note.hidden = true; });
  info.addEventListener("click", () => { pinned = !pinned; note.hidden = !pinned; });
  info.addEventListener("keydown", (ev) => { if (ev.key === "Escape") { pinned = false; note.hidden = true; } });

  // the badges go below the plot, so that the plots of one person line up
  box.append(el("div", { class: "head" }, el("h3", {}, title), info), el("div", { class: "state" }, stateText(cell)), plot, tip, note);
  if (badges.childElementCount) box.append(badges);
  box.append(el("details", {}, el("summary", {}, "as a table"), table));
  return box;
}

function trendSection(p) {
  const t = trends[p.id];
  const section = el("section", { class: "trend", "aria-label": `Walking speed of ${label(p)}` }, el("h2", {}, "Walking speed"));
  if (!t) return null;
  if (t instanceof Error) { section.append(el("p", { class: "empty" }, `Trend not available: ${t.message}`)); return section; }
  const unit = p.heightMetres
    ? { k: BODY_LENGTH_PER_HEIGHT * p.heightMetres, short: "m/s", metres: true, text: "metres per second, about (from the height; assumes body length is 0.78 of height, unchecked)" }
    : { k: 1, short: "BL/s", metres: false, text: "body lengths per second (set a height for metres per second)" };
  section.append(el("p", { class: "note" },
    `Each dot is one stretch of walking; the shaded band is the usual range (95%) of the first walks (the baseline, from 10 walks on), ` +
    `the dashed line their average, the solid line the average of the latest walks. Hollow dots lie between the two. ` +
    `Speed in ${unit.text}. Walking left to right and right to left, and long spells and single crossings, are compared only with themselves.`));
  const cells = t.cells.filter((c) => c.points.length);
  if (!cells.length) {
    section.append(el("p", { class: "empty" }, t.waiting ? `${t.waiting} walks still being settled; nothing to show yet.` : "No walks counted yet."));
    return section;
  }
  const all = cells.flatMap((c) => c.points);
  const values = all.map((q) => q.speed);
  for (const c of cells) for (const g of [c.baseline.speed, c.recent.speed]) for (const v of [g.low, g.high, g.value]) if (v !== null) values.push(v);
  let lo = Math.min(...values) * unit.k, hi = Math.max(...values) * unit.k;
  const pad = Math.max((hi - lo) * 0.08, 0.01);
  lo -= pad; hi += pad;
  const tk = ticks(lo, hi);
  const axes = { t0: Math.min(...all.map((q) => q.ms)), t1: Math.max(...all.map((q) => q.ms)), lo: Math.min(lo, tk[0]), hi: Math.max(hi, tk[tk.length - 1]), ticks: tk };
  section.append(el("div", { class: "panels" }, ...cells.map((c) => panel(c, axes, unit))));
  const empty = t.cells.filter((c) => !c.points.length).map((c) => `${DIRECTION[c.direction].toLowerCase()}, ${KIND[c.kind]}`);
  if (empty.length) section.append(el("p", { class: "empty" }, `Not enough walks yet: ${empty.join("; ")}.`));
  if (t.waiting) section.append(el("p", { class: "empty" }, `${t.waiting} recent walk${t.waiting === 1 ? "" : "s"} not counted yet (counted 10 minutes after the walking stops).`));
  return section;
}

function card(p) {
  const others = people.filter((q) => q.id !== p.id);
  const picture = p.picture
    ? el("img", { class: "face", src: url(`/picture/${p.id}.bmp?n=${p.segments}`), alt: `Face picture of ${label(p)}`, width: 112, height: 112 })
    : el("div", { class: "noface" }, "no picture");

  const badges = el("div", { class: "badges" });
  if (p.confirmed) badges.append(el("span", { class: "badge ok" }, p.ignored ? "confirmed" : "confirmed, scored"));
  else badges.append(el("span", { class: "badge" }, `seen in ${p.segments} of 3 segments`));
  if (p.ignored) badges.append(el("span", { class: "badge warn" }, "ignored (visitor)"));
  if (!p.name) badges.append(el("span", { class: "badge warn" }, `forgotten after ${day(p.lastSeen + EXPIRE_DAYS * 86400)} unless named`));

  const nameInput = el("input", { type: "text", maxlength: 60, value: p.name, placeholder: "Name", "aria-label": `Name for ${p.id}` });
  const nameForm = el("form", {
    onsubmit: (ev) => {
      ev.preventDefault();
      const name = nameInput.value.trim();
      command("name", p.id, name, name ? `${p.id} is now named.` : `${p.id}'s name is cleared.`);
    },
  }, nameInput, el("button", { class: "primary", type: "submit" }, p.name ? "Rename" : "Name"));

  // Height in cm on the page, metres to gait-resmgr; it only turns speed into m/s.
  const cm = p.heightMetres ? Math.round(p.heightMetres * 100) : "";
  const heightInput = el("input", { type: "number", min: 100, max: 250, step: 1, value: cm, placeholder: "Height", "aria-label": `Height of ${p.id} in cm` });
  const heightForm = el("form", {
    onsubmit: (ev) => {
      ev.preventDefault();
      const text = heightInput.value.trim();
      if (text === "") {
        if (!p.heightMetres) { say("Type a height in cm, 100 to 250.", "error"); return; }
        command("height", p.id, "0", `${p.id}'s height is cleared.`);
        return;
      }
      const v = Number(text);
      if (!Number.isInteger(v) || v < 100 || v > 250) { say("Height in whole cm, 100 to 250.", "error"); return; }
      command("height", p.id, (v / 100).toFixed(2), `${p.id}'s height is set.`);
    },
  }, heightInput, el("span", { class: "unit" }, "cm"), el("button", { type: "submit" }, "Set height"));

  const into = el("select", { "aria-label": `Merge ${p.id} into` },
    el("option", { value: "" }, "same person as…"),
    ...others.map((q) => el("option", { value: q.id }, label(q))));
  const mergeForm = el("form", {
    onsubmit: (ev) => {
      ev.preventDefault();
      const target = people.find((q) => q.id === into.value);
      if (!target) { say("Choose whom to merge with.", "error"); return; }
      if (!confirm(`Merge ${label(p)} into ${label(target)}?\n\nThey become one person, ${target.id}. This cannot be undone.`)) return;
      command("merge", p.id, target.id, `${p.id} merged into ${target.id}.`);
    },
  }, into, el("button", { type: "submit", disabled: others.length === 0 }, "Merge"));

  const ignore = el("button", {
    type: "button",
    onclick: () => command(p.ignored ? "unignore" : "ignore", p.id, "", p.ignored ? `${p.id} is scored again.` : `${p.id} is ignored.`),
  }, p.ignored ? "Unignore" : "Ignore (visitor)");
  const remove = el("button", {
    type: "button", class: "danger",
    onclick: () => {
      if (!confirm(`Remove ${label(p)}?\n\nTheir face signature, picture and walks are deleted. If they are seen again they come back as a new entry. This cannot be undone.`)) return;
      command("remove", p.id, "", `${p.id} removed.`);
    },
  }, "Remove");

  const controls = el("div", { class: "controls" },
    el("div", { class: "top" }, picture,
      el("div", { class: "who" },
        el("div", { class: "name" + (p.name ? "" : " unnamed") }, p.name || "not named"),
        el("div", { class: "id" }, p.id),
        el("div", { class: "facts" }, `${p.segments} segment${p.segments === 1 ? "" : "s"} · first ${when(p.firstSeen)} · last ${when(p.lastSeen)}`),
        el("div", { class: "facts" }, p.heightMetres ? `height ${p.heightMetres.toFixed(2)} m` : "height not set"),
        badges)),
    nameForm, heightForm, mergeForm, el("div", { class: "row" }, ignore, remove));
  const trend = trendSection(p);
  return el("section", { class: "card" + (p.ignored ? " ignored" : "") + (trend ? " scored" : ""), "aria-label": label(p) }, controls, trend);
}

// The trends of the scored people (confirmed, not ignored); a failure is kept per person.
async function loadTrends() {
  const scored = people.filter((p) => p.confirmed && !p.ignored);
  const got = await Promise.all(scored.map(async (p) => {
    try {
      const r = await fetch(url(`/api/trend/${p.id}`));
      if (!r.ok) throw new Error((await r.text()).trim() || `HTTP ${r.status}`);
      return [p.id, await r.json()];
    } catch (e) {
      return [p.id, e];
    }
  }));
  trends = Object.fromEntries(got);
}

async function load(force) {
  try {
    const [s, r] = await Promise.all([fetch(url("/api/status")), fetch(url("/api/people"))]);
    document.getElementById("status").textContent = s.ok ? (await s.text()).trim() : `status: HTTP ${s.status}`;
    if (!r.ok) throw new Error((await r.text()).trim() || `HTTP ${r.status}`);
    people = await r.json();
    await loadTrends();
  } catch (e) {
    say(`Cannot read the people: ${e.message}`, "error");
    return;
  }
  // ignored people (visitors) last, otherwise newest sighting first; a name being typed is not
  // wiped by the 30 s refresh
  const focused = document.activeElement;
  if (!force && focused && focused.tagName === "INPUT" && focused.value !== focused.defaultValue) return;
  people.sort((a, b) => (a.ignored === b.ignored ? b.lastSeen - a.lastSeen : a.ignored ? 1 : -1));
  const list = document.getElementById("people");
  list.replaceChildren(...(people.length ? people.map(card) : [el("p", { class: "note" }, "Nobody recognised yet.")]));
}

load();
setInterval(() => { if (!busy) load(); }, 30000);
