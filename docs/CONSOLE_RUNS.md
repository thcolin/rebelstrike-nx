# Co-op and versus on the console

Every co-op mission and every versus arena, played on a Switch by scripts on 28 December 2026: handheld mode, 16:9 at 720 lines, CPU
at 1785 MHz by sys-clk, the game started from the HOME menu, the shader pack in place. Each was opened, played for thirty seconds or more, and looked at on
captures. Both players fire and steer without aiming at anything, so the battles are not those of real players. Nothing here says
that a mission can be finished.

- **Average** and **lowest**: frames a second over fifty seconds of play, and the lowest of those seconds.
- **Under 30**: how many of the fifty seconds are under 30 frames a second. The game slows down there.
- **Memory** and **images**: MiB of the heap never used at the worst moment of the run, and the largest figure for the renderer's
  images in the log's half-minute reports. Peaks of a frame or two, on the way back to the menus, are higher.

## Co-op

| Mission | Average | Lowest | Under 30 | Memory | Images |
|---|---|---|---|---|---|
| Death Star Attack | 47 | 33 | 0 | 502 | 247 |
| Death Star Escape | 60 | 60 | 0 | 405 | 250 |
| Ison Corridor Ambush | 60 | 53 | 0 | 438 | 247 |
| Battle of Hoth | 27 | 17 | 34 | 504 | 261 |
| Prisons of the Maw | 43 | 34 | 0 | 438 | 248 |
| The Asteroid Field | 36 | 31 | 0 | 503 | 249 |
| Razor Rendezvous | 52 | 40 | 0 | 437 | 250 |
| Vengeance on Kothlis | 50 | 35 | 0 | 390 | 260 |
| Imperial Academy Heist (1) | 24 | 18 | 30 of 32 | 343 | 261 |
| Raid on Bespin | 56 | 46 | 0 | 501 | 248 |
| Battle of Endor | 56 | 45 | 0 | 520 | 247 |
| Strike at the Core | 34 | 22 | 16 | 394 | 249 |
| Endurance | 50 | 26 | 6 | 422 | 259 |

(1) The Imperial radars see the scripted craft: the mission fails and starts again. Measured over the 32 seconds of flight without
its loadings.

## Versus

One-minute matches; the races have no time limit. Special holds the walkers and the races.

| Arena | Average | Lowest | Under 30 | Memory | Images |
|---|---|---|---|---|---|
| Dogfight: Death Star | 51 | 27 | 1 | 297 | 237 |
| Dogfight: Geonosis | 55 | 37 | 0 | 296 | 237 |
| Dogfight: Bespin | 53 | 27 | 2 | 330 | 237 |
| Dogfight: over Hoth | 49 | 28 | 4 | 298 | 404 |
| Dogfight: Ison Corridor | 60 | 53 | 0 | 327 | 375 |
| Dogfight: over Endor | 60 | 51 | 0 | 487 | 237 |
| Rampage: gas platforms | 47 | 33 | 0 | 138 | 237 |
| Rampage: Death Star | 50 | 27 | 1 | 329 | 245 |
| Rampage: Geonosis asteroids | 56 | 38 | 0 | 392 | 330 |
| Rampage: over Hoth | 44 | 23 | 7 | 425 | 359 |
| Rampage: Kothlis | 50 | 35 | 0 | 393 | 236 |
| Rampage: snowspeeders on Hoth | 28 | 17 | 32 | 264 | 237 |
| Tag & Defend: Prefsbelt IV | 45 | 21 | 7 | 393 | 246 |
| Tag & Defend: asteroid | 55 | 32 | 0 | 329 | 364 |
| Tag & Defend: Kothlis | 53 | 32 | 0 | 265 | 252 |
| Tag & Defend: Maw | 47 | 22 | 8 | 391 | 252 |
| Tag & Defend: Tatooine | 58 | 36 | 0 | 264 | 252 |
| Tag & Defend: Hoth | 31 | 21 | 27 | 232 | 335 |
| Special: walkers on Endor | 24 | 21 | 49 | 327 | 363 |
| Special: walkers on Tatooine | 44 | 34 | 0 | 295 | 239 |
| Special: Death Star trench race | 53 | 33 | 0 | 486 | 260 |
| Special: speeder bike race on Endor | 31 | 19 | 25 | 324 | 264 |
| Special: Beggar's Canyon race | 27 | 16 | 30 | 358 | 364 |

Nobody had flown the two bike races before that day, on Linux either, and the shader pack did not know them: the first visit to
Beggar's Canyon had 137 shaders to compile, and the ground missing for twenty seconds. With what the console met that day added to
the list, a first visit has 7 and the canyon is whole. The figures above are from that second pack.

Nine matches of Rampage among the gas platforms played one after the other, twelve minutes in all: the memory never used settles at
103 MiB, with 397 more given back and used again.

## Controllers and the − menu

Tried the same day with sys-botbase's virtual controllers. They enter by Horizon's `hid` service and go through SDL, the players'
places and Aurora as a real one does. The first player was a script, the console being in handheld mode.

| What | Seen |
|---|---|
| Pro Controller as player 2, co-op on the Death Star | menus, flight, guns, throttle |
| Left Joy-Con held sideways as player 2, a dogfight | menus, turns both ways, guns |
| That controller turned off in the match for 15 s | the match goes on, his craft flies straight, nobody takes his place |
| A right Joy-Con turned on instead | same player, turns, guns, pause with + |
| Joy-Con turned on in a single-player mission | plays the first player's craft, with the console's own controls |
| WIDESCREEN and 720P PICTURE, off then on, in the title menu and in co-op flight | applied at once, kept in `settings.cfg`, the file's other lines untouched |

Not proven by it: the Bluetooth link, how a controller feels in the hand, vibration, and SL and SR, which sys-botbase cannot
press. The first press of a controller that has just been turned on does not count.
