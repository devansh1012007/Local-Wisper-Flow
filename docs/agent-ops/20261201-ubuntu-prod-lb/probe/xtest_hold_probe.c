/* P0-3 evidence probe (audit C2): answers spec question Q-3 — does Xvfb
 * produce real auto-repeat for a held key that was pressed through XTest?
 *
 * The probe grabs XK_Alt_R on the root window (the same mechanism the daemon
 * uses), presses it via XTestFakeKeyEvent, holds it for the requested
 * duration while counting the KeyPress/KeyRelease events the server
 * delivers, then releases it and prints the counts. With X default
 * auto-repeat a held key emits synthetic release/press pairs; with
 * detectable auto-repeat negotiated (XkbSetDetectableAutoRepeat) it emits
 * nothing until the real release.
 *
 * Usage: xtest_hold_probe <hold_ms> [detectable]
 *   detectable=1 additionally requests XkbSetDetectableAutoRepeat before
 *   the press (mirrors the daemon fix).
 *
 * Build (sandbox sysroot provides XTest.h + libXtst):
 *   gcc xtest_hold_probe.c -o xtest_hold_probe \
 *     -I<sysroot>/usr/include -L<sysroot>/usr/lib/x86_64-linux-gnu -lX11 -lXtst
 */
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char** argv) {
    const int hold_ms = argc > 1 ? atoi(argv[1]) : 2000;
    const int detectable = argc > 2 ? atoi(argv[2]) : 0;
    const int grab = argc > 3 ? atoi(argv[3]) : 1;

    Display* dpy = XOpenDisplay(NULL);
    if (dpy == NULL) {
        fprintf(stderr, "probe: cannot open display\n");
        return 2;
    }
    const KeyCode keycode = XKeysymToKeycode(dpy, XK_Alt_R);
    if (keycode == 0) {
        fprintf(stderr, "probe: XK_Alt_R has no keycode on this layout\n");
        return 2;
    }

    /* Note: this box's libX11 returns 1 from XGrabKey even on success (the
     * daemon also ignores the return and relies on XSync + BadAccess via
     * the error handler), so the probe does the same and relies on event
     * delivery below. grab=0 skips the grab entirely so the probe can drive
     * a running daemon (the daemon's own XGrabKey delivers the events). */
    if (grab) {
        XGrabKey(dpy, keycode, 0, DefaultRootWindow(dpy), False, GrabModeAsync,
                 GrabModeAsync);
        XSync(dpy, False);
    }

    int detectable_ok = 0;
    if (detectable) {
        detectable_ok = XkbSetDetectableAutoRepeat(dpy, True, NULL) == True;
        printf("detectable auto-repeat requested: %s\n",
               detectable_ok ? "enabled" : "REFUSED");
        XSync(dpy, False);
    }

    int presses = 0;
    int releases = 0;
    XTestFakeKeyEvent(dpy, keycode, True, 0); /* press and HOLD */
    XSync(dpy, False);

    const long deadline = hold_ms;
    long waited = 0;
    while (waited < deadline) {
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == KeyPress) {
                presses++;
            } else if (ev.type == KeyRelease) {
                releases++;
            }
        }
        usleep(10000); /* 10ms */
        waited += 10;
    }
    XTestFakeKeyEvent(dpy, keycode, False, 0); /* real release */
    XSync(dpy, False);
    usleep(100000); /* drain the tail */
    while (XPending(dpy) > 0) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        if (ev.type == KeyPress) {
            presses++;
        } else if (ev.type == KeyRelease) {
            releases++;
        }
    }
    if (grab) {
        XUngrabKey(dpy, keycode, 0, DefaultRootWindow(dpy));
    }
    XCloseDisplay(dpy);
    printf("hold_ms=%d detectable=%d presses=%d releases=%d\n", hold_ms, detectable, presses,
           releases);
    return 0;
}
