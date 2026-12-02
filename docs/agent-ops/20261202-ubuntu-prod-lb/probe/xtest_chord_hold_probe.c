/* P1-1 evidence probe (audit H1, +UP-N1/N16): holds a two-key chord
 * (Ctrl+Win = the code-default PTT binding) through XTest against the
 * daemon running under Xvfb, once per requested cycle, and reports how
 * many key events the server still delivered to this client (expected 0:
 * the daemon's XGrabKey set consumes the chord) so the orchestrating shell
 * can assert exactly one dictation cycle per hold from the daemon's log.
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

    int delivered = 0;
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
                delivered++;
            }
        }
    }
    XCloseDisplay(dpy);
    printf("chord holds=%d hold_ms=%d events_delivered_to_probe=%d (0 expected: daemon grabs "
           "consume the chord)\n",
           cycles, hold_ms, delivered);
    return 0;
}
