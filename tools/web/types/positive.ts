import type {
  LuxEventData,
  LuxPlayer,
  LuxPlayerEventMap,
  LuxSettingKey,
  LuxSettingValues
} from "../../../web/lux.d.ts";
import { SettingsModel, renderSettingsPanel } from "../../../web/settings_panel.mjs";
import type { LuxSettingDescriptor } from "../../../web/settings_panel.mjs";

type Equal<A, B> =
  (<T>() => T extends A ? 1 : 2) extends (<T>() => T extends B ? 1 : 2) ? true : false;
type Assert<T extends true> = T;

declare const player: LuxPlayer;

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
