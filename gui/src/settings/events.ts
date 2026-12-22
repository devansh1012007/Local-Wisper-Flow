/** Safe HostBridge event subscription.
 *
 * `HostBridge` (frozen contract in types.ts) exposes `onEvent` plus an
 * OPTIONAL `offEvent`. When the host implements it, the returned
 * unsubscribe removes the wrapper for real (the mock keeps no listener
 * collection and the webview host drops it from its Set); when it does
 * not, the unsubscribe is a tombstone: the wrapper stops forwarding and
 * that host keeps a dead closure. Pages subscribe a bounded number of
 * times (once per mounted page), so even the tombstone leak is
 * negligible — and it keeps the frozen contract backward-compatible.
 */

import type { HostBridge, HostEvent } from './types.js';

/** Subscribe `onEvent` to a host bridge; returns an unsubscribe function.
 *  The callback is try/caught so one broken listener can never break the
 *  host pipe (CONVENTIONS.md rule 6: all data flows through the bridge). */
export function hostEvents(host: HostBridge, onEvent: (e: HostEvent) => void): () => void {
  let live = true;
  const wrapped = (event: HostEvent): void => {
    if (!live) return; // unsubscribed: forward nothing
    try {
      onEvent(event);
    } catch (err) {
      console.error('lwf: host event listener threw', err);
    }
  };
  host.onEvent(wrapped);
  return () => {
    live = false; // tombstone: forward nothing, even without host support
    host.offEvent?.(wrapped); // hosts that can, drop the closure for real
  };
}
