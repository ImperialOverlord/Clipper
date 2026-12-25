// session.h - the clip list outlives the engine as the replay buffer does (keepbuf.h): the clips in it, their trims, sounds, names and
// results, what waited to be blurred and the clip that was open. Kept in the app's memory after every change and put back by the next
// engine: after a crash or a hang, after "Restart the engine", and when the engine comes back from the tray (it's let go there while
// Clipper has nothing to do). A new start of Clipper begins with an empty list, as always.
#pragma once

static void sessionFields(bp::Ar& a, QItem& q) { fields(a, q); a.all(q.id, q.state, q.note, q.out, q.clipTime, q.now, q.tries); }
static void sessionSave() {
    if (!keep::on() || g_clipOnly) return;
    bp::Ar a; int ver = 1, all = g_runAll && g_blendRunning, open = g_ed.active ? g_ed.itemId : g_parkItem;
    { std::lock_guard<std::mutex> l(g_qMtx);
      size_t n = g_queue.size(); a.all(ver, all, open, g_lastResult); a.len(n);
      for (auto q : g_queue) { if (g_ed.active && q.id == g_ed.itemId && q.state != Q_RUN) { q.tIn = g_ed.tIn; q.tOut = g_ed.tOut; q.mute = g_ed.mute; q.mono = g_ed.mono; q.levels = g_ed.levels; } sessionFields(a, q); }
      std::vector<std::wstring> out(g_rendered.begin(), g_rendered.end()); a(out); }
    keep::note(a.b);
}
// UI thread, before anything is added to the list. again: the clip whose blur was interrupted (blurRecover), to be blurred right away
static void sessionLoad(QItem* again) {
    bp::Ar a; a.out = false; int ver = 0, all = 0, open = 0; std::wstring last; std::vector<QItem> v; std::vector<std::wstring> out;
    if (keep::noteBack(a.b) && !g_clipOnly) {
        a.all(ver, all, open, last); size_t n = ver == 1 ? a.len(0) : 0;
        for (size_t i = 0; i < n && !a.bad; i++) { QItem q; sessionFields(a, q); if (!a.bad) v.push_back(std::move(q)); }
        a(out); if (a.bad || ver != 1) { v.clear(); all = 0; }
    }
    int waiting = 0, back = 0;
    { std::lock_guard<std::mutex> l(g_qMtx);
      for (auto& q : v) {
          if (q.state == Q_RUN) {                                      // under way when the engine went: once more, twice at most
              q.prog = 0; if (++q.tries > 2) { q.state = Q_FAIL; q.note = L"Clipper's engine stopped each time this clip was worked on"; } else { q.state = Q_WAIT; q.now = true; } }
          if (again && !_wcsicmp(q.path.c_str(), again->path.c_str())) { if (q.state != Q_FAIL) { q.state = Q_WAIT; q.now = true; } again = nullptr; }
          g_qNextId = std::max(g_qNextId, q.id + 1); waiting += q.state == Q_WAIT; back++; g_queue.push_back(std::move(q)); }
      if (again) { again->id = g_qNextId++; again->state = Q_WAIT; again->now = true; again->clipTime = clipTimeOf(again->path); g_queue.push_back(*again); waiting++; }
      if (!last.empty()) g_lastResult = last; for (auto& p : out) g_rendered.push_back(p); }
    if (back) { fwprintf(stderr, L"clip list back: %d clips, %d waiting\n", back, waiting); fflush(stderr); }
    if (back || again) refreshQueue();
    if (open && back) { bool there = false; { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) there = there || q.id == open; } if (there) openEditor(open); }
    if (again) status(L"The last blur was interrupted. Starting it again...");
    if (waiting && !noBlurGpu()) startWorker(all != 0);
}
