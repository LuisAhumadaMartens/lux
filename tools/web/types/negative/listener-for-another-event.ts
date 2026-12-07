import type { LuxPlayer } from "../../../../web/lux.d.ts";

declare const player: LuxPlayer;

player.addEventListener("ended", (event: CustomEvent<{ readonly type: "play" }>) => void event);
