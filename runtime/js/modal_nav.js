// SPDX-License-Identifier: AGPL-3.0-only
// The game's modal windows with buttons (login or register, the login and registration forms,
// change password, rename, notices) are made for a pointer: in a browser one clicks a field or a
// button. On the console that meant tapping the screen. Here they get a cursor for the D-pad:
//   UP / DOWN / LEFT / RIGHT  move over the visible fields and buttons (the one under the cursor is tinted)
//   CROSS (the game's action) a field: focus it, which opens the keyboard (js/input.js); a button: its
//                             own pointerdown handler, as a tap would run
//   CIRCLE (cancel)           the window's cancel action, if it has one
//   submit (START held)       left to the game: a form sends itself
// After the keyboard closes the cursor follows: the next field, or the first button after the last
// field (so the login is: name, password, CROSS), or the same field when the keyboard was cancelled.
// The game is not changed: each handler object's processInput is wrapped when its window is first
// shown, found by the members the game's ModalUiHandler and FormModalUiHandler have (buttonBgs,
// modalContainer, inputs, inputContainers). If those are renamed by an update nothing is wrapped
// and the windows work by touch as before. An error in here hands the button to the game's own code.
// The idea and the member names are from silvershadowkat/pokerogue-nx (runtime/js/modal-controls.js,
// AGPL-3.0), which did this for the Switch.
(function (g) {
  "use strict";
  const rt = g.__rt, N = g.__native;
  // The game's Button enum (src/enums/buttons.ts), unchanged since 2024.
  const UP = 0, DOWN = 1, LEFT = 2, RIGHT = 3, SUBMIT = 4, ACTION = 5, CANCEL = 6;
  const TINT = 0xffd75e;
  const states = new WeakMap(); // handler -> { index, tinted }
  let scene = null, current = null, warned = false;

  function shown(o) {
    if (!o) return false;
    for (let n = o; n; n = n.parentContainer) if (n.visible === false || n.alpha === 0 || n.active === false) return false;
    return true;
  }

  // The window's controls in reading order: fields, then buttons.
  function controls(h) {
    const out = [];
    const inputs = h.inputs || [], boxes = h.inputContainers || [];
    for (let i = 0; i < inputs.length; i++) {
      const input = inputs[i], box = boxes[i], node = input && input.node;
      if (!input || !shown(box) || (node && (node.readOnly || node.disabled))) continue;
      if (typeof input.setFocus !== "function") continue;
      out.push({ node, visual: box.list && box.list[0], run: () => input.setFocus() });
    }
    for (const bg of h.buttonBgs || []) {
      if (!shown(bg) || (bg.input && bg.input.enabled === false)) continue;
      out.push({ node: null, visual: bg, run: () => bg.emit("pointerdown") });
    }
    return out;
  }

  function setTint(o, on) {
    if (!o) return;
    if (on) { if (typeof o.setTint === "function") o.setTint(TINT); else if ("tint" in o) o.tint = TINT; }
    else if (typeof o.clearTint === "function") o.clearTint(); else if ("tint" in o) o.tint = 0xffffff;
  }

  function paint(st, list) {
    if (st.index >= list.length) st.index = list.length - 1;
    if (st.index < 0) st.index = 0;
    const target = list.length ? list[st.index].visual : null;
    if (st.tinted && st.tinted !== target) setTint(st.tinted, false);
    if (target) setTint(target, true);
    st.tinted = target || null;
  }

  function unpaint(h) {
    const st = h && states.get(h);
    if (st && st.tinted) { setTint(st.tinted, false); st.tinted = null; }
  }

  // The window takes input: it is the UI's handler, open, and not moving in or out.
  function ready(h) {
    const ui = scene.ui;
    return ui.getHandler() === h && h.active && !ui.overlayActive && shown(h.modalContainer) &&
      scene.tweens.getTweensOf(h.modalContainer).length === 0;
  }

  function press(h, st, button, original) {
    if (!scene || !ready(h)) return original.call(h, button);
    const list = controls(h);
    if (!list.length) return original.call(h, button);
    if (button === UP || button === LEFT || button === DOWN || button === RIGHT) {
      const step = button === UP || button === LEFT ? -1 : 1;
      st.index = (st.index + step + list.length) % list.length;
      paint(st, list);
      return true;
    }
    if (button === ACTION) {
      paint(st, list);
      list[st.index].run();
      return true;
    }
    if (button === CANCEL && typeof h.cancelAction === "function") {
      h.cancelAction();
      return true;
    }
    return original.call(h, button); // submit and everything else: the game's
  }

  function attach(h) {
    let st = states.get(h);
    if (st) return st;
    st = { index: 0, tinted: null };
    states.set(h, st);
    const original = h.processInput;
    h.processInput = function (button) {
      try { return press(this, st, button, original); }
      catch (e) {
        if (!warned) { warned = true; N.log("[modal_nav] " + (e && e.stack || e)); }
        return original.call(this, button);
      }
    };
    return st;
  }

  // js/input.js, when the keyboard closes: el is the field it was for, next the field it opens
  // next (or null), ok whether the text was accepted.
  rt.onFormTextDone = (el, next, ok) => {
    try {
      const h = current, st = h && states.get(h);
      if (!st || !scene || scene.ui.getHandler() !== h) return;
      const list = controls(h);
      let i = list.findIndex((c) => c.node === (ok && next ? next : el));
      if (ok && !next) {
        // The last field of its group: on to the next field if there is one, else the first button.
        const after = i >= 0 && list[i + 1] && list[i + 1].node ? i + 1 : list.findIndex((c) => !c.node);
        if (after >= 0) i = after;
      }
      if (i >= 0) st.index = i;
      paint(st, list);
    } catch (e) { /* the cursor stays where it was */ }
  };

  rt.frameHooks.push(() => {
    try {
      const game = rt.renderer && rt.renderer.game;
      const battle = game && game.scene && game.scene.getScene("battle");
      const ui = battle && battle.ui;
      if (!ui || typeof ui.getHandler !== "function") return;
      scene = battle;
      const h = ui.getHandler();
      const modal = h && h.active && Array.isArray(h.buttonBgs) && h.buttonBgs.length && shown(h.modalContainer) &&
        typeof h.processInput === "function";
      if (!modal) {
        if (current) { unpaint(current); current = null; }
        return;
      }
      const st = attach(h);
      if (current !== h) {
        if (current) unpaint(current);
        current = h;
        st.index = 0;
      }
      paint(st, controls(h)); // every frame: the game shows and hides buttons while a window is open
    } catch (e) {
      if (!warned) { warned = true; N.log("[modal_nav] " + (e && e.stack || e)); }
    }
  });
  rt.modalNav = { controls, states }; // tests
})(globalThis);
