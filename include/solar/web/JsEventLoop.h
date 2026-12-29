/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <thread>

#include "solar/net/Loop.h"

namespace solar::web {

// Runs the network's event loop and a script engine's promise jobs and timers as one. The engine's
// timers are its own and the network's loop is another; this is what makes a timer fire while a
// fetch is waiting, and a fetch finish while a timer is pending.
class JsEventLoop {
 public:
  struct Hooks {
    // Runs every queued promise job: an Isolate's or Runtime's PerformMicrotaskCheckpoint.
    std::function<void()> checkpoint;
    // Fires the timers that are due, without waiting for any that are not.
    std::function<void()> runDueTimers;
    // Milliseconds until the next timer is due; none when there is no timer.
    std::function<std::optional<int64_t>()> nextTimerDelayMs;
  };

  JsEventLoop(net::Loop& loop, Hooks hooks) : loop_(loop), hooks_(std::move(hooks)) {}
  ~JsEventLoop() {
    if (armed_) loop_.CancelTimer(armed_);
  }

  JsEventLoop(const JsEventLoop&) = delete;
  JsEventLoop& operator=(const JsEventLoop&) = delete;

  // For FetchHost::Config::afterScript: the promise jobs script has queued, and the timers it set.
  void AfterScript() {
    hooks_.checkpoint();
    Arm();
  }

  // One turn for a program that has other things to do: the network's loop for at most `slice` (it returns at once when nothing is in flight), then
  // the promise jobs and the timers that are due.
  void Step(std::chrono::milliseconds slice) {
    Arm();
    const auto t0 = std::chrono::steady_clock::now();
    const net::Loop::TimerId stopper = loop_.PostDelayed(slice, [this] { loop_.Stop(); }, /*background=*/true);
    loop_.Run();
    loop_.CancelTimer(stopper);
    const auto t1 = std::chrono::steady_clock::now();
    hooks_.checkpoint();
    hooks_.runDueTimers();
    hooks_.checkpoint();
    networkMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
    scriptMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
  }
  // The same for a program that must not run script meanwhile (a font is waited for in the middle of working out a style, which holds references that script would undo): the
  // network's loop alone, and no timer of the page fires while it runs.
  void StepNetworkOnly(std::chrono::milliseconds slice) {
    if (armed_) loop_.CancelTimer(armed_);
    armed_ = 0;
    const net::Loop::TimerId stopper = loop_.PostDelayed(slice, [this] { loop_.Stop(); }, /*background=*/true);
    loop_.Run();
    loop_.CancelTimer(stopper);
    Arm();
  }
  // Where the time of Step went (for looking at it): in the network's loop, and in script (promise jobs and timers).
  double networkMs = 0, scriptMs = 0;

  // Runs until the network is quiet and no timer is pending, or `limit` has passed, or `done` says so (asked after each turn of script).
  void Run(std::chrono::milliseconds limit = std::chrono::hours(24), std::function<bool()> done = {}) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    done_ = std::move(done);
    struct Clear {
      JsEventLoop* loop;
      ~Clear() { loop->done_ = {}; }
    } clear{this};
    while (std::chrono::steady_clock::now() < deadline) {
      if (done_ && done_()) break;
      Arm();
      loop_.Run();  // the network's turn, until nothing is in flight
      hooks_.checkpoint();
      if (done_ && done_()) break;
      const std::optional<int64_t> delay = hooks_.nextTimerDelayMs();
      if (!delay) break;
      // Nothing is in flight but a timer is pending: wait for it, and run it.
      if (*delay > 0) std::this_thread::sleep_for(std::min(std::chrono::milliseconds(*delay), std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())));
      hooks_.runDueTimers();
      hooks_.checkpoint();
    }
  }

 private:
  // Has the network's loop wake for the next timer, so that one fires on time while it is busy. The
  // timer is a background one: it does not keep the loop running by itself.
  void Arm() {
    if (armed_) loop_.CancelTimer(armed_);
    armed_ = 0;
    const std::optional<int64_t> delay = hooks_.nextTimerDelayMs();
    if (!delay) return;
    armed_ = loop_.PostDelayed(std::chrono::milliseconds(*delay), [this] {
      armed_ = 0;
      hooks_.runDueTimers();
      hooks_.checkpoint();
      if (done_ && done_()) {
        loop_.Stop();
        return;
      }
      Arm();
    }, /*background=*/true);
  }

  net::Loop& loop_;
  Hooks hooks_;
  std::function<bool()> done_;  // (while Run runs: see there)
  net::Loop::TimerId armed_ = 0;
};

}  // namespace solar::web
