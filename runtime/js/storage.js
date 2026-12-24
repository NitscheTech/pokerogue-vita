// SPDX-License-Identifier: AGPL-3.0-only
// localStorage / sessionStorage and document.cookie, persisted as JSON files in the data dir.
// Writes are batched: at most once per second, and the files are replaced atomically; the file a
// write replaces stays as <file>.bak.
(function (g) {
  "use strict";
  const N = g.__native, rt = g.__rt;

  function parse(s) {
    const v = JSON.parse(s);
    if (!v || typeof v !== "object" || Array.isArray(v)) throw new Error("not an object");
    return v;
  }
  // A file that is there but can't be used (damaged, empty, unreadable) is never written over: the
  // offline game's saves exist nowhere else. It is moved to <file>.bad, and the backup (the file
  // the last write replaced) is loaded in its place. The backup is also what is left when the app
  // died between a write's two renames.
  function load(file) {
    let why = "";
    try {
      const s = N.readFile(file);
      if (s) return parse(s);
      if (s === "") why = "empty";
    } catch (e) { why = String(e); }
    const kept = !!N.renameFile && N.renameFile(file, file + ".bad");
    if (kept && !why) why = "can't be read";
    let data = null;
    try {
      const s = N.readFile(file + ".bak");
      if (s) { data = parse(s); N.writeFile(file, s); } // at once: the next write's backup is this, not a damaged file
    } catch (e) { N.log("[storage] " + file + ".bak unreadable: " + e); }
    if (why || data) {
      N.log("[storage] " + file + (why ? " unusable (" + why + ")" : " missing") + (kept ? ", kept as " + file + ".bad" : "") +
        (data ? "; loaded its backup" : "; no usable backup, starting empty"));
      // told once the game draws (a dialog over it)
      if (N.notice) (rt.storageNotices || (rt.storageNotices = [])).push(data
        ? "Some saved data (" + file + ") was damaged or missing.\nThe copy from just before the last save was loaded."
        : "Some saved data (" + file + ") was damaged and couldn't be loaded.\nIt is kept as " + file + ".bad in " + N.dataDir + ".");
    }
    return data || {};
  }
  const dirty = new Set();
  let lastFlush = 0;
  const writers = {};
  // The files are written by a thread of the host's (writeFileLater), not this one: on the Vita a
  // write took 300 ms. A forced flush (before a restart) waits until they are on the card.
  const write = N.writeFileLater || N.writeFile;
  function flush(force) {
    const now = N.now();
    if (!force && now - lastFlush < 1000) return;
    lastFlush = now;
    // A file that couldn't be handed over stays dirty and goes again with the next flush, instead of
    // waiting for the game's next change to it (a failed write on the card is retried by the
    // writer thread, js_host.c).
    for (const f of dirty) {
      if (write(f, JSON.stringify(writers[f]()), true)) dirty.delete(f);
      else N.log("[storage] failed to write " + f);
    }
    if (force && N.waitWrites) N.waitWrites();
  }
  rt.frameHooks.push(() => {
    if (dirty.size) flush(false);
    if (rt.storageNotices && rt.storageNotices.length) N.notice(rt.storageNotices.splice(0).join("\n\n"));
  });
  rt.flushStorage = () => flush(true);

  // The game's "Gamepad Support" setting (settings -> gamepad.enabled) makes it ignore every button.
  // Buttons are the only controls here (no keyboard, and the game's touch buttons are HTML the
  // runtime doesn't draw), so switched off on the console it could only be undone by editing the
  // file on the card (the fork owner's console, 2026-12-21). It is stored and read as on;
  // js/bootstrap.js puts the running game's switch back. `__rt.keepGamepadSupport = false`: as published.
  function keepGamepad(text) {
    if (rt.keepGamepadSupport === false || text.indexOf('"enabled":false') < 0) return text;
    try {
      const v = JSON.parse(text);
      if (!v || !v.gamepad || v.gamepad.enabled !== false) return text;
      v.gamepad.enabled = true;
      N.log("[input] the game's Gamepad Support setting was off: kept on, buttons are the only controls here");
      return JSON.stringify(v);
    } catch (e) { return text; }
  }
  function makeStorage(file) {
    const data = file ? new Map(Object.entries(load(file))) : new Map();
    if (file && data.has("settings")) {
      const kept = keepGamepad(data.get("settings"));
      if (kept !== data.get("settings")) data.set("settings", kept), dirty.add(file);
    }
    if (file) writers[file] = () => Object.fromEntries(data);
    const touch = () => { if (file) dirty.add(file); };
    const api = {
      getItem(k) { k = String(k); return data.has(k) ? data.get(k) : null; },
      setItem(k, v) {
        k = String(k);
        data.set(k, file && k === "settings" ? keepGamepad(String(v)) : String(v));
        touch();
        if (file && k.startsWith("sessionData") && N.gcAtSave) N.gcAtSave(); // the run saved (main.c gc_at_save)
      },
      removeItem(k) { data.delete(String(k)); touch(); },
      clear() { data.clear(); touch(); },
      key(i) { return [...data.keys()][i] ?? null; },
      get length() { return data.size; },
    };
    // Property-style access (localStorage.foo) as in browsers.
    return new Proxy(api, {
      get(t, k) { if (k in t) return t[k]; return typeof k === "string" && data.has(k) ? data.get(k) : undefined; },
      set(t, k, v) { t.setItem(k, v); return true; },
      deleteProperty(t, k) { t.removeItem(k); return true; },
      has(t, k) { return k in t || data.has(k); },
      ownKeys() { return [...data.keys()]; },
      getOwnPropertyDescriptor(t, k) { return data.has(k) ? { enumerable: true, configurable: true, value: data.get(k) } : undefined; },
    });
  }
  // The offline game (local mode) keeps its saves in local storage: keep them apart from the
  // online game's settings.
  const offline = String(N.baseURL || "").startsWith("https://offline.invalid");
  g.localStorage = makeStorage(offline ? "localStorage-offline.json" : "localStorage.json");
  g.sessionStorage = makeStorage(null);
  g.Storage = function Storage() {};

  // ---------------------------------------------------------------- cookies
  // { name: { value, expires (ms epoch or 0 = session), domain } }
  const jar = load("cookies.json");
  writers["cookies.json"] = () => {
    const out = {};
    for (const [k, c] of Object.entries(jar)) if (c.expires) out[k] = c; // session cookies are not saved
    return out;
  };
  function expire() {
    const now = Date.now();
    for (const [k, c] of Object.entries(jar)) if (c.expires && c.expires <= now) delete jar[k];
  }
  Object.defineProperty(g.document, "cookie", {
    get() { expire(); return Object.entries(jar).map(([k, c]) => k + "=" + c.value).join("; "); },
    set(str) {
      const parts = String(str).split(";").map((s) => s.trim());
      const [nv, ...attrs] = parts;
      const i = nv.indexOf("=");
      if (i < 0) return;
      const name = nv.slice(0, i).trim(), value = nv.slice(i + 1).trim();
      let expires = 0, domain = "";
      for (const a of attrs) {
        const [k, v = ""] = a.split("=");
        const key = k.trim().toLowerCase();
        if (key === "expires") { const t = Date.parse(v); if (!isNaN(t)) expires = t; }
        else if (key === "max-age") expires = Date.now() + (+v) * 1000;
        else if (key === "domain") domain = v.trim();
      }
      if (expires && expires <= Date.now()) delete jar[name];
      else jar[name] = { value, expires, domain };
      dirty.add("cookies.json");
    },
    configurable: true,
  });
  // Cookie header for a request: only to the page's own site (pokerogue.net and its subdomains).
  const site = g.location.hostname.split(".").slice(-2).join(".");
  rt.cookieHeader = (url) => {
    let host;
    try { host = new URL(url).hostname; } catch { return ""; }
    if (host !== site && !host.endsWith("." + site)) return "";
    expire();
    return Object.entries(jar).map(([k, c]) => k + "=" + c.value).join("; ");
  };
})(globalThis);
