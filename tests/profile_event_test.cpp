// Offline checks of the layer's xrPollEvent against a fake runtime's event queue: an interaction profile change the game
// could not act on never reaches it. One for a session that is not alive is dropped (every game); one for a live session
// with no action sets attached is held back and given once after the attach (games through OpenComposite). Every other
// event passes byte for byte, and a swallowed change makes the call return the runtime's next event.
#include "layer/layer.h"
#include "../src/games/ac/game.h"
#include "../src/games/ace/game.h"
#include "games/identity_adapter.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>

namespace {

using namespace simqvfr::layer;

// The runtime's queue. Its xrPollEvent takes only a buffer typed XR_TYPE_EVENT_DATA_BUFFER (as the loader's checks do).
struct FakeRuntime {
    std::deque<XrEventDataBuffer> queue;
    int polls = 0, badBuffers = 0, attaches = 0;
    XrResult attachResult = XR_SUCCESS;
} runtime;

XrResult XRAPI_CALL fakePoll(XrInstance, XrEventDataBuffer* event) {
    ++runtime.polls;
    if (!event || event->type != XR_TYPE_EVENT_DATA_BUFFER) {
        ++runtime.badBuffers;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    if (runtime.queue.empty())
        return XR_EVENT_UNAVAILABLE;
    *event = runtime.queue.front();
    runtime.queue.pop_front();
    return XR_SUCCESS;
}

XrResult XRAPI_CALL fakeAttach(XrSession, const XrSessionActionSetsAttachInfo*) {
    ++runtime.attaches;
    return runtime.attachResult;
}

XrResult XRAPI_CALL fakeSuggest(XrInstance, const XrInteractionProfileSuggestedBinding*) { return XR_SUCCESS; }

XrSession session(uintptr_t value) { return reinterpret_cast<XrSession>(value); }

// A runtime's event: filled past the struct with a pattern, so a byte-for-byte pass shows.
XrEventDataBuffer raw(uint8_t fill) {
    XrEventDataBuffer b;
    std::memset(&b, fill, sizeof(b));
    return b;
}
XrEventDataBuffer profile_change(XrSession s) {
    XrEventDataBuffer b = raw(0x5a);
    auto* e = reinterpret_cast<XrEventDataInteractionProfileChanged*>(&b);
    e->type = XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED;
    e->next = nullptr;
    e->session = s;
    return b;
}
XrEventDataBuffer state_change(XrSession s, XrSessionState state) {
    XrEventDataBuffer b = raw(0x3c);
    auto* e = reinterpret_cast<XrEventDataSessionStateChanged*>(&b);
    e->type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED;
    e->next = nullptr;
    e->session = s;
    e->state = state;
    e->time = 12345;
    return b;
}
XrEventDataBuffer other_event() {  // a type the layer doesn't look at
    XrEventDataBuffer b = raw(0xa7);
    b.type = XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING;
    b.next = nullptr;
    return b;
}

// The game's xrPollEvent: a fresh buffer each call, as the spec has it.
XrResult poll(XrEventDataBuffer& out) {
    std::memset(&out, 0, sizeof(out));
    out.type = XR_TYPE_EVENT_DATA_BUFFER;
    return layerPollEvent(reinterpret_cast<XrInstance>(1), &out);
}

bool same_bytes(const XrEventDataBuffer& a, const XrEventDataBuffer& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }
XrSession session_of(const XrEventDataBuffer& b) {
    return reinterpret_cast<const XrEventDataInteractionProfileChanged*>(&b)->session;
}

void attach(XrSession s) {
    XrActionSet set = reinterpret_cast<XrActionSet>(static_cast<uintptr_t>(0x77));
    XrSessionActionSetsAttachInfo info{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    info.countActionSets = 1;
    info.actionSets = &set;
    layerAttachSessionActionSets(s, &info);
}

bool ok = true;
void check(bool condition, const char* what) {
    std::printf("%s %s\n", condition ? "ok  " : "FAIL", what);
    ok &= condition;
}

void reset() {
    runtime = FakeRuntime{};
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    simqvfr::games::GameAdapter* const before = game;
    const auto pollBefore = next.PollEvent;
    const auto attachBefore = next.AttachSessionActionSets;
    const auto suggestBefore = next.SuggestInteractionProfileBindings;
    next.PollEvent = fakePoll;
    next.AttachSessionActionSets = fakeAttach;
    next.SuggestInteractionProfileBindings = fakeSuggest;
    // Assetto Corsa's identity (through OpenComposite), without its mod DLL; ACE's (not through it) further down.
    simqvfr::games::IdentityAdapter acGame(&ac::kGame), aceGame(&ace::kGame);
    game = &acGame;
    XrEventDataBuffer out;

    {  // A change for a destroyed session is swallowed; the same call returns the next queued event.
        reset();
        const XrSession dead = session(0x100), live = session(0x101);
        profile_events_session_created(dead);
        profile_events_session_destroyed(dead);
        profile_events_session_created(live);
        const XrEventDataBuffer state = state_change(live, XR_SESSION_STATE_READY);
        runtime.queue = {profile_change(dead), state};
        const XrResult r = poll(out);
        check(r == XR_SUCCESS && same_bytes(out, state) && runtime.queue.empty() && runtime.badBuffers == 0,
              "a change for a destroyed session is swallowed; the call returns the next event, byte for byte");
        // Queue empty after a swallowed change: no event, and the buffer as the game gave it.
        runtime.queue = {profile_change(dead)};
        const XrResult empty = poll(out);
        check(empty == XR_EVENT_UNAVAILABLE && out.type == XR_TYPE_EVENT_DATA_BUFFER && runtime.badBuffers == 0,
              "a swallowed change with nothing after it: XR_EVENT_UNAVAILABLE");
        // Never created through the layer: the same.
        runtime.queue = {profile_change(session(0x999))};
        check(poll(out) == XR_EVENT_UNAVAILABLE, "a change for a session never created is swallowed");
        profile_events_session_destroyed(live);
    }

    {  // A change for the live, attached session passes untouched; other events pass byte for byte.
        reset();
        const XrSession live = session(0x200);
        profile_events_session_created(live);
        attach(live);
        const XrEventDataBuffer change = profile_change(live), other = other_event(),
                                state = state_change(live, XR_SESSION_STATE_FOCUSED);
        runtime.queue = {change, other, state};
        const bool first = poll(out) == XR_SUCCESS && same_bytes(out, change);
        const bool second = poll(out) == XR_SUCCESS && same_bytes(out, other);
        const bool third = poll(out) == XR_SUCCESS && same_bytes(out, state);
        const bool done = poll(out) == XR_EVENT_UNAVAILABLE;
        check(first && runtime.attaches == 1, "a change for the live attached session passes byte for byte");
        check(second && third && done && runtime.polls == 4, "other events pass byte for byte, one runtime poll each");
        profile_events_session_destroyed(live);
    }

    {  // A change for the live, unattached session: held, then given once after the attach.
        reset();
        const XrSession live = session(0x300);
        profile_events_session_created(live);
        const XrEventDataBuffer ready = state_change(live, XR_SESSION_STATE_READY);
        runtime.queue = {profile_change(live), ready};
        const bool skipped = poll(out) == XR_SUCCESS && same_bytes(out, ready);
        const bool nothing = poll(out) == XR_EVENT_UNAVAILABLE;
        runtime.attachResult = XR_ERROR_VALIDATION_FAILURE;  // a failed attach doesn't release it
        attach(live);
        const bool stillHeld = poll(out) == XR_EVENT_UNAVAILABLE;
        runtime.attachResult = XR_SUCCESS;
        attach(live);
        const XrEventDataBuffer sync = state_change(live, XR_SESSION_STATE_SYNCHRONIZED);
        runtime.queue = {sync};
        const bool runtimeFirst = poll(out) == XR_SUCCESS && same_bytes(out, sync);  // the runtime's queue goes first
        const bool released = poll(out) == XR_SUCCESS && out.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED &&
                              session_of(out) == live && out.next == nullptr;
        const bool once = poll(out) == XR_EVENT_UNAVAILABLE;
        check(skipped && nothing && stillHeld, "a change for the live unattached session is held (not after a failed attach)");
        check(runtimeFirst && released && once, "the held change is given once after the attach, when the runtime's queue is empty");
        profile_events_session_destroyed(live);
    }

    {  // Held, then the runtime gives its own after the attach: that one passes, the held one isn't given twice.
        reset();
        const XrSession live = session(0x400);
        profile_events_session_created(live);
        runtime.queue = {profile_change(live)};
        poll(out);
        attach(live);
        const XrEventDataBuffer own = profile_change(live);
        runtime.queue = {own};
        const bool passed = poll(out) == XR_SUCCESS && same_bytes(out, own);
        check(passed && poll(out) == XR_EVENT_UNAVAILABLE, "the runtime's own change after the attach replaces the held one");
        // Held, then the session destroyed before any attach: nothing is given.
        const XrSession gone = session(0x401);
        profile_events_session_created(gone);
        runtime.queue = {profile_change(gone)};
        poll(out);
        profile_events_session_destroyed(gone);
        check(poll(out) == XR_EVENT_UNAVAILABLE, "a change held for a session destroyed unattached is never given");
        profile_events_session_destroyed(live);
    }

    {  // The layer attaching alone (a game with no OpenXR input) counts as the session's attach.
        reset();
        const XrSession live = session(0x500);
        profile_events_session_created(live);
        runtime.queue = {profile_change(live)};
        poll(out);
        {
            std::lock_guard guard(gaze.mutex);
            gaze.set = reinterpret_cast<XrActionSet>(static_cast<uintptr_t>(0x88));
            gaze.attached = false;
        }
        gaze_attach_alone(live);
        const bool released = poll(out) == XR_SUCCESS && session_of(out) == live;
        {
            std::lock_guard guard(gaze.mutex);
            gaze.set = XR_NULL_HANDLE;
            gaze.attached = gaze.syncsOwn = false;
        }
        check(released, "the layer's attach alone releases the held change");
        profile_events_session_destroyed(live);
    }

    {  // Assetto Corsa's run (2026-12-06): three sessions; the game never sees a change it can't query.
        reset();
        const XrSession s1 = session(0x601), s2 = session(0x602), s3 = session(0x603);
        int unqueryable = 0, changesSeen = 0;
        std::vector<XrSession> attached;
        auto game_polls = [&] {  // OpenComposite: polls until empty, queries the live session on every change
            while (poll(out) == XR_SUCCESS)
                if (out.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
                    ++changesSeen;
                    if (std::find(attached.begin(), attached.end(), session_of(out)) == attached.end())
                        ++unqueryable;
                }
        };
        for (XrSession s : {s1, s2}) {
            profile_events_session_created(s);
            runtime.queue = {state_change(s, XR_SESSION_STATE_IDLE), state_change(s, XR_SESSION_STATE_READY)};
            game_polls();
            attach(s);
            attached.push_back(s);
            runtime.queue = {profile_change(s)};
            game_polls();
            runtime.queue = {state_change(s, XR_SESSION_STATE_STOPPING), state_change(s, XR_SESSION_STATE_EXITING),
                             profile_change(s)};  // a second change for it, still queued at its end
            game_polls();
            std::erase(attached, s);
            profile_events_session_destroyed(s);
        }
        profile_events_session_created(s3);
        runtime.queue = {state_change(s3, XR_SESSION_STATE_IDLE), state_change(s3, XR_SESSION_STATE_READY),
                         profile_change(s2), profile_change(s3)};  // the stale one, and one for s3 before its attach
        game_polls();
        const bool noneBefore = changesSeen == 4 && unqueryable == 0;
        attach(s3);
        attached.push_back(s3);
        game_polls();
        check(noneBefore, "three sessions: no change reaches the game for a dead or unattached session");
        check(changesSeen == 5 && unqueryable == 0, "the third session's change is given after its attach");
        profile_events_session_destroyed(s3);
    }

    {  // Not through OpenComposite (ACE): a change for the live unattached session passes as before; a dead one's is dropped.
        reset();
        game = &aceGame;
        const XrSession live = session(0x700), dead = session(0x701);
        profile_events_session_created(dead);
        profile_events_session_destroyed(dead);
        profile_events_session_created(live);
        const XrEventDataBuffer change = profile_change(live);
        runtime.queue = {profile_change(dead), change};
        const bool passed = poll(out) == XR_SUCCESS && same_bytes(out, change);
        check(passed && poll(out) == XR_EVENT_UNAVAILABLE,
              "another game: the unattached session's change passes untouched, the dead session's is dropped");
        profile_events_session_destroyed(live);
    }

    game = before;
    next.PollEvent = pollBefore;
    next.AttachSessionActionSets = attachBefore;
    next.SuggestInteractionProfileBindings = suggestBefore;
    std::printf("RESULT: %s\n", ok ? "pass" : "FAIL");
    return ok ? 0 : 1;
}
