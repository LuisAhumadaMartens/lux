import type { LuxPlayer } from "../../../../web/lux.d.ts";

declare const player: LuxPlayer;

player.setSetting("network.cmcd.mode", "bogus");
