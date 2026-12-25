#pragma once
#include "play_guest.h"
#include <vector>

class PaneEdits {
public:
    void set(uint32_t pane, uint32_t field, float v) { add(pane, field, v, false); }
    void shift(uint32_t pane, uint32_t field, float by) { add(pane, field, by, true); }

    void undo() {
        for (const Edit& e : edits_)
            if (rdf32(e.pane + e.field) == e.ours) write(e, e.theirs);
        edits_.clear();
    }
    void hold() {
        for (Edit& e : edits_) {
            const float now = rdf32(e.pane + e.field);
            if (now == e.ours) continue;
            if (e.relative) e.ours += now - e.theirs;
            e.theirs = now;
            write(e, e.ours);
        }
    }
    void forget() { edits_.clear(); }

private:
    struct Edit { uint32_t pane, field; float theirs, ours; bool relative; };

    void add(uint32_t pane, uint32_t field, float v, bool relative) {
        const float now = rdf32(pane + field);
        const float ours = relative ? now + v : v;
        for (Edit& e : edits_)
            if (e.pane == pane && e.field == field) return e.ours = ours, e.relative = false, write(e, ours);
        write(edits_.emplace_back(Edit{pane, field, now, ours, relative}), ours);
    }
    static void write(const Edit& e, float v) {
        wrf32(e.pane + e.field, v);
        wr8(e.pane + guest::kPaneFlags, rd8(e.pane + guest::kPaneFlags) | 0x10);
    }

    std::vector<Edit> edits_;
};
