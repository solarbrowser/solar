// Observables (https://wicg.github.io/observable/): a value producer that runs when subscribed, its operators, and EventTarget.when().
(() => {
  "use strict";
  if (typeof AbortController !== "function" || "Observable" in globalThis) return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const key = Symbol("subscriber");
  const report = (error) => { if (typeof reportError === "function") reportError(error); else setTimeout(() => { throw error; }, 0); };

  class Subscriber {
    #controller = new AbortController();
    #observers = new Set();
    #teardowns = [];
    #active = true;
    constructor(token) { if (token !== key) throw new TypeError("Illegal constructor"); }
    get active() { return this.#active; }
    get signal() { return this.#controller.signal; }
    next(value) {
      if (!this.#active) return;
      for (const o of [...this.#observers]) if (o.next) { try { o.next(value); } catch (e) { report(e); } }
    }
    error(error) {
      if (!this.#active) { report(error); return; }
      const observers = [...this.#observers];
      this.#close(error);
      let handled = false;
      for (const o of observers) if (o.error) { handled = true; try { o.error(error); } catch (e) { report(e); } }
      if (!handled) report(error);
    }
    complete() {
      if (!this.#active) return;
      const observers = [...this.#observers];
      this.#close();
      for (const o of observers) if (o.complete) { try { o.complete(); } catch (e) { report(e); } }
    }
    addTeardown(teardown) {
      if (typeof teardown !== "function") throw new TypeError("Failed to execute 'addTeardown' on 'Subscriber': The callback provided as parameter 1 is not a function.");
      if (this.#active) this.#teardowns.push(teardown); else teardown();
    }
    #close(reason) {
      this.#active = false;
      this.#controller.abort(reason);
      for (const teardown of this.#teardowns.splice(0).reverse()) { try { teardown(); } catch (e) { report(e); } }
    }
    // One more observer; it leaves when its signal says so, and the producer stops when the last has left.
    static add(subscriber, observer, signal) {
      if (!subscriber.#active) return;
      subscriber.#observers.add(observer);
      if (signal) signal.addEventListener("abort", () => {
        subscriber.#observers.delete(observer);
        if (!subscriber.#observers.size && subscriber.#active) subscriber.#close(signal.reason);
      }, { once: true });
    }
  }
  const addObserver = Subscriber.add;
  delete Subscriber.add;

  class Observable {
    #producer; #running = null;
    constructor(producer) {
      if (typeof producer !== "function") throw new TypeError("Failed to construct 'Observable': The callback provided as parameter 1 is not a function.");
      this.#producer = producer;
    }
    subscribe(observer = {}, options = {}) {
      const record = typeof observer === "function" ? { next: observer } : observer || {};
      const signal = options.signal;
      if (signal && signal.aborted) return;
      if (this.#running && this.#running.active) { addObserver(this.#running, record, signal); return; }
      const subscriber = this.#running = new Subscriber(key);
      addObserver(subscriber, record, signal);
      try { this.#producer(subscriber); } catch (e) { subscriber.error(e); }
    }
    static from(value) {
      if (value instanceof Observable) return value;
      if (value === null || value === undefined) throw new TypeError("Failed to execute 'from' on 'Observable': Cannot convert value to an Observable.");
      if (typeof value[Symbol.asyncIterator] === "function") {
        return new Observable(async (s) => {
          const iterator = value[Symbol.asyncIterator]();
          s.addTeardown(() => { if (iterator.return) iterator.return(); });
          try { for (let step; s.active && !(step = await iterator.next()).done;) s.next(step.value); s.complete(); } catch (e) { s.error(e); }
        });
      }
      if (typeof value[Symbol.iterator] === "function") return new Observable((s) => { for (const v of value) { if (!s.active) return; s.next(v); } s.complete(); });
      if (typeof value.then === "function") return new Observable((s) => { value.then((v) => { s.next(v); s.complete(); }, (e) => s.error(e)); });
      throw new TypeError("Failed to execute 'from' on 'Observable': Cannot convert value to an Observable.");
    }
    // (An operator is an observable that subscribes to this one while it is subscribed to.)
    #derive(wire) {
      return new Observable((out) => {
        const handlers = wire(out);
        this.subscribe({ next: handlers.next, error: handlers.error || ((e) => out.error(e)), complete: handlers.complete || (() => out.complete()) }, { signal: out.signal });
      });
    }
    #call(out, fn) { try { return { value: fn() }; } catch (e) { out.error(e); return null; } }
    map(mapper) { return this.#derive((out) => { let i = 0; return { next: (v) => { const r = this.#call(out, () => mapper(v, i++)); if (r) out.next(r.value); } }; }); }
    filter(predicate) { return this.#derive((out) => { let i = 0; return { next: (v) => { const r = this.#call(out, () => predicate(v, i++)); if (r && r.value) out.next(v); } }; }); }
    take(count) {
      return new Observable((out) => {
        let left = Number(count) || 0;
        if (left <= 0) { out.complete(); return; }
        this.subscribe({ next: (v) => { out.next(v); if (--left === 0) out.complete(); }, error: (e) => out.error(e), complete: () => out.complete() }, { signal: out.signal });
      });
    }
    drop(count) { return this.#derive((out) => { let left = Number(count) || 0; return { next: (v) => { if (left > 0) left--; else out.next(v); } }; }); }
    takeUntil(notifier) {
      return new Observable((out) => {
        Observable.from(notifier).subscribe({ next: () => out.complete(), error: () => out.complete() }, { signal: out.signal });
        if (out.active) this.subscribe({ next: (v) => out.next(v), error: (e) => out.error(e), complete: () => out.complete() }, { signal: out.signal });
      });
    }
    inspect(observer = {}) {
      const record = typeof observer === "function" ? { next: observer } : observer;
      return this.#derive((out) => ({
        next: (v) => { if (!record.next || this.#call(out, () => record.next(v))) out.next(v); },
        error: (e) => { if (!record.error || this.#call(out, () => record.error(e))) out.error(e); },
        complete: () => { if (!record.complete || this.#call(out, () => record.complete())) out.complete(); },
      }));
    }
    catch(callback) {
      return new Observable((out) => {
        this.subscribe({
          next: (v) => out.next(v), complete: () => out.complete(),
          error: (e) => { const r = this.#call(out, () => Observable.from(callback(e))); if (r) r.value.subscribe({ next: (v) => out.next(v), error: (e2) => out.error(e2), complete: () => out.complete() }, { signal: out.signal }); },
        }, { signal: out.signal });
      });
    }
    finally(callback) { return new Observable((out) => { out.addTeardown(callback); this.subscribe({ next: (v) => out.next(v), error: (e) => out.error(e), complete: () => out.complete() }, { signal: out.signal }); }); }
    flatMap(mapper) {
      return new Observable((out) => {
        const queue = [];
        let index = 0, busy = false, done = false;
        const run = (value) => {
          busy = true;
          const r = this.#call(out, () => Observable.from(mapper(value, index++)));
          if (r) r.value.subscribe({ next: (v) => out.next(v), error: (e) => out.error(e), complete: () => { busy = false; if (queue.length) run(queue.shift()); else if (done) out.complete(); } }, { signal: out.signal });
        };
        this.subscribe({ next: (v) => { if (busy) queue.push(v); else run(v); }, error: (e) => out.error(e), complete: () => { done = true; if (!busy && !queue.length) out.complete(); } }, { signal: out.signal });
      });
    }
    switchMap(mapper) {
      return new Observable((out) => {
        let inner = null, index = 0, done = false;
        this.subscribe({
          next: (value) => {
            if (inner) inner.abort();
            const mine = inner = new AbortController();
            const r = this.#call(out, () => Observable.from(mapper(value, index++)));
            if (r) r.value.subscribe({ next: (v) => out.next(v), error: (e) => out.error(e), complete: () => { if (inner === mine) { inner = null; if (done) out.complete(); } } }, { signal: AbortSignal.any([out.signal, mine.signal]) });
          },
          error: (e) => out.error(e),
          complete: () => { done = true; if (!inner) out.complete(); },
        }, { signal: out.signal });
      });
    }
    // The operators that give a promise: `visit` says what each value does, `end` what the completion resolves to.
    #consume(options, visit, end) {
      return new Promise((resolve, reject) => {
        const controller = new AbortController();
        const signal = options && options.signal ? AbortSignal.any([options.signal, controller.signal]) : controller.signal;
        if (signal.aborted) { reject(signal.reason); return; }
        if (options && options.signal) options.signal.addEventListener("abort", () => reject(options.signal.reason), { once: true });
        const done = (value) => { resolve(value); controller.abort(); };
        this.subscribe({
          next: (v) => { try { visit(v, done); } catch (e) { reject(e); controller.abort(e); } },
          error: reject,
          complete: () => end(resolve, reject),
        }, { signal });
      });
    }
    toArray(options) { const all = []; return this.#consume(options, (v) => all.push(v), (resolve) => resolve(all)); }
    forEach(callback, options) { let i = 0; return this.#consume(options, (v) => callback(v, i++), (resolve) => resolve(undefined)); }
    first(options) { return this.#consume(options, (v, done) => done(v), (_, reject) => reject(new RangeError("No values in Observable"))); }
    last(options) { let has = false, last; return this.#consume(options, (v) => { has = true; last = v; }, (resolve, reject) => (has ? resolve(last) : reject(new RangeError("No values in Observable")))); }
    find(predicate, options) { let i = 0; return this.#consume(options, (v, done) => { if (predicate(v, i++)) done(v); }, (resolve) => resolve(undefined)); }
    some(predicate, options) { let i = 0; return this.#consume(options, (v, done) => { if (predicate(v, i++)) done(true); }, (resolve) => resolve(false)); }
    every(predicate, options) { let i = 0; return this.#consume(options, (v, done) => { if (!predicate(v, i++)) done(false); }, (resolve) => resolve(true)); }
    reduce(reducer, ...rest) {
      const options = rest[1];
      let has = rest.length > 0 && rest[0] !== undefined, acc = rest[0], i = 0;
      return this.#consume(options, (v) => { if (has) acc = reducer(acc, v, i++); else { acc = v; has = true; i++; } }, (resolve, reject) => (has ? resolve(acc) : reject(new TypeError("Reduce of empty Observable with no initial value"))));
    }
  }
  for (const [name, C] of [["Observable", Observable], ["Subscriber", Subscriber]]) {
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
  }
  if (typeof EventTarget === "function") {
    define(EventTarget.prototype, "when", { when(type, options = {}) {
      const target = this || globalThis;
      return new Observable((s) => { target.addEventListener(String(type), (event) => s.next(event), { capture: !!options.capture, passive: options.passive, signal: s.signal }); });
    } }.when);
  }
})();
