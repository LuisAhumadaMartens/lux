import type {
  LuxEventData,
  LuxPlayer,
  LuxPlayerEventMap,
  LuxSettingKey,
  LuxSettingValues
} from "../../../web/lux.d.ts";
import { SettingsModel, renderSettingsPanel } from "../../../web/settings_panel.mjs";
import type { LuxSettingDescriptor } from "../../../web/settings_panel.mjs";
import { defineLuxPlayer } from "../../../web/lux_player_element.mjs";
import type { LuxPlayerElement } from "../../../web/lux_player_element.mjs";
import { formatMessage, uiString } from "../../../web/ui_format.mjs";

type Equal<A, B> =
  (<T>() => T extends A ? 1 : 2) extends (<T>() => T extends B ? 1 : 2) ? true : false;
type Assert<T extends true> = T;

declare const player: LuxPlayer;

const createOptions: Parameters<typeof LuxPlayer.create>[1] = {
  video: document.createElement("video")
};
void createOptions;

player.addEventListener("timeupdate", (event) => {
  const data: LuxEventData<"timeupdate"> = event.detail;
  const seconds: number = data.currentTime;
  void seconds;
});
player.addEventListener("error", { handleEvent(event) { void event.detail.error; } });
player.addEventListener("ended", () => undefined, { once: true });
player.removeEventListener("ended", () => undefined);

player.setSetting("abr.max_height", 720);
player.setSetting("abr.cap_to_viewport", false);
player.setSetting("network.cmcd.mode", "header");
const enabled: boolean = player.getSetting("network.cmcd.enabled");
const mode: "query" | "header" = player.getSetting("network.cmcd.mode");
void enabled;
void mode;

type EventNames = keyof LuxPlayerEventMap;
type EventTypesMatchNames = Assert<
  Equal<{ [K in EventNames]: Equal<LuxPlayerEventMap[K]["detail"]["type"], K> }[EventNames], true>
>;
type EveryKeyHasAValue = Assert<Equal<LuxSettingKey, keyof LuxSettingValues>>;
type BooleanSetting = Assert<Equal<LuxSettingValues["abr.enabled"], boolean>>;
type NumberSetting = Assert<Equal<LuxSettingValues["abr.max_height"], number>>;
type ListSetting = Assert<Equal<LuxSettingValues["tracks.audio.preferred_languages"], readonly string[]>>;

export type Checks = [EventTypesMatchNames, EveryKeyHasAValue, BooleanSetting, NumberSetting, ListSetting];

declare const container: HTMLElement;
const panelModel = new SettingsModel({ storage: null, hash: "", target: player });
const firstDescriptor: LuxSettingDescriptor | undefined = panelModel.descriptors[0];
void firstDescriptor;
const panelEnabled: boolean = panelModel.get("abr.enabled");
void panelEnabled;
void panelModel.set("abr.max_height", "720");
void panelModel.applyTo(player, { restart: true });
renderSettingsPanel(panelModel, container).dispose();

const element: LuxPlayerElement = document.createElement("lux-player");
element.player = player;
element.statsExtras = { "Output path": "mse", "WASM variant": 1 };
element.cueMarkers = [1, 2, 3];
element.labels = { speed: "Rate" };
element.addEventListener("timeupdate", (event) => { void event.detail; });
const defined: typeof LuxPlayerElement = defineLuxPlayer();
void defined;
const message: string = formatMessage("{n}", { n: 1 }) + uiString("control.play");
void message;
