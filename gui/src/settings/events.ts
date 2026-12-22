/** Safe HostBridge event subscription.
 *
 * `HostBridge` (frozen contract in types.ts) exposes `onEvent` but no
 * `offEvent`, so the returned unsubscribe is a tombstone: the wrapper simply
 * stops forwarding and the host keeps a dead closure. Pages subscribe a
 * bounded number of times (once per mounted page), so that leak is
 * negligible — and it keeps the frozen contract untouched.
 */

import type { HostBridge, HostEvent } from './types.js';

/** Subscribe `onEvent` to a host bridge; returns an unsubscribe function.
 *  The callback is try/caught so one broken listener can never break the
 *  host pipe (CONVENTIONS.md rule 6: all data flows through the bridge). */
export function hostEvents(host: HostBridge, onEvent: (e: HostEvent) => void): () => void {
  let live = true;
  host.onEvent((event: HostEvent) => {
    if (!live) return; // unsubscribed: forward nothing
    try {
      onEvent(event);
    } catch (err) {
      console.error('lwf: host event listener threw', err);
    }
  });
  return () => {
    live = false;
  };
}
