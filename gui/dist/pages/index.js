/** Page registry — one register() per module, imported in nav order.
 *  registerAllPages() runs once at bootstrap, before the first route. */
import { register as registerHome } from './home.js';
import { register as registerSpeech } from './speech.js';
import { register as registerCloud } from './cloud.js';
import { register as registerCleanup } from './cleanup.js';
import { register as registerHistory } from './history.js';
import { register as registerDictionary } from './dictionary.js';
import { register as registerSnippets } from './snippets.js';
import { register as registerProfiles } from './profiles.js';
import { register as registerInsights } from './insights.js';
import { register as registerPrivacy } from './privacy.js';
import { register as registerAbout } from './about.js';
import { register as registerPlayground } from './playground.js';
export function registerAllPages() {
    registerHome();
    registerSpeech();
    registerCloud();
    registerCleanup();
    registerHistory();
    registerDictionary();
    registerSnippets();
    registerProfiles();
    registerInsights();
    registerPrivacy();
    registerAbout();
    registerPlayground();
}
