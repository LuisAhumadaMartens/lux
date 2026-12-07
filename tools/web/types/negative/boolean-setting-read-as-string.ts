import type { LuxPlayer } from "../../../../web/lux.d.ts";

declare const player: LuxPlayer;

const value: string = player.getSetting("abr.enabled");
void value;
