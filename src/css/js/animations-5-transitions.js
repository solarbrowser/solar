/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// CSS Transitions: CSSTransition, TransitionEvent, and the transitions that a change of style starts, retargets and cancels.
(function () {
  'use strict';
  const S = globalThis.__solarAnim;
  const N = S.natives;
  const slots = S.animationSlots;

  class TransitionEvent extends Event {
    constructor(type, init = {}) {
      super(type, init);
      const dict = init === null || init === undefined ? {} : init;
      slots.set(this, {
        propertyName: dict.propertyName === undefined ? '' : String(dict.propertyName),
        elapsedTime: dict.elapsedTime === undefined ? 0 : Number(dict.elapsedTime),
        pseudoElement: dict.pseudoElement === undefined ? '' : String(dict.pseudoElement),
        animation: dict.animation === undefined ? null : dict.animation,
      });
    }
    get animation() {
      return slots.get(this).animation;
    }
    get propertyName() {
      return slots.get(this).propertyName;
    }
    get elapsedTime() {
      return slots.get(this).elapsedTime;
    }
    get pseudoElement() {
      return slots.get(this).pseudoElement;
    }
  }
  Object.defineProperty(TransitionEvent.prototype, Symbol.toStringTag, { value: 'TransitionEvent', configurable: true });
  globalThis.TransitionEvent = TransitionEvent;

  class CSSTransition extends Animation {
    constructor(effect, timeline) {
      if (!S.constructAllowed()) throw new TypeError('Illegal constructor');
      super(effect, timeline);
    }
    get transitionProperty() {
      return S.slotOf(this).transitionProperty;
    }
  }
  Object.defineProperty(CSSTransition.prototype, Symbol.toStringTag, { value: 'CSSTransition', configurable: true });
  globalThis.CSSTransition = CSSTransition;

  // ---- Reading style ----

  const readList = (el, pseudo, property) => {
    const text = N.read(el, pseudo, property);
    if (text === null || text === '') return [];
    return S.splitTop(text);
  };
  const at = (list, i, fallback) => (list.length ? list[i % list.length] : fallback);

  let allNames = null;
  const everyProperty = () => {
    if (allNames) return allNames;
    allNames = [...getComputedStyle(document.documentElement)].filter((name) => {
      if (name.startsWith('transition') || name.startsWith('animation') || name.startsWith('--')) return false;
      // A logical property is another name for a physical one, which is what changes.
      if (/(^|-)(inline|block)(-|$)/.test(name) || /^border-(start|end)-/.test(name)) return false;
      return N.kind(name) === 1;
    });
    return allNames;
  };

  const expandNow = (lower) => {
    if (lower === 'all') return everyProperty();
    if (lower.startsWith('--')) return [];
    const kind = N.kind(lower);
    if (kind === 1) return [lower];
    if (kind === 2) {
      const pairs = S.declare(lower, 'inherit');
      return pairs ? pairs.map(([n]) => n) : [];
    }
    return [];
  };

  // (What a name comes to is told to the engine once: it decides by that, for the elements nothing animates, whether anything is to be done.)
  const told = new Set();
  const expand = (name) => {
    const lower = name.toLowerCase();
    const result = expandNow(lower);
    if (N.registerExpansion && !told.has(lower) && !lower.startsWith('--')) {
      told.add(lower);
      N.registerExpansion(lower, result);
    }
    return result;
  };

  // The transitions the style of the element asks for: property → { duration, delay, timing, behavior, index }.
  const readTransitions = (el, pseudo) => {
    const result = new Map();
    const durations = readList(el, pseudo, 'transition-duration');
    const delays = readList(el, pseudo, 'transition-delay');
    // A transition needs a time to run for, which most elements have none of.
    const count = Math.max(durations.length, delays.length);
    let timed = false;
    for (let i = 0; i < count; i++) {
      if (S.parseTime(at(durations, i, '0s')) + S.parseTime(at(delays, i, '0s')) > 0) timed = true;
    }
    if (!timed) return result;
    const properties = readList(el, pseudo, 'transition-property');
    if (!properties.length || (properties.length === 1 && properties[0].toLowerCase() === 'none')) return result;
    const timings = readList(el, pseudo, 'transition-timing-function');
    const behaviors = readList(el, pseudo, 'transition-behavior');
    properties.forEach((name, index) => {
      const params = {
        duration: S.parseTime(at(durations, index, '0s')),
        delay: S.parseTime(at(delays, index, '0s')),
        timing: at(timings, index, 'ease'),
        behavior: at(behaviors, index, 'normal'),
        index,
      };
      for (const property of expand(name)) result.set(property, params);
    });
    return result;
  };

  // ---- Starting and ending ----

  const running = new Map();  // element → pseudo → property → transition
  // What was seen of the properties (the value at the last change of style) is kept by the engine, with the element; the elements that have some are these:
  const seenElements = new Set();
  // Where the engine tells which of them had their style made again (N.watched), a flush looks at those and at the ones with a transition running (active), not at every one
  // it has seen: a page of code with a transition on each of its eight thousand cells went through all of them, and asked each its epoch, at every hover. The ones seen
  // since the last flush are looked at once (newlySeen), as the walk over all of them did.
  const watching = !!(N.watch && N.watched && N.removals && N.forgetGone);
  const active = new Set();
  const newlySeen = new Set();
  let removalsSeen = -1;
  const see = (el) => {
    if (seenElements.has(el)) return;
    seenElements.add(el);
    if (watching) {
      N.watch(el);
      newlySeen.add(el);
    }
  };

  const mapIn = (outer, el, pseudo) => {
    let byPseudo = outer.get(el);
    if (!byPseudo) outer.set(el, (byPseudo = new Map()));
    let inner = byPseudo.get(pseudo);
    if (!inner) byPseudo.set(pseudo, (inner = new Map()));
    return inner;
  };

  const canTransition = (property, before, after, behavior) => {
    if (property === 'visibility') return before === 'visible' || after === 'visible';
    if (N.interpolate(property, before, after, 0.5) !== null) return true;
    return behavior === 'allow-discrete';
  };

  const isRunning = (animation) => {
    const state = S.playStateOf(S.slotOf(animation));
    return state !== 'finished' && state !== 'idle';
  };

  const cancelTransition = (animation) => {
    S.cssCancelEvent(animation);
    S.cssAnimations.delete(animation);
    S.slotOf(animation).cssEvents = false;
    animation.cancel();
  };

  let order = 0;
  const startTransition = (el, pseudo, property, start, end, params, old) => {
    let { duration, delay } = params;
    let factor = 1;
    let adjustedStart = start;
    if (old) {
      const oldSlot = S.slotOf(old);
      const state = oldSlot.transition;
      if (state.reversingStart === end && duration + delay > 0) {
        const effectSlot = S.effectSlots.get(oldSlot.effect);
        const progress = S.effectComputed(effectSlot).progress;
        factor = Math.min(Math.max(Math.abs((progress === null ? 0 : progress) * state.factor + (1 - state.factor)), 0), 1);
        duration *= factor;
        if (delay < 0) delay *= factor;
        adjustedStart = state.endValue;
      }
    }
    const easing = S.parseEasing(params.timing) || S.parseEasing('ease');
    const effect = new S.KeyframeEffect(el, null, 0);
    const effectSlot = S.effectSlots.get(effect);
    const linear = S.parseEasing('linear');
    effectSlot.pseudo = pseudo ? '::' + pseudo : null;
    effectSlot.timing = { delay, endDelay: 0, fill: 'backwards', iterationStart: 0, iterations: 1, duration, direction: 'normal', easing: easing.text, easingFn: easing };
    effectSlot.keyframes = [
      { offset: 0, computedOffset: 0, easing: linear, composite: 'auto', values: new Map([[property, start]]) },
      { offset: 1, computedOffset: 1, easing: linear, composite: 'auto', values: new Map([[property, end]]) },
    ];
    // The two ends of a transition are computed values, taken when it starts: they are not worked out again (unless a script gives the effect other keyframes).
    effectSlot.alreadyComputed = effectSlot.keyframes;
    const animation = S.construct(CSSTransition, effect, S.documentTimeline);
    const aslot = S.slotOf(animation);
    aslot.category = 0;
    aslot.cssKind = 'transition';
    aslot.transitionProperty = property;
    aslot.owner = el;
    aslot.order = params.index;
    aslot.transition = { startValue: start, endValue: end, reversingStart: adjustedStart, factor };
    aslot.css = { pseudo, phase: 'idle', iteration: null };
    aslot.cssEvents = true;
    S.cssAnimations.add(animation);
    animation.play();
    return animation;
  };

  const pseudoCandidates = ['', 'before', 'after', 'marker'];

  S.transitionsUpdate = (el, pseudo) => {
    // Where nothing animates the element and nothing runs on it, the engine tells from the typed style whether there is anything to do: nearly always there is not.
    const runningHere = running.get(el);
    const runHere = runningHere && runningHere.get(pseudo);
    if (N.transitionsIdle) {
      // (With transitions running there, the engine is told where each is going; one that has ended is seen to here, by going through the element.)
      let ends = null;
      if (runHere && runHere.size) {
        ends = [];
        for (const [property, animation] of runHere) {
          if (!isRunning(animation)) {
            ends = undefined;
            break;
          }
          ends.push(property, S.slotOf(animation).transition.endValue);
        }
      }
      const idle = ends !== undefined && N.transitionsIdle(el, pseudo || '', S.registry.has(el) || ends ? S.touchedProperties(el, pseudo) : null, ends);
      // (2: the first look, which starts nothing, was seen to by the engine; what is kept here of an element that was gone through is kept.)
      if (idle === 2) {
        mapIn(running, el, pseudo);
        see(el);
        return;
      }
      if (idle) return;
    }
    let params = el.isConnected ? readTransitions(el, pseudo) : new Map();
    // An element with no box has no transitions, but for the one of display that takes the box away.
    if (params.size && !params.has('display') && !S.rendered(el)) params = new Map();
    if (!params.size && !(running.has(el) && running.get(el).has(pseudo))) return;
    const runMap = mapIn(running, el, pseudo);
    see(el);
    // What has ended is no longer running.
    for (const [property, animation] of [...runMap]) {
      if (!isRunning(animation)) runMap.delete(property);
    }
    // What the style does not ask for any longer is canceled.
    for (const [property, animation] of [...runMap]) {
      const p = params.get(property);
      if (!p || p.duration + p.delay <= 0) {
        cancelTransition(animation);
        runMap.delete(property);
      }
    }
    // Where nothing animates the element, only what is not what it was at the last look has anything to start (see __solarAnimChanged). With animations about, every property
    // is looked at, and what was kept for the comparison is let go: what was seen of them may be what an animation gave.
    const animated = S.registry.has(el) || runMap.size > 0;
    const names = animated ? (N.changed(el, pseudo || ''), params.keys()) : N.changed(el, pseudo || '', [...params.keys()]);
    for (const property of names) {
      const p = params.get(property);
      const after = S.afterChangeValue(el, pseudo, property);
      if (after === null || after === '') continue;
      // What an animation has hold of does not change with what is declared, so there is nothing to transition from.
      if (animated && after !== N.base(el, pseudo, property)) {
        N.seenSet(el, pseudo, property, after);
        continue;
      }
      const run = runMap.get(property);
      let before;
      if (run) before = S.appliedValue(el, pseudo, property);
      if (before === undefined || before === null) {
        const was = N.seen(el, pseudo, property);
        before = was !== undefined ? was : N.lastRead(el, pseudo, property);
      }
      N.seenSet(el, pseudo, property, after);
      // No style before this one (the first, or the element had no box): the starting style, if @starting-style gives one, is what it was.
      if ((before === null || before === undefined) && !run && N.starting(el, pseudo, 'display') !== 'none') before = N.starting(el, pseudo, property);
      if (before === null || before === undefined) continue;
      if (run) {
        if (S.slotOf(run).transition.endValue === after) continue;
      } else if (before === after) {
        continue;
      }
      if (p.duration + p.delay <= 0 || !canTransition(property, before, after, p.behavior)) {
        if (run) {
          cancelTransition(run);
          runMap.delete(property);
        }
        continue;
      }
      if (run) {
        cancelTransition(run);
        runMap.delete(property);
      }
      runMap.set(property, startTransition(el, pseudo, property, before, after, p, run));
      active.add(el);
    }
    // A property no longer asked for has nothing to start from next time.
    N.seenKeep(el, pseudo, [...params.keys()]);
  };

  // The elements a flush looks at: those with a transition running, and those that have been seen with one whose style has been made again since (the others are as they were:
  // there is nothing to start, and what was read of them is what they change from).
  const processedEpoch = new WeakMap();
  S.transitionElements = () => {
    const out = new Set();
    const idle = (el) => {
      if (out.has(el)) return;
      const epoch = N.epoch ? N.epoch(el) : 0;
      if (!epoch || processedEpoch.get(el) !== epoch) out.add(el);
    };
    if (watching) {
      for (const el of active) {
        const byPseudo = running.get(el);
        let any = false;
        if (byPseudo) for (const runMap of byPseudo.values()) if (runMap.size) { any = true; break; }
        if (any) out.add(el);
        else active.delete(el);
      }
      const watched = N.watched();
      for (let i = 0; i < watched.length; i += 2) {
        const el = watched[i];
        if (running.has(el) || seenElements.has(el)) idle(el);
        else if (watched[i + 1]) {
          // (One the engine saw to alone on its first look, whose style has been made again since: it is among those seen from now on, as if script had seen to it then.)
          mapIn(running, el, '');
          seenElements.add(el);
          N.watch(el);
          out.add(el);
        }
      }
      for (const el of newlySeen) if (running.has(el) || seenElements.has(el)) idle(el);
      newlySeen.clear();
    } else {
      for (const [el, byPseudo] of running) {
        for (const runMap of byPseudo.values()) {
          if (runMap.size) { out.add(el); break; }
        }
      }
      for (const el of running.keys()) idle(el);
      for (const el of seenElements) idle(el);
    }
    for (const el of out) processedEpoch.set(el, N.epoch ? N.epoch(el) : 0);
    return out;
  };

  // An element the engine saw to on its first look, as transitionsUpdate would have left it.
  S.transitionsSeenByEngine = (el, pseudo, epoch) => {
    if (watching) return;  // (the engine keeps it, and tells when its style is made again)
    mapIn(running, el, pseudo);
    seenElements.add(el);
    processedEpoch.set(el, epoch);
  };

  // Elements that have gone lose their transitions.
  S.transitionsCleanup = (liveElements) => {
    // (Nothing can have gone where no node was taken out of its parent since the last look.)
    if (watching) {
      const removals = N.removals();
      if (removals === removalsSeen) return;
      removalsSeen = removals;
      N.forgetGone();
    }
    for (const [el, byPseudo] of [...running]) {
      // (An element that is in the document and was not looked at this time had nothing to look at: it is not gone.)
      if (el.isConnected) continue;
      for (const runMap of byPseudo.values()) for (const animation of runMap.values()) if (isRunning(animation)) cancelTransition(animation);
      running.delete(el);
      seenElements.delete(el);
      active.delete(el);
      newlySeen.delete(el);
      // What was read of it before is not what it changes from when it comes back.
      if (!el.isConnected) N.forget(el);
    }
  };
})();
