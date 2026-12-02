/* P1-2 evidence probe (audit H2, decision D-6): verifies at the daemon
 * level that the cancel key (Escape by default) is swallowed only while
 * the engine can act on a cancel. The probe selects key events on the
 * root window and taps Escape via XTest in three phases:
 *
 *   1. idle daemon            -> events must reach the root window (free)
 *   2. while a PTT hold is
 *      recording (cancel armed) -> events must be consumed. REV-2
 *      correction: NOT by the cancel key's own passive grab - a
 *      mask-0 passive grab does not match an event state that also
 *      holds the chord's modifiers (Control|Mod4 here) - but by the
 *      ACTIVE keyboard grab that the chord's activated passive grab
 *      established (the daemon's Win press under Control activates the
 *      Ctrl+Win chord grab; while that active grab lasts, ALL key events
 *      are delivered to the daemon, Escape included)
 *   3. idle again after the
 *      hold ended              -> events must reach the root window again
 *
 * Known limitation (REV-2, recorded honestly): with cancel armed while
 * NO chord is held, the mask-0 cancel passive grab does not match an
 * event state with extra modifiers held (e.g. the user holds Shift and
 * taps Escape while recording without holding the PTT chord) - in that
 * corner Escape reaches the application. P1-2 follow-up, not covered by
 * this probe's three phases.
 *
 * The PTT hold in phase 2 is driven through XTest from this same probe
 * (Ctrl+Win, the code-default chord), so the orchestrating shell can also
 * assert the hold produced exactly one dictation cycle in the daemon log.
 *
 * Usage: escape_scope_probe <hold_ms>
 *   phase 1: tap Escape, report events seen
 *   phase 2: press Win, press Ctrl (PTT hold), wait hold_ms (armed), tap
 *            Escape and report, then release Ctrl, release Win
 *   phase 3: wait 500 ms (idle again), tap Escape, report events seen
 *
 * Build (sandbox sysroot provides XTest.h + libXtst):
 *   gcc escape_scope_probe.c -o escape_scope_probe \
 *     -I<sysroot>/usr/include -L<sysroot>/usr/lib/x86_64-linux-gnu -lX11 -lXtst
 */
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* Counts events for exactly the tapped keycode: the chord keys pressed by
 * this probe can legitimately leak to the root window (whichever chord key
 * is pressed without its grab's modifier mask is not grabbed), so a raw
 * event count would conflate them with the cancel-key events under test. */
static int tap_and_count(Display* dpy, KeyCode key, int settle_ms) {
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, key, True, 0);
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, key, False, 0);
    XSync(dpy, False);
    usleep(settle_ms * 1000);
    int seen = 0;
    while (XPending(dpy) > 0) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        if ((ev.type == KeyPress || ev.type == KeyRelease) &&
            ev.xkey.keycode == key) {
            seen++;
        }
    }
    return seen;
}

int main(int argc, char** argv) {
    const int hold_ms = argc > 1 ? atoi(argv[1]) : 1200;

    Display* dpy = XOpenDisplay(NULL);
    if (dpy == NULL) {
        fprintf(stderr, "probe: cannot open display\n");
        return 2;
    }
    const KeyCode esc = XKeysymToKeycode(dpy, XK_Escape);
    const KeyCode ctrl = XKeysymToKeycode(dpy, XK_Control_L);
    const KeyCode win = XKeysymToKeycode(dpy, XK_Super_L);
    if (esc == 0 || ctrl == 0 || win == 0) {
        fprintf(stderr, "probe: missing keycode (esc=%u ctrl=%u win=%u)\n", (unsigned)esc,
                (unsigned)ctrl, (unsigned)win);
        return 2;
    }
    /* Receive key events that no grab consumes: with the input focus on
     * nothing (no window manager under Xvfb), ungrabbed key events are
     * delivered to the root window. */
    XSelectInput(dpy, DefaultRootWindow(dpy), KeyPressMask | KeyReleaseMask);
    XSync(dpy, False);

    printf("phase1 idle_escape_events=%d (2 expected: free while idle)\n",
           tap_and_count(dpy, esc, 200));

    XTestFakeKeyEvent(dpy, win, True, 0);
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, ctrl, True, 0);
    XSync(dpy, False);
    usleep(hold_ms * 1000); /* recording + cancel armed + re-grab */
    printf("phase2 armed_escape_events=%d (0 expected: consumed by the active keyboard grab of "
           "the chord's activated passive grab - the mask-0 cancel passive grab itself does not "
           "match the Control|Mod4 state)\n",
           tap_and_count(dpy, esc, 200));
    XTestFakeKeyEvent(dpy, ctrl, False, 0);
    XSync(dpy, False);
    XTestFakeKeyEvent(dpy, win, False, 0);
    XSync(dpy, False);

    usleep(500000); /* recording ends, cancel disarmed, re-grab excludes it */
    printf("phase3 idle_again_escape_events=%d (2 expected: free again)\n",
           tap_and_count(dpy, esc, 200));

    XCloseDisplay(dpy);
    return 0;
}
