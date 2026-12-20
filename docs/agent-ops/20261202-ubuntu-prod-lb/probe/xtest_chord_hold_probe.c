/* P1-1 evidence probe (audit H1, +UP-N1/N16): holds a two-key chord
 * (Ctrl+Win = the code-default PTT binding) through XTest against the
 * daemon running under Xvfb, once per requested cycle, and reports how
 * many events for the CHORD'S OWN keycodes still reach the root window
 * (REV-2: this probe now XSelectInputs KeyPress/KeyRelease on the root
 * window, so the counts are real. The original version never called
 * XSelectInput and owned no window, so it could never receive a key
 * event: its "events_delivered_to_probe=0 (0 expected)" line was
 * vacuous and is retracted; the historical run is re-done in a dated
 * addendum of p1-1-xvfb-probe.txt with this real counter.)
 *
 * Honest expectation: NOT zero for Win. The first press of Win arrives
 * with no modifiers held, so it matches no passive grab and legitimately
 * leaks to the root window (the daemon only learns it from the state
 * mask, via the P1-1 synthesis); Ctrl's press and release are consumed
 * by the chord's activated passive grab; Win's release, after the chord
 * ended and no modifier is held, matches no grab either and leaks. The
 * daemon-side claim this probe supports is therefore NOT "nothing
 * reaches the root" but "the completing key (Ctrl) is consumed and the
 * daemon's log shows exactly one dictation cycle per hold", which the
 * orchestrating shell asserts from the daemon log.
 *
 * The press order is Win first then Ctrl (the harder case: Win's press is
 * never delivered, its grab needs Control) and the release order is the
 * reverse (Ctrl's passive grab is not active either). With the P1-1
 * synthesis, the daemon still sees a complete chord via the state masks.
 *
 * Usage: xtest_chord_hold_probe <hold_ms> <cycles>
 *
 * Build (sandbox sysroot provides XTest.h + libXtst):
 *   gcc xtest_chord_hold_probe.c -o xtest_chord_hold_probe \
 *     -I<sysroot>/usr/include -L<sysroot>/usr/lib/x86_64-linux-gnu -lX11 -lXtst
 */
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char** argv) {
    const int hold_ms = argc > 1 ? atoi(argv[1]) : 1200;
    const int cycles = argc > 2 ? atoi(argv[2]) : 1;

    Display* dpy = XOpenDisplay(NULL);
    if (dpy == NULL) {
        fprintf(stderr, "probe: cannot open display\n");
        return 2;
    }
    const KeyCode ctrl = XKeysymToKeycode(dpy, XK_Control_L);
    const KeyCode win = XKeysymToKeycode(dpy, XK_Super_L);
    if (ctrl == 0 || win == 0) {
        fprintf(stderr, "probe: no keycode for Control_L/Super_L on this layout (ctrl=%u win=%u)\n",
                (unsigned)ctrl, (unsigned)win);
        return 2;
    }

    /* REV-2: with no window manager under Xvfb, key events that no grab
     * consumes are delivered to the root window; select them so the
     * counters below observe reality (see the header comment for what is
     * expected to leak and why). */
    XSelectInput(dpy, DefaultRootWindow(dpy), KeyPressMask | KeyReleaseMask);
    XSync(dpy, False);

    int win_events = 0;
    int ctrl_events = 0;
    for (int cycle = 0; cycle < cycles; ++cycle) {
        /* press Win first, then Ctrl: neither key's press reaches an
         * application on its own for this chord (Win's grab needs Control,
         * Ctrl's grab needs Win) - the daemon must reconstruct the pair
         * from the state masks. */
        XTestFakeKeyEvent(dpy, win, True, 0);
        XSync(dpy, False);
        XTestFakeKeyEvent(dpy, ctrl, True, 0);
        XSync(dpy, False);

        usleep(hold_ms * 1000);

        /* release in reverse order: Ctrl up while Win still held, then Win */
        XTestFakeKeyEvent(dpy, ctrl, False, 0);
        XSync(dpy, False);
        XTestFakeKeyEvent(dpy, win, False, 0);
        XSync(dpy, False);

        usleep(300000); /* let the daemon drain the cycle */

        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == KeyPress || ev.type == KeyRelease) {
                if (ev.xkey.keycode == win) {
                    win_events++;
                } else if (ev.xkey.keycode == ctrl) {
                    ctrl_events++;
                }
            }
        }
    }
    XCloseDisplay(dpy);
    printf("chord holds=%d hold_ms=%d root_events: ctrl=%d (0 expected: consumed by the "
           "chord's activated passive grab), win=%d (2 per cycle expected: the un-grabbed "
           "press/release legitimately leak)\n",
           cycles, hold_ms, ctrl_events, win_events);
    return 0;
}
