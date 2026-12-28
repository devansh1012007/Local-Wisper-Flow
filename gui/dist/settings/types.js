/** Host bridge + settings model contract.
 *
 *  The GUI never touches config.json or the OS: everything flows through a
 *  HostBridge. In the browser the MockHost serves a localStorage-backed
 *  settings store plus clearly-labeled demo data; in the Windows app the
 *  WebView2Host speaks the JSON message protocol below. The protocol is
 *  documented here so the C++ host side can be written against it later.
 *
 *  Settings keys mirror `SettingsStore::BuildSchema()` (README "Settings
 *  reference"). Additive only; unknown keys preserved.
 */
export {};
/** WebView2 JSON protocol (for the future C++ host; stable shape):
 *  guest -> host:  { id, cmd: "getSettings" | "saveSettings" | "getHistory"
 *                    | "getDictionary" | "getSnippets" | "getProfiles"
 *                    | "completeOnboarding" | "sttTest", patch?, limit? }
 *  host -> guest:  { id, ok: true, result } | { id, ok: false, error }
 *  host push:     { event: HostEvent }
 * The WebView2Host in host-webview.ts implements HostBridge over this
 * shape via window.chrome.webview.postMessage.
 */
