# Every mission on the console

Every single-player mission, every co-op mission and every versus arena, played on a Switch by scripts on 28 December 2026:
handheld mode, 16:9 at 720 lines, CPU set to 1785 MHz by the sys-clk tool, the game started from the HOME menu, with the
[shader pack](../README.md#4-optional-the-shader-pack) in place. Each was opened, played for half a minute or more, and looked at on captures. The scripts fire and steer without aiming at anything, so
the battles are not those of real players. Nothing here says that a mission can be finished.

- **Average** and **lowest**: frames a second over the seconds of play, and the lowest of those seconds. Fifty seconds in co-op and
  versus, unless a note says otherwise.
- **Under 30**: how many of those seconds are under 30 frames a second. The game slows down there.
- **Memory** and **images**: MiB of the game's memory never used in the whole run, so what was left at the worst moment; and the most
  the textures and pictures took, read every half minute. They take more for a frame or two on the way back to the menus.

## Single player

The seconds of play are those between the movies and the loadings, so their number changes from one mission to the next: a craft that
crashes or a mission that fails gives fewer.

| Mission | Average | Lowest | Under 30 | Memory | Images |
|---|---|---|---|---|---|
| Revenge of the Empire | 48 | 31 | 0 of 98 | 385 | 246 |
| Tatooine Training | 58 | 52 | 0 of 121 | 389 | 280 |
| Defiance on Dantooine | 51 | 44 | 0 of 33 | 385 | 247 |
| Raid at Bakura | 60 | 55 | 0 of 99 | 356 | 263 |
| Death Star Rescue | 60 | 58 | 0 of 108 | 356 | 264 |
| Relics of Geonosis | 59 | 50 | 0 of 102 | 420 | 264 |
| Defenders of Ralltiir | 28 | 17 | 59 of 98 | 421 | 263 |
| Extraction from Ralltiir | 45 | 29 | 1 of 109 | 420 | 264 |
| Deception at Destrillion | 32 | 28 | 6 of 43 | 388 | 262 |
| Flight from Bespin | 60 | 60 | 0 of 108 | 420 | 255 |
| Battlefield Hoth | 40 | 37 | 0 of 106 | 355 | 264 |
| Escape from Hoth | 55 | 51 | 0 of 102 | 387 | 250 |
| Trials of a Jedi | 50 | 46 | 0 of 101 | 418 | 250 |
| Guns of Dubrillion | 47 | 34 | 0 of 107 | 483 | 248 |
| Speeder Bike Pursuit | 46 | 28 | 1 of 40 | 418 | 250 |
| Triumph of the Rebellion | 24 | 21 | 106 of 106 | 356 | 273 |
| Fondor Shipyard Assault | 60 | 44 | 0 of 92 | 356 | 273 |
| Attack on the Executor | 52 | 38 | 0 of 100 | 349 | 250 |
| The Sarlacc Pit | 39 | 36 | 0 of 84 | 387 | 253 |
| Rebel Endurance | 60 | 60 | 0 of 83 | 353 | 247 |

The first visits to these twenty missions had four shaders to compile in all: the pack had the others. Tatooine, the Death Star,
Bespin, the escape from Hoth and the Trials were played a second time on foot, walking.

Two missions showed a fault of the port: the water of Dantooine was a sheet of dots, and the swamp of the Trials had hard bright waves
where the Linux version, drawing at the GameCube's own 480 lines, has a smooth surface. Both had one cause, corrected the same day.
The Revenge of the Empire, Dantooine and the Trials were then played again: their figures above are from after the correction, those
of the other missions from before. The co-op mission on Kothlis, which has water too, was looked at again. The picture of the last speeder bike crash, large yellow pieces of wreck, was not met on Linux at the same moment: it
looks like the game's own debris in the light of the forest, which is not proven.

## German, Spanish and Italian

Seen for each on 28 December, with their accents: the title, the options and most of their pages, the mission selection, the messages
of the training on Tatooine and the pause menu. The voices stay English or French. Two things look odd and are the same on Linux: the ranks of
the Heroes list lose their accented letters ("Anf nger", "Alf rez"), and a page that closes stretches its texts into stripes.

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
