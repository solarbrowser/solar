/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <cstdio>
#include <cstdlib>
#include "solar/web/TimerHost.h"

#include <algorithm>
#include <vector>

namespace solar::web {

namespace qe = Quanta::Embed;

qe::TimerProvider TimerHost::Provider() {
  qe::TimerProvider provider;
  provider.schedule = [this](qe::Task task) { Schedule(std::move(task)); };
  provider.cancel = [this](qe::Realm*, int64_t id) {
    // A cancelled task is dropped when it comes up, which is when its handle is let go; the ones that are there for good
    // are those a realm cancelled, and the queue does not keep them long.
    for (auto it = queue_.begin(); it != queue_.end();) {
      if (it->second.Id() == id && it->second.IsCancelled()) it = queue_.erase(it);
      else ++it;
    }
  };
  return provider;
}

void TimerHost::DropRealm(qe::Realm* realm) {
  dropped_.insert(realm);
  for (auto it = queue_.begin(); it != queue_.end();) {
    if (it->second.GetRealm() == realm) {
      it->second.Cancel();
      it = queue_.erase(it);
    } else {
      ++it;
    }
  }
}

void TimerHost::Schedule(qe::Task task) {
  dropped_.erase(task.GetRealm());  // (an address can be a new realm's)
  double delay = std::max(0.0, task.DelayMs());
  // A timer nested five deep, or a repeating one that has run as often, waits at least four milliseconds. (A timer: a task posted for a message or another source is not
  // held back, however deep it was posted, as the timer initialization steps are a timer's alone. Each message of a port posted the next from the task of the one
  // before, and a thousand of them took four seconds.)
  const std::string& source = task.Source();
  if (task.NestingLevel() >= 5 && (source == "setTimeout" || source == "setInterval")) delay = std::max(delay, 4.0);
  queue_.emplace(Clock::now() + std::chrono::microseconds(static_cast<int64_t>(delay * 1000)), std::move(task));
}

bool TimerHost::RunDue() {
  bool ran = false;
  const Clock::time_point now = Clock::now();
  // What is due when this starts, in order; the tasks it runs may add more, which wait for the next turn if they are
  // not due yet.
  std::vector<qe::Task> due;
  for (auto it = queue_.begin(); it != queue_.end() && it->first <= now;) {
    // (A realm that is inside a task, waiting for a resource, keeps its other tasks where they are: they were taken and put back at once, and the wait went round
    // that a hundred thousand times a second.)
    if (running_.count(it->second.GetRealm())) {
      ++it;
      continue;
    }
    due.push_back(std::move(it->second));
    it = queue_.erase(it);
  }
  for (qe::Task& task : due) {
    if (task.IsCancelled() || dropped_.count(task.GetRealm())) continue;
    // A realm is one thread: a wait inside one of its tasks (a script blocked on a resource) does not run its other tasks, which would see (and drain)
    // what the task on the stack is in the middle of. They stay for when it is over; the tasks of other realms run.
    if (running_.count(task.GetRealm())) {
      queue_.emplace(now, std::move(task));
      continue;
    }
    const auto began = Clock::now();
    qe::Realm* realm = task.GetRealm();
    running_.insert(realm);
    const std::string taskSource = task.Source();  // (kept for SOLAR_TASK_DEBUG: a task that is run may be spent)
    task.Run();
    running_.erase(realm);
    ran = true;
    static const bool taskDebug = std::getenv("SOLAR_TASK_DEBUG") != nullptr;
    if (taskDebug) {
      const double ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
      if (ms > 100) std::fprintf(stderr, "  a task ran %.0f ms (%s)\n", ms, taskSource.c_str());
    }
    if (afterTask) afterTask();
    // A repeating task stays armed, and is scheduled for its next run.
    if (task.IsRepeating() && !task.IsCancelled()) Schedule(task);
  }
  return ran;
}

std::optional<int64_t> TimerHost::NextDelayMs() const {
  // Cancelled tasks are not waited for.
  for (const auto& [due, task] : queue_) {
    if (task.IsCancelled() || running_.count(task.GetRealm())) continue;
    // (Rounded up: a task due in 0.7 ms said 0, the loop was woken at once, found nothing due, and asked again, round and round until it was; a wait of a whole millisecond
    // more is never early.)
    const auto wait = std::chrono::ceil<std::chrono::milliseconds>(due - Clock::now()).count();
    return std::max<int64_t>(0, wait);
  }
  return std::nullopt;
}

}  // namespace solar::web
