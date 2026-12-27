# Changelog

## 1.0.30 (2026-12-27)

- Keep the Titanium crosshair aligned with the torso when twisting left or right (#4).

## 1.0.29 (2026-12-27)

- Keep the crosshair aligned with the aim point at high resolutions, including 3440×1440 ultrawide displays (#4).

## 1.0.26 (2026-12-17)

- Remove embedded shader debug records from the Windows game and SDL runtime. The release job builds SDL in Release mode and audits both binaries in the finished Windows ZIP before uploading it.

## 1.0.24 (2026-12-16)

- Patrol on Mannedorf (CLAI) now locks your starmate to a Summoner. Replays replace an incorrect chassis from an existing save and retain saved Summoner variants.

## 1.0.23 (2026-12-14)

- Play in-mission menu clicks while mission audio is paused.
- Retry a Windows Direct3D 12 startup access violation with Vulkan in a fresh simulation process.
- Prepare pipelines for the selected renderer and mission target during loading. The optional mission log records loading and pipeline preparation times.
- Build the Windows game with development hooks disabled, verify the SDL SDK download, and strip and audit both packaged binaries.
- Hide laser impact cards when their animation finishes. The simulation still releases each effect slot at its original deadline.
- Scale DOS radar contacts to the visible HUD area so a widescreen window preserves the marked range.

## 1.0.22 (2026-12-13)

- Mission startup checks multisampling support for both color and depth and can fall back to Vulkan after a Direct3D shader setup failure.
- Mission VSync can be disabled in the settings file. An opt-in mission log records graphics startup and the simulation's exit status.
- Windows builds exclude the DOS projection debug shader and run with GPU validation disabled.
- Full-turn turrets can fire across the ±180° aiming boundary. DOS scenery clipping scales with the viewport on wide displays.

## 1.0.21 (2026-12-12)

- Detached arms disappear from the cockpit when they are lost. Zoom updates every rendered frame and still resets to 1× with Ctrl+Z.
- High display detail keeps full mech models visible farther out and prevents rapid switching near LOD boundaries. The simulation retains the original DOS collision distances.
- Light Amplification transfers less HUD texture data during palette fades. The DOS renderer skips redundant work on clipped polygons when looking around the cockpit.
- DOS Satellite View and cockpit rendering use the authored scenery, projectile, fire, smoke, jet and death effects more consistently. Moving and detached objects follow the original draw order and physics.
- DOS weapon mounts, convergence, wrecks, scenery collision and AI movement follow the original fixed-point rules more closely. Target and waypoint selection honor custom bindings and share the cockpit and autopilot state.
- The Mech Lab preserves installed variants and their ammo links, uses the original engine and heat-sink rules, and fixes critical-slot editing and weapon selection. Combat Simulator uses the saved difficulty when generating opponents.
- Cockpit control edits persist in the install folder and report binding conflicts. Shell audio uses the original Effects and Voice behavior, and ambience stops when leaving halls or entering campaign cinematics.

## 1.0.20 (2026-12-12)

- Briefing and Aftermath use the original bitmap font consistently. Debriefing ambience stops when logging off before a cutscene.
- The Mech Lab shows Delete for installed custom variants and keeps the mouse pointer visible in the confirmation dialog. Deleting a weapon selects the top remaining weapon.
- The 3D cockpit stays enabled while zooming. Ctrl+Z holds at 1×, Ctrl+Up looks down, and Group Fire follows the selected weapon's group.
- F5 through F9 select the right MFD mode directly. The radar arms reach the rim, and the target camera frames just the selected mech or structure on black.
- Combat Simulator opponents have no clan decals. Level-of-detail thresholds stay consistent at the same drawable height on standard and ultrawide windows.
- Light Amplification refreshes HUD sprites as they are drawn. The DOS renderer avoids repeated fills for clipped polygons when scanline records describe the whole face.

## 1.0.19 (2026-12-10)

- AI collision recovery advances on DOS frame ticks. Autopilot, formation steering and moving scenery use the original timing and fixed-point movement rules.
- Projectile collision uses the previous frame’s hull and the current camera selects detail for the next frame. Scenery contacts, wreck inspection, waypoint arrival and cockpit shake use DOS thresholds and timing.
- The DOS look draws directly at 320×200 with the original VGA aspect. Radar and satellite map geometry scale to that grid. The widescreen HUD anchors the satellite range and bearing to the left edge.
- DOS palette fades and effect sprites follow the current palette across renderer switches. `drone` enables the free-eye camera and `clark` shows hidden edges in the DOS and Enhanced looks.
- Mission equipment uses archive IDs even when its accompanying names are stale. Custom loadouts still resolve by filename.
- Comparisons against the original DOS executable passed 220,688 checks across 97 groups. Both 63-scenario single-player sweeps passed, with fallback attacks in seven scenarios per sweep.
- Switching renderers preserved simulation, audio and sampled frames across all 23 campaign openings at 320×200 and 640×480, and across three scenes at 1024×768.
- Small differences in animated weapon mounts can still change grazing hits. Pixel-level rendering and some cheat effects still differ from DOS. Original Windows 95 parity remains unverified.

## 1.0.18 (2026-12-03)

- Autopilot steers from the current position and restores the pilot's throttle when disengaged during obstacle avoidance. Short native frames preserve small changes in sideways velocity so shallow turns work at high refresh rates.
- Jump jets, scenery collisions, and rebounds use DOS movement rules. Mechs follow moving lifts, and other moving scenery animates on the original mission clock.
- The cockpit shows **Shutting down** and **Overridden** under the heat bar. Heat, jet fuel, and weapon controls follow the original controller timing.
- AI obstacle checks inform jump decisions in the same frame. Weapon convergence, projectile hits, splash damage, and detached wreckage follow the original combat update order.
- Positional sounds follow moving objects. The DOS renderer skips building scanline records when Image Enhancement draws wireframe.
- All 23 missions passed both campaign test modes. The DOS comparison suite passed 134,137 checks. Mac frame rate at 2× anti-aliasing and Win95 parity still need direct testing.

## 1.0.17 (2026-12-02)

- At high native resolutions on macOS, DOS and Enhanced render Gouraud-shaded polygons using GPU coverage and palette interpolation. The palette stays the same, with some changes to edges and dithering. The three original resolutions and `render=full-native` retain the DOS scanline fill.
- The DOS renderer uses a lighter shader for the horizon and skips vertex work for polygons rejected by its draw list.
- Titanium Image Enhancement draws coloured outlines with black polygon interiors. The regression test covers both terrain and cockpit geometry.

## 1.0.16 (2026-12-02)

- Turrets aim and acquire missile lock from their DOS object centre.
- Scripted AI can engage invisible mission turrets and checks the range of the selected enemy. An attacker that is already the assigned target no longer restarts the fire timer.
- AI rule transitions release saved orders so later mission nodes can assign a new target. New assignments replace the previous combat focus.
- AI units aim and patrol around the targeted structure's object centre, including when a mission node assigns it.
- Weapon volleys and recycle timers use whole DOS ticks. An empty weapon slot ends the volley without releasing another shot.
- Weapons use the muzzle selected by their loadout. A missing muzzle clears the firing latch without consuming ammunition or generating heat.
- AI aim commands use the original yaw and pitch input steps. The player’s torso advances toward the previous controller input on whole DOS ticks.
- The player's heading wraps after each full turn, keeping radar and aim stable after repeated rotations.
- Joystick, autopilot, and Feet to Torso steering engage the walking turn at zero throttle, as the keyboard does.
- AI units respond to a new attacker during the current controller update and finish their assigned task when the original target is destroyed.
- Anti-missile detection, dodge probes, and fall braking use each unit's actual centre, including for fixed-elevation vehicles.
- Reversing and immobilized AI units skip obstacle scans. Avoidance chooses its turn direction using DOS bearings.
- An AI weapon finishes its volley after losing the target. New projectiles begin moving on the next simulation frame, and guided missiles use the original integer steering calculation.
- Direct hits detonate volatile structures immediately. Fixed-elevation vehicles retain vertical collision momentum at their authored depth or altitude.
- Target brackets and both cockpit target views use the unit's actual centre. MASC malfunction rolls use the mission clock and the DOS random table.
- AI units start an attack manoeuvre before issuing its movement and fire commands. Missile warnings occur when the AI starts the volley.
- Projectiles of every weapon type use the DOS integer motion and hull intersection. Autopilot retains its steering demand while airborne.
- Projectile hits choose front or rear armour from the original fixed-point bearing.
- Mission node changes follow the unit controllers. AI units restore the previous target when an interrupted order resumes and clear the old attack manoeuvre when they change orders.
- Objective reach uses object centres in three dimensions. Dropship running lights animate using the mission palette.
- Unit movement and aim update before projectile flight. NPCs choose and fire their weapons in the same controller update after startup.
- Projectiles resolve in the original mission pool's slot order and move once per simulation frame. A full pool still counts the attempted round in the debriefing.
- Player fire presses are checked before weapon recycling. Pulse weapons follow the DOS repeat rules, and each successful release uses the original flash and sound rules.
- Positional sounds use the original object centres and whole-tick travel delay.
- Positional sounds and cockpit weapon sounds use the original playback-rate variations. The cockpit torso sound follows the original two-degree servo threshold.
- Impact effects keep their pool slots through the projectile pass and apply blast damage before their timers expire.
- Splash damage follows DOS unit order and skips wrecks that have broken apart. The original `kaboom` cheat starts an expanding blast at the selected unit.
- Detached parts keep their release orientation, intercept shots, obstruct AI fire, and can be destroyed.
- AI pilots check the original firing arc and the first obstruction on the line to their target.
- Jump-jet effects and sounds use the posed nozzles. The low-fuel cue and ground-impact sounds follow the original timing and chance.
- Jump-jet lift, vertical damping, and thrust loss from damaged jets use the original fixed-point arithmetic. Fuel burn and jet heat use whole mission ticks.
- Ground contact and hard landings use the original timing, fall damage threshold, and rounding for both legs.
- Weapon convergence follows the cockpit eye during a fall, checks the full DOS ray, and uses the previous eye pose for the range scan.
- Submarines, hovercraft, and other fixed-elevation units use whole-frame drive and steering. They hold horizontal momentum during a rebound and retain the earlier unit's contact when resolving mutual collisions.
- Walkers use whole-centimetre motion and keep their momentum through turns. The player's drive servos stay on the original clock when stepping off a slope, and unusable jump jets no longer interrupt walking.
- Player and vehicle gait keys set acceleration timing on the original frame. NPCs use the DOS wall-follow ray and preserve their current controls between scans.
- AI manoeuvres use absolute deadlines and finish their steering on the last frame. Patrols advance on whole mission ticks. Walkers use the previous controller update’s speed and steering demands. Their footsteps play during the unit controller update.
- Obstacle probes use the DOS sphere test for scenery and unit pieces, and recognize cockpit pieces as passable. Autopilot uses the DOS wall-follow endpoints, wraps its obstacle bearing after a full turn, and follows the mission clock.
- Weapon-group keys follow DOS priority and share one trigger latch. Releasing the last fire key advances selection within the current group.
- Cockpit criticals roll for all 29 DOS instruments, including the target viewer at slot 17.
- A damaged target viewer shows static even after the pilot clears the selected target.
- Turret gun elevation stays visible as the renderer changes the model's level of detail. Mechs pitch their torsos when aiming, and collision models follow the tilt.
- The legacy OpenGL renderer builds with system headers that declare `uabs`.

## 1.0.15 (2026-12-02)

- AI targeting uses DOS fixed-point bearing, elevation, and range calculations.
- Initial power-up uses the DOS random table and controller order. Positional startup sounds outside the mission's sound range leave the startup sequence intact.
- Leaders assign mission targets one unit per controller frame. AI fire decisions use absolute DOS ticks.
- Lancemate attack orders direct both aiming and weapon fire at the assigned target. Attack and Defend also accept a selected structure.
- Invisible mission turrets run their weapons, and turrets under hold orders follow the DOS controller startup sequence. Group-fire AI fires the ready weapons in its default group together.
- Player and AI missile lock use DOS range, angle, and timer rules.
- The scenery check after a large-unit collision extends the movement probe with DOS fixed-point arithmetic.

## 1.0.14 (2026-12-01)

- AI startup timers begin on the second simulation frame. Startup and restart timers stay offline through the deadline tick, as in DOS.
- DOS obstacle and line-of-sight probes use the original unit bounds and integer intersection test, including for vertical probes.

## 1.0.13 (2026-11-30)

- AI units begin driving on the frame after their controllers come online.
- Unit collisions resolve in DOS slot order and include sideways momentum. AI collisions with large units use the DOS contact position and rebound speed.
- AI units scan for obstacles during their attack approach. The interval between scans follows the DOS mission clock.
- Large-unit AI collisions retest the projected position against scenery. A scenery hit keeps the unit at its starting position and doubles its rebound.

## 1.0.12 (2026-11-30)

- Player startup uses the original DOS timer. Weapon cycling and targeting wait until the controller is online.
- Projectile launches use the DOS fixed-point course and muzzle offset, carry over elapsed weapon ticks, and roll dispersion only for missile kinds.
- Torpedo impacts use the original integer hull-sphere test. Shots can reach the outer hulls of large submarines, and blasts use their actual centres.
- The anti-missile system uses the DOS approach test and rolls an interception distance for each incoming missile.
- Leaders idle when ordered to follow themselves, and surviving units inherit the leader’s orders.
- Target cycling and nearest-enemy selection measure range from the unit centres.
- Large class 2 units use their authored contact radii. Player collisions use the DOS projection and rebound, and submarines hold their assigned depth between collision steps.
- Fixed double elevation on animated submarines and other class 2 units in the DOS view. Their models, cockpit points, and weapon mounts use the original elevation.
- Guided projectiles steer at the actual centre of submarines and other units that move at a fixed elevation.
- Torpedoes move in whole centimetres per frame with the DOS engine’s signed 16.16 velocity arithmetic and fixed-point guidance.
- A NARC beacon on the player cannot create a missile lock when no target is selected.
- Player missile locks use the centres of the firing unit and target, include the exact maximum weapon range, and count down in whole DOS ticks.

## 1.0.11 (2026-11-30)

- F9 and F10 can follow Torpedoes, Arrow IV missiles, and NARC beacons. A non-missile launch clears the candidate for a new camera view.
- Gauss and autocannon hits throw debris, with the original counts for unit, structure, and ground impacts.
- Long projectile steps use the original Euclidean normalization and retain the resulting polygon contact point.
- Unit and ground impacts create their simulation effects even when the renderer is absent.
- Blasts apply damage after projectile impacts, including on their final frame.
- LRM heat uses the original fixed-point weapon table values.
- Shots test scenery polygons from the front and in the model's authored order.
- Below-zero ground impacts appear where the projectile crosses the surface.
- Debris uses the mission's chunk pool and the original 1,820-tick lifetime.
- Machine gun hits on units place sparks one metre back along the shot in the horizontal plane.

## 1.0.10 (2026-11-30)

- Projectiles stay live below elevation zero until impact or expiry. The anti-missile system can track them there.
- Projectiles collide with terrain polygons and moving platforms. Face intersections use the DOS engine's fixed-point rounding.
- Blast effects can damage scenery with unit splash damage disabled, using the DOS engine's per-frame damage rounding.
- Overheat override uses the original cook-off roll based on the whole DOS clock ticks in each frame.

## 1.0.9 (2026-11-21)

- **Cockpits: no more lines of light between the pieces (DOS and ENHANCED looks).** A cockpit corner between the
  cockpit set's own near plane (8 cm) and the renderer's (farther out) was cut by the renderer, not by the original's
  integers, so the piece came out short of the original's span and the world showed through along its edges - the
  Warhammer IIC's struts, the Marauder IIC's upper struts in bright streaks. Such a polygon now takes the original's
  path (the camera integers, the span's own coverage). DOSBox NEWCSCN1, standing, 12 s: the Warhammer IIC 581 pixels
  from DOS (3290 before), the Marauder IIC 251 (5980); the other cockpits, the 23-scene comparison (138 frames) and
  `make check` unchanged. Mirrored in the legacy renderer.
- **Enemies checked against DOS (no change):** the armour factors are the original loader's (GBL 0x4d670: the player
  x 4; enemies x 1 / 3 / 4 on Easy / Medium / Hard, the player's side x 3 / 3 / 4), and a Warhammer IIC standing still
  on NEWCSCN1 is destroyed in about 34 s under DOSBox, 44 s in the port. Since 1.0.7 the player's heat sinks also work
  at the original's rate on cold planets (most missions build every unit before the planet is read, so the temperate
  rate) - you overheat sooner there than in 1.0.6, as in DOS.

## 1.0.8 (2026-11-21)

- **Releases: no legacy Windows zip.** The 32-bit legacy Windows build is no longer built for releases - it has not been
  tested on its target yet; it stays in the source (README "The legacy build"). A release is now the macOS app, the Linux
  tarball, the Fedora RPM and the Windows zip.
- **The 1.0.7 release failed to build:** the legacy Windows build (SDL2) had no `SDL_HideCursor` (1.0.7's menu pointer), so
  its job failed and with it the release. The SDL2 build has it now (`src/sdlcompat.h`); 1.0.8 is 1.0.7's game.

## 1.0.7 (2026-11-21)

- **Releases as the MW2 port's:** a Linux tarball (x86_64, `GBL-Port-<version>-linux-x86_64.tar.gz`, SDL3 inside, runs
  where it is unpacked) replaces the Debian package; the macOS zip holds the app alone; the Windows and Linux builds use
  SDL 3.4 (the menus' sharper scaling). The Fedora RPM and the Windows zips are as before.
- **Menus: the original's mouse pointer.** In a window the menus showed the system's arrow; they now draw the game's own
  grey pointer, over everything on every screen, as the DOS game does, and the system's arrow is hidden over the window.
- **DOS and ENHANCED looks: fast on graphics chips at high resolutions.** 1.0.6 was still far too slow on a real
  graphics chip at a large window (an Apple M4 Pro at 3600 x 2260 with 4x anti-aliasing: about 7 frames a second). The
  fill that copies the original's polygon drawing exactly worked out each polygon's corners from scratch - their
  position on screen, the cut at the near plane, the original's clip at the screen's far edges - again for every single
  pixel of it, millions of times a frame, with large scratch tables a graphics chip handles badly. That work is now done
  once per polygon per frame on the CPU, where the game already builds the original's draw list, and the graphics chip
  only looks up the polygon's two edges on the pixel's row. The cockpit's polygons go the same way. The picture is the
  same to the pixel (every GBL mission, six views each, outside and from the cockpit, DOS and ENHANCED, with
  anti-aliasing, tracers, against 1.0.5). On the test machine's software renderer the world now draws about 2.4 times
  faster than in 1.0.6, nearly 4 times faster than 1.0.5, and faster than the early-November build on which the DOS
  look still ran smoothly on a Mac; the work left for each pixel is a small fraction of what it was, and that is where a
  graphics chip gains the most.
- **Overheating checked against the original DOS game.** The heat itself was already right: with group fire held, the
  heat bar is full in about 3 seconds, "Heat level critical" and "Shutdown sequence initiated" are spoken, and the 'Mech
  shuts down about 8 seconds after you start firing, as in DOS. The DOS game shows no "Shutdown..." text next to the heat
  bar (the label stays "Heat" in green, at every screen size), and it only shows the heat messages as text when the
  voices can't play; the port does the same. Three things did differ, and are fixed:
  - **Cold planets:** the original only applies a planet's cooling bonus to the 'Mechs it loads after the planet's data,
    and in most missions every 'Mech, yours included, is loaded first. On those planets the port cooled every 'Mech two
    to five times too fast, so you could fire much longer before overheating, and a shut-down 'Mech cooled off before its
    ammunition could explode. Missions that load the planet first keep the bonus, as in
    DOS.
  - **Invulnerability cheat:** if your 'Mech stays shut down with its heat over the top for 10 seconds, its ammunition
    still explodes and you lose weapons, as in DOS - only the death is prevented. Before, nothing happened.
  - **Holding the trigger through a shutdown:** a volley cut off by the shutdown is lost, and after the restart the
    weapons only fire again once you press the trigger again, as in DOS. Before, the port finished the old volley and
    fired everything again the moment the 'Mech came back up, often straight into a second shutdown.

## 1.0.6 (2026-11-21)

- **DOS and ENHANCED looks: much faster again.** Since 1.0.0 these looks drew the world far more slowly on real
  graphics chips (an Apple M4 Pro at its full Retina resolution: 7 frames a second). The first audit round's fixes (the
  mountain clipping, the stripes at a mountain's foot, the tracers) had put code into the per-pixel fill that only a
  handful of polygons ever need, and a graphics chip pays for such code on every pixel, used or not. The fill is now
  built twice: an everyday version without that code, and the full version for the few polygons that need it (marked
  by the draw list the game already builds each frame), the tracers and the cockpit. The picture is the same to the
  pixel (every GBL mission, six views each, DOS and ENHANCED, against 1.0.5); the world draws about 1.6 times faster on
  the test machine's software renderer, and the gain should be larger on a graphics chip, where the unused code cost
  the most.

## 1.0.5 (2026-11-20)

- **macOS: missions launch again with anti-aliasing at 8x.** 1.0.3's start-up step that builds the graphics pipelines
  behind the drop screen asked for the anti-aliasing setting as chosen, not as the graphics chip can do it (an Apple M4
  takes 4x at most for the window); the chip refused, and the game stopped before the mission ("rasterSampleCount (8)
  is not supported by device"). It now uses the same lowered setting the mission draws with, and a pipeline the chip
  refuses at that step is skipped instead of stopping the game.

## 1.0.4 (2026-11-20)

- **macOS: the app's new icon** - the artwork fills the whole square and macOS rounds its corners, as current macOS
  expects; the old icon had its own rounded frame, so it showed as a smaller tile inside the system's.

## 1.0.3 (2026-11-20)

- **Levels of detail at large window sizes:** the distances at which 'Mechs and objects switch to their simpler models
  grew with the window's width. They now stop growing at the original's widest mode, 1024 x 768, so a big window no
  longer keeps distant 'Mechs at a finer model than the original shows. Smaller windows still scale down as before.
- **Enemies no longer shoot through hills.** The enemy's line-of-fire test only checked buildings and other units, not
  the large terrain pieces (mesas, ridges, ice shelves). The original checks everything in its collision list, so an
  enemy now holds its fire when a hillside is in the way.
- **A near miss no longer wakes a unit.** The game treated you as attacking whatever you had targeted as soon as you
  fired. In the original you only count as attacking a unit once one of your shots hits it, or when you run into an
  enemy. Resting units therefore stay asleep when your missiles fly past them.
- **"Enemy power-up detected" only for 'Mechs and vehicles.** Turrets power up silently in the original (they have no
  start-up sound and post no message); the port had announced them too.
- **The missile camera (F10, and the F9 weapon view) follows your newest missile**, as in the original. Before, any shot
  counted, so after firing a laser or a machine gun F10 had nothing to follow.
- **Mission cheats:** hold Ctrl, Alt and Shift and type the code, as in the original. `kent` invulnerability,
  `thundros` unlimited ammunition, `burr` heat tracking, `palex` destroys your target, `putz` wins the mission,
  `crillion` infinite jump jets, `merlock` time expansion, `gonzales` makes Ctrl+Alt+F a time compression key, and
  `voyeur` turns the rear view forward. `jumbo`, `dorcs`, `tik`, `drone` and `clark` show their messages only, and
  `kaboom` does nothing yet.
- **Flee from the in-mission menu** now sets off your 'Mech's self-destruct, as in the original; the game closes once the
  mission has ended. Before, it closed at once. The menu item, and the shell's FLEE TO DOS, now name the system you run
  the port on (Windows, macOS or Linux).
- **COMMAND COMPUTER:** after you give an order or pick a formation on a page you opened from the main COMMAND COMPUTER
  page, the menu goes back to that page instead of closing, as in the original. A page opened with its own key
  (Ctrl+F2 / Ctrl+F3) still closes.
- **Leaving a mission:** the HUD now fades to black with the view, as in the original; only the message bar stays lit.
- **Mission start at high frame rates:** the fade from black at the start of a mission lasts its full 2 seconds at any
  frame rate (on a fast PC it was over almost at once), and slow first frames no longer make the start-up jump ahead.
- **No more stall on a new install's first mission (Windows, Linux):** the graphics driver builds the game's shaders while
  the drop screen is still up, instead of during the mission's first frames.
- **Light amplification:** better frame rate - the colour table is no longer sent to the graphics card every frame.
- **ENHANCED / TITANIUM looks:** distant 'Mechs no longer switch to the first star's camouflage and crest when they drop
  to a simpler model.
- **Menus at 1920 x 1080:** the menus now fill the screen's height (4:3, centred), instead of a smaller picture with
  black bars on all four sides; in full screen the mouse pointer stays on the picture.
- **Game folder copied from Windows:** the folders inside it (`install`, `cd`, `music`, `titanium` and the disc's `GBL`)
  are now found in any letter case on Linux and macOS.
- **Windows:** `gbl.exe` is now stripped of its debugging data (smaller, and less likely to be flagged by antivirus
  heuristics).

## 1.0.2 (2026-11-16)

- **Satellite map (F3):** now drawn the way the original draws it - the ground shaded by height, 'Mechs, vehicles and
  buildings black with an outline in their side's colour, shots as small marks, the field-of-view wedge running out to
  the window's edge, and the nav and target markers placed by the map itself (a target off the map is shown at the
  map's edge). The aiming reticle and the target bracket are hidden while the map is up, as in the original. The zoom
  steps match the original's. The map looks the same in the DOS, ENHANCED and TITANIUM looks.
- **Hex glass and shield domes:** the glass panels of the trial arenas and the shield domes are drawn as the original
  draws them, as outlines and not as solid panels (DOS and ENHANCED looks; the TITANIUM look is unchanged).
- **Hits on buildings and other things:** shots hitting a building or another "thing" (including indestructible ones
  and wrecks) now show the structure impact effect, as in the original; before, they showed the ground impact.
- **HUD pictures:** when the HUD's small pictures are drawn enlarged, they no longer show a thin line from their
  opposite edge along one side.
- **Wrecks hidden until something is destroyed:** wrecks that sat inside their intact objects from the start of a
  mission - the reactors (BRAN), the aerofighters (FRAN), the dropships (JEEH) and the carrier (ZACK) - are no
  longer drawn or solid until the object is actually destroyed. Shots no longer stop on them.
- **Formations:** units in formation now stand around their leader as the original places them. Before, some turrets
  and blocks (BROW, GOLD, GREY) stood up to a few kilometres away from where they belong.
- **Group start points:** in the SABL mission each enemy group now starts at its own start point; before, every group
  after the first took the start point meant for the group before it.
- **Trials and training:** objectives in the trials and training missions that name the player are now recognised,
  so they complete as in the original.
- **Weapon list:** a weapon destroyed by a critical hit is shown dark, as in the original, not red.
- **Mech Lab:** choosing Endo-steel saves its mass at once, as in the original.
- **Mission data check (for developers):** a new tool, `make audit_missions`, loads every mission without drawing and
  reports units outside the mission area, far from their leader, floating or sunk, overlapping, wrongly shown or hidden
  objects and stray objects at the map's centre. Every finding in the shipped missions is how the original's data has
  it; they are listed in docs/gbl/audit_missions.md.

## 1.0.1 (2026-11-10)

- **Change the look during a mission:** choosing another look in the in-game menu (Graphics, Renderer) now changes it
  straight away, to and from TITANIUM too - no more "from the next mission" and no need to quit and restart. After a
  short pause the picture is drawn in the new look and the mission carries on exactly where it was: the 'Mechs, damage,
  enemies, objectives, timers and sounds are untouched, as if the mission had been played in that look all along. If
  the Titanium files are missing, the game says so and stays on the current look. The choice is still saved for the
  next missions and the menus.
- **The look no longer changes how the game plays:** a mission in the TITANIUM look now plays exactly as in the DOS
  look - 'Mechs stand and move with the DOS game's placement, shots and collisions use its levels of detail, and the
  missile smoke no longer moves the random rolls used for a MASC failure and the cockpit's damage static.
- Legacy build (OpenGL 1.2): the transparency test and two other drawing switches could stay off for a while after
  start-up, depending on what had been drawn before (a few cloud edges in the TITANIUM sky came out slightly different).

## 1.0.0 (2026-11-10)

The first full release: rendering, simulation, AI, missions, HUD, sound and the shell checked systematically against
the original DOS game's code (running its routines under emulation) and against DOSBox recordings.

- **Rendering, last checks against the original:**
  - **Standing height on sloped floors:** your 'Mech no longer stands 20-odd cm sunk into some sloped floors (the start
    floors of the GUI missions and others): the height on polygon ground now comes from the floor's corners as the
    original works it out, not from the slightly tilted surface direction stored with the model. The cockpit view in
    those missions now sits where the original's does.
  - **Underwater mission's sea floor (PETE):** the light under water comes from a light that drifts above you, as in
    the original, so the sea floor and the rocks are lit and visible; before they were lit from below and came out the
    colour of the water.
  - When an explosion briefly takes over a scene's light in a mission with no ambient light, the shading now uses the
    original's fallback level instead of going darker than black.
  - Tracer streaks that pass right by your cockpit or run far off the screen's edge are drawn the way the original
    draws them (a thinner, stepped streak) instead of as a full line; and a sliver of a polygon that fits in a single row
    of pixels is no longer drawn, as in the original.

- **Enemy AI and collisions, last checks against the original:**
  - A shot or a probe that meets a wall, a building face or the ground exactly on a corner or an edge now counts as a
    hit, as in the original (before it could slip through the outline of a face).
  - Enemy 'Mechs that bump into something back away only when the original would: not while already reversing,
    and not straight after a jump (landing against a wall or another 'Mech no longer sends them backing off).
  - **Enemy 'Mechs sidestep the original's way:** their short sidestep move now heads for a point about 100 m to
    their own side (or ahead and to the side when you are farther than 40 m), not to a point circling round you, and
    their flanking and sidestep moves steer by the original's waypoints - including the jump-jet turn, which now
    looks at the point they are heading for. Their circling attack (unused by the missions) circles round its target
    and returns to it from beyond 150 m as in the original.
  - Enemy 'Mechs spread round the 'Mech they attack as in the original: each target keeps its own count of the
    flanking positions taken (before, every target shared the counts of the attackers round you), so lancemates and
    enemies fighting each other no longer crowd or skip positions because of what happens round you.
  - Enemy 'Mechs set their speed in turns as the original does (from the turn they were already making), and back
    away at full speed even when running hot, as in the original (before they backed off at half speed above 65
    heat).
  - An enemy 'Mech out of ammunition that charges you self-destructs within 20 m measured in 3D, as in the original -
    not when it passes 20 m beside you on a ledge above or below.
  - Resting units hold the original's throttle setting while powered down (no visible change: they stay put until
    they power up, as before).
- **Sound, checked against recordings of the original:**
  - **Distant sounds carry as in the original:** weapon fire, explosions, footsteps and power-ups far away are heard at
    full strength (arriving later with distance, at the speed of sound) instead of fading out by 500 m - the
    original's fade only begins kilometres away. Ambient object loops (machinery, fans) still fade by 500 m, as there.
    Branson and Zack keep their 10 m hearing limit.
  - **Stereo placement as in the original:** a distant sound's left / right balance is set when it arrives, from where
    you are facing then (turning while it travels moves it), and follows your view while it plays.
  - **Ambient loops no longer crowd out other sounds:** machinery and other object loops have their own channels, as in
    the original, so with several of them running weapon fire and footsteps still get all eight effect channels.
  - **Your own power-up sound** at the start of a mission is heard at once and at full strength: on the mission's first
    frame the port listened from the start height below your 'Mech, so it came late and quieter, and in missions that
    start high up (Branson) not at all.
- **HUD colours, checked against the original's code and screenshots:**
  - **Target display:** a selected nav point's name turns from bright to darker yellow once your side has been there,
    as in the original; a targeted building's name is coloured by its side (green for your side's, red for the
    enemy's, blue for neutral ones) instead of always red.
  - **Damage display:** a location turns yellow and red by how much of its armour and internal structure together is
    left, as in the original - it no longer goes red as soon as the armour is nearly gone while the structure is
    intact, and heavily armoured locations stay blue until they are down to 75 points. The same grading colours a
    target's locations in the target display and image enhancement.
- **Enemy turrets and AI, checked further against the original:**
  - **Turrets now turn and aim their guns:** the big carrier and base turrets never visibly rotated, and their shots
    left along the turret's base direction - on Branson's carrier deck they landed 40 m away from you. Their body now
    turns and their guns tilt as in the original, and they hit what they aim at (tanks' turrets turn too).
  - **Resting enemies wake up when you come near:** units parked "at rest" by their mission (powered down) now notice
    an enemy within their sighting range and come online to attack, as in the original; before they slept until
    their mission script woke them (Branson's deck turrets let you stand under them for 14 s). A unit sent at a
    target keeps that target when its script moves on.
  - **Branson's carrier deck is as deadly as in the original:** the invisible defence points on the deck no longer
    distract the enemy turrets - the turrets fire on you as you ride the lift up (first hits about 8-9 s in, as in
    the original), including the turret far ahead that the defence points wake.
  - **Moving scenery keeps the original's pace:** spinning and circling objects (radar dishes, fans, patrolling
    aircraft) and lifts ran on the 3D-card edition's clock, about half a percent slow; they now use the DOS timing.
  - **MASC as in the original:** the speed boost (and its malfunction risk) works only while your 'Mech is striding
    on the ground - not standing still or with the jump jets firing - instead of whenever MASC was switched on.
  - Tanks and other vehicles on patrol no longer sweep their turrets from side to side (only 'Mechs scan with their
    torso in the original); a unit turning on an attacker or sent at a target by its lance leader takes its first
    shot after the original's short random delay.
  - Enemy 'Mechs jump up to a target above them only when the original would - when they can't see it from where
    they stand but could from its height - keep the jets on for a second as they clear the edge, and use their
    plain attack pattern against buildings and nav points.
- **HUD, missions and menus, third pass against the original's code:**
  - **Sound on Branson and Zack:** these two missions limit what you can hear to things within 10 m of you, as the original
    does - distant weapon fire, explosions and footsteps are silent there; your own weapons in the
    cockpit, radio and cockpit sounds are unaffected.
  - **Mech Lab masses:** every stock design's mass panel now matches the original's own calculation (checked by running
    the original's code on all 99 stock designs): the Rifleman IIC's second configuration shows 24 single heat sinks and
    64.75 T used (it showed 12 double sinks), and the Elemental's engine rating and heat sinks read as in the original.
  - **Hall of Honor and debriefing order:** pilots with equal rank, honor and missions, and objectives finished at the
    same time (or not at all), are listed in the original's order - the port now sorts exactly as the original's library
    routine does (checked against it on thousands of lists). With many fresh pilots this decides who appears in the Hall.
  - **Heat bar label:** always reads "Heat", as in the original - the red "Shutdown..." / "Overridden" labels came from
    the 3D-card edition and do not exist in this game. Jettisoning ammunition says "Ammo for current weapon
    jettisonned." exactly as the original spells it.
- **HUD, mission messages and menus checked against the original's code** (second pass):
  - **"Enemy power-up detected"** now comes the moment a sleeping or shut-down enemy starts powering up, with its
    start-up sound, as in the original - not 6-8 seconds later when it is already up and moving.
  - **Starting up:** the radar's ring and view lines are drawn thin and in the radar's own colours while the cockpit
    powers up, as in the original (they were thicker and paler until the HUD came on).
  - **Altitude tape:** flying or standing more than 200 m up now shows only the ">200" marker, as in the original,
    instead of the tape's top end.
  - **MASC:** the HUD shows "MASC" next to the speed while MASC is engaged, as the original does.
  - **Nav points in the target display:** a nav point you have already reached shows its "reached" emblem (the
    diamond), as in the original.
  - **Message lines:** when both lines are busy, a new message replaces the one that would stay up longer (the
    original's rule) - e.g. toggling the autopilot no longer wipes "MASC engaged."; short messages stay up for the
    original's 2 seconds.
  - **Mission objectives (F12)** sit where the original puts them (a few pixels lower, more at 1024x768) and use the
    original's blues.
- **Simulation checked against the original game's code** (an automated comparison that runs the original program's
  own routines on thousands of inputs, tools/audit): fixes where the port still followed the 3D-card edition or its own
  guesses -
  - **Heat:** on frozen worlds (-100 degrees and colder: Branson, Claimant, Pete, Zack) heat sinks now dissipate 2.5x
    the normal rate, as in the original (the port gave 2x); overriding a shutdown at full heat now risks an ammunition
    explosion about once in 1.5 minutes, not every few seconds.
  - **Turning:** a 'Mech's legs now take a moment to start and stop turning (it runs on a few degrees after you let go),
    as in the original; computer-run units no longer spin on the spot, a 'Mech with a leg shot off can't pivot standing
    still, and nothing steers its legs in mid-air without jump jets.
  - **Enemy behaviour:** tanks, hovercraft and aircraft use the original's single straight-at-you attack instead of the
    'Mechs' flanking and dodging; Elementals use their own jumping table; skilled pilots' turning jumps last until they
    land; manoeuvre timings as the original's; turrets aim at the original's slower rate and turn the short way round
    when you circle behind them.
  - **Collisions:** ramming and landing on another 'Mech do the original's damage (landing on a heavier 'Mech's head
    twice what it was).
- **DOS look, checked against the original frame by frame** (a new automated comparison of every GBL mission against
  DOSBox, tools/audit/render_audit.py):
  - **Mountains no longer spill over the ground at their foot:** standing close to a mountain, one of its faces could
    cover the ground in front of you in a big dark wedge. The original cuts such polygons to the screen's range before
    filling them; the port now does the same.
  - **Water and ground faces passing under you no longer paint over cliffs:** looking up in a canyon (SACH), a
    stream's surface running back under the 'Mech could be painted across the canyon wall in blue. Cutting such a
    face where it passes the eye overflowed a sum the original works out in 64 bits; the port now does the same.
  - **No more shading stripes at a mountain's foot:** where a face reaching past the screen's edge is cut, its shade
    and texture at the cut are now worked out from the 3D position as the original does, not along the screen.
  - **Autocannon and machine-gun tracers are visible:** the bullet's two dark tracer streaks were not drawn at all; they
    are now drawn pixel for pixel as the original's line routine draws them.
  - **The haze above the horizon** is drawn row for row as the original draws it (its height, its stepped colours and
    their checkerboard - at 640x480 the checkerboard was the wrong way round), and missions without a haze setting
    (ASAH, FOST, JEEH, NEWC, TIM_) have the original's default haze instead of none.
  - **'Mechs keep their detail farther away at 1024x768 and above:** the distances where a 'Mech switches to a simpler
    model now grow with the screen width as in the original (115 / 272 / 720 m at 1024 wide, not 640's 72 / 170 / 450 m).

- **Legacy Windows build for XP-era PCs:** a second Windows zip (`windows-x86-legacy`): 32-bit, Windows XP SP3 and
  newer, a Pentium 4 / Athlon 64 (SSE2) and an OpenGL 1.2 card (GeForce 2, Radeon 7000, GMA 900, Voodoo 3 and newer).
  The same game and all three looks, drawn by a new OpenGL 1.2 fixed-function renderer (docs/RENDERER_GL12.md) on SDL2.
  Against the normal renderer: the DOS look the same to a few pixels a frame, ENHANCED and TITANIUM to a level or two.
  No multisampling; Combat Variables shows GPU OPENGL. Not yet tested on real XP hardware.
  - **Same missions on every build:** the simulation's atan2f is now the same function everywhere (the 32-bit C
    libraries' rounded differently, and one mission played out differently in a 32-bit build); a 32-bit build plays all
    86 missions exactly as the 64-bit one.

- **New renderer: SDL3's GPU API instead of OpenGL.** The game, menus included, now draws with Direct3D 12 or Vulkan on
  Windows (your choice in Combat Variables' GPU; the other one is tried if it can't start), Vulkan on Linux and Metal on
  macOS. OpenGL is gone, and with it Apple's deprecated OpenGL layer and its problems on the Mac. All three looks
  (DOS, ENHANCED, TITANIUM) draw as before: the DOS look matches the old renderer to a few pixels a frame.
  - **DOS look on the Mac:** the exact DOS polygon fill now runs on macOS too (it was switched off there because
    Apple's OpenGL got it wrong).
  - **New minimum hardware:** Direct3D 12 (feature level 11_0), Vulkan 1.0 or Metal (macOS 10.14). See README's
    System requirements. If none starts, the game tells you why.
  - **Windows fixes** (found running the Windows build under Wine): missions start from the menus again (the program's
    own path was doubled); the menus no longer crash at start when Direct3D 12 can't draw them and Vulkan takes over;
    a Direct3D 12 driver that can't run the game's shaders now hands over to Vulkan instead of stopping the game.

- **`gbl`** (`make gbl`): MechWarrior 2: Ghost Bear's Legacy as its own program, as GBL.EXE was. The shell is rebuilt
  from GBL's MW2SHELL.EXE:
  - the title and the Esc menu: Combat Variables (with TRANSITIONS), Cockpit Controls, Hall of Honor, The Keshik;
  - the Sibko roster, the three Ghost Bear halls, the Bloodname roll and the developer easter egg;
  - the Mission Computer, launch and debriefing, with GBL's trials and ranks;
  - the Combat Simulator, and the Mech Lab with Inner Sphere 'Mechs and the four new weapons.

  The game folder is `GBL-game/`, with a copy of the original GBL disc (FOLDER_SETUP.md), and gbl has its own settings
  file. If no game folder is found, it asks for one.
- **Simulation:** GBL's rules throughout:
  - the 35-weapon table (Inferno SRM / Streak, Torpedo, Arrow IV, rebalanced LB-X / Ultra ACs);
  - the AMS interceptor and the NARC lock;
  - 14 weapons per 'Mech and 255 projectiles;
  - the boss pilots of the Bloodright trials;
  - lifts and moving platforms, and invisible armed turrets;
  - the 22 new scenes, read from their loose `<NAME>.BWD` files.
- **Enemy dodging, as in DOS:** enemies dodge only the computer-controlled 'Mechs' missiles and PPCs, never yours. This
  was verified in DOSBox against the original MW2.EXE. The dodge direction also follows DOS.
- **Looks:** DOS (the default); ENHANCED (GBL's own models and textures in true colour, plus the Titanium fog);
  TITANIUM (the Titanium Edition's Direct3D look). The in-game videos have their own look: original, smooth, scanlines,
  CRT or curved CRT, and fill a widescreen display if you like (Combat Variables, FMV 4:3 / FILL / STRETCH).
- **HUD:** GBL's layout, with the 14-weapon list in two 7-row columns and the target viewer bottom left.
- **Sound:** the disc's CD audio as the music, the briefing and debriefing voices, and the menu clips' own sound. There
  is no MIDI, as in the original.
- **No CD check.**
- **Weapons and effects:** GBL's new projectiles are drawn in all three looks: the Torpedo, Arrow IV, NARC and the
  Flamer. The burning effect follows the 'Mech it hit. Each mission uses its own projectile and effect sets, with their
  own blast sizes, and shots start ahead of the 'Mech as in the original. Torpedo guidance matches it too.
- **Projectiles move once a frame, as in the original:** each shot advances by the frame's time in one step and then
  steers. A locked torpedo's curve now follows the original's at the same frame rate (checked in the underwater
  mission, PETE: torpedoes climb to the submarines and home in on the 'Mechs).
- **Aircraft and hovercraft fly:** fighters, helicopters, submarines and hovercraft hold their height as in GBL. The
  JumpShip fighters in the last mission now attack the ship.
- **Wrecks:** a unit that runs into a wreck blows it apart, as in the original, so escorts no longer get stuck (MARO).
- **The BRAN lift** carries you up into the station as in the original; the mission no longer fails at the start.
- **Cockpit Controls:** all twelve of GBL's control drivers, written to INPUT.MAP exactly as the original shell does,
  and a gamepad option (Xbox / PlayStation / Switch controllers).
- **DOS look matches the original more closely** (checked in DOSBox against GBL's own MW2.EXE at 1024x768 and 640x480):
  - the cockpit struts are pixel-identical;
  - distance fog is applied per polygon;
  - your eye sits at the original's height;
  - the HUD sits where the original puts it. This covers the radar circle and cone, the compass, the altitude ladder,
    the reticle, the weapon list's frame, the bars, the target viewer and the message line.
  - nav arrows are red, and the speed turns blue while reversing;
  - a red damage flash is skipped while a palette fade is running.
- **TITANIUM look:** animated textures (fires, smoke, flags) step as the Titanium engine does.
- **Frame rate on macOS:** the HUD no longer stalls the GPU, and the DOS look's extra shader work is left out of the
  TITANIUM look. Start with `MW2_PERF=1` to print the frame rate and where each frame's time goes; `MW2_PERF=2` also
  times the GPU's world draw.
- **Controls:** GAMEKEY.MAP and INPUT.MAP are read from your install folder (or the disc copy) in any letter case,
  exactly as GBL reads them, so edited key files are no longer ignored. The leftover debug keys are gone from missions.
- **Gameplay, as in the original (each checked against GBL's MW2.EXE):**
  - the external camera (C): an orbit camera you steer, also on the death camera;
  - each radar mode keeps its own zoom; `/` recentres torso and view;
  - nav points are marked reached only the original's ways; the AI and autopilot steer in whole degrees;
  - hit tests use the detail level a 'Mech is drawn at, and 'Mech-to-'Mech contact slides as in DOS;
  - units the mission marks as untargetable can't be targeted (e.g. ANDY's Ravens);
  - the overheat alarm follows GBL's heat rules; looping world sounds (wind, machinery) start as in the original;
  - dropships and gunships are drawn at their flying height.
- **DOS-look HUD to the pixel** (checked in DOSBox against GBL's MW2.EXE at 1024x768 and 640x480): the nav marker and
  target bracket use the original's integer projection, radar blips and the radar's cone and edge use its own top-down
  view, and the message bar is clipped as DOS clips it.
- **Dropping in at the start:** a 'Mech that starts above the ground drops straight down during the start-up, as in the
  original. It used to slide a little across the slope it landed on, which moved the cockpit view and the HUD markers.
- **Powering up and shutting down:** lancemates and enemies stay where they landed until they have powered up, with
  their torsos centred, and the start-up takes 6 to 8 seconds as in the original. A shut-down 'Mech coasts to a stop
  without bumping into anything, the shutdown order powers a lancemate down, and the next order starts it up again.
- **DOS look: cockpit struts as in the original.** The struts of cockpits that reach close to the eye (the Timber Wolf's)
  no longer show thin lines of sky along their seams, and lighting uses the original's own intensity, which can be one
  shade darker.
- **No gap at the horizon when the view rolls.** With the torso twisted and tilted the view rolls; the sky (and in the
  DOS look the horizon line) now rolls with the ground instead of staying level and leaving a sliver of black between
  them. All looks, both renderers.
- **BASS: the snow falls round you again.** The falling snow followed the map's origin instead of the player, so on most
  of the map it was far away; it now moves with you as in the original, at the original's height.
- **The sky object behind everything:** JESS's planets and the stars of BRAN and ZACK are painted before the world, as
  in the original, in the DOS, ENHANCED and TITANIUM looks; the stars (single points) now show in the DOS and ENHANCED
  looks as the original's one-pixel stars.
- **DOS look: surfaces at the same distance overlap as in the original.** Where two surfaces meet at exactly the same
  distance - a wall and the cliff behind it seen straight down the JESS hangar, a mountain's facets - the original's
  sort decides which one is painted on top, and the port now builds the original's list each frame and sorts it the same
  way, instead of always keeping the first one drawn. The mountains seen from the JESS plain now show every facet as the
  original does; where 'Mechs are in view the result depends on where they stand, as in the original.
- **DOS look: close walls no longer vanish at high resolutions.** Polygons nearer than the original's near plane are
  clipped there as the original does, and the fill's arithmetic no longer overflows in large windows - the JESS hangar
  walls stopped coming and going as you walk in.
- **DOS look: perspective textures as in the original.** Textured surfaces drawn in perspective (the scree slopes of
  JESS, dropship panels) now cover the same pixels and pick the same texels as the original, in its 16-pixel steps.
- **TITANIUM: SACH's waterfall and river.** Textured surfaces with no bitmap in the mission's texture set are no longer
  drawn as dark flat colours: Titanium leaves them out. In SACH the river shows the water ground beneath it and the
  waterfall its cliff face, instead of dark green slabs.
- **Torso tilt as in the original:** tilting the torso now turns the view by half as much, with the cockpit frame staying
  put and the reticle moving to where the guns point, and it reaches 60 degrees each way. With the torso twisted too, the
  view rolls a little, as the original's does.
- **TITANIUM look: draw order and back faces as Titanium.** Polygons facing away are not drawn and the rest are painted
  farthest first, so a turret against a cliff shows whole there too. Gouraud-coloured polygons are no longer fogged,
  as in Titanium.
- **Turrets on the hills in the DOS look:** the original paints its polygons farthest first, without a depth buffer, and the
  port now orders them the same way. A turret standing against or partly inside a cliff (Mannedorf's, in the first
  mission) shows whole, as in the original, instead of half hidden in the rock.
- **Thin parts in the DOS look:** flat-coloured and most textured polygons now cover the same pixels as the original's
  fill, as the shaded ones already did, so slivers such as the turrets' gun barrels stay solid instead of breaking into
  dots (not on macOS, where the exact DOS fill is off).
- **Heat, throttle and jets bars** ease toward their values as in the original, and the dH/dT bar reads the original's
  net heat.
- **Targets, radar and missiles aim at a building's or vehicle's centre**, not its model origin.
- **Enemy fire, as in GBL's MW2.EXE:** SRMs and Streaks now fly their full 497 m (they burned out at 380 m, so an
  enemy firing them from further off never reached you) and LRMs their full 1001 m; every weapon's reload and volley
  timing is GBL's own. A hit on the centre torso spreads over the left, centre and right torsos, as the original's damage
  display shows. Enemies aim and lock on from 'Mech centre to 'Mech centre, and a missile lock takes GBL's 2.0 s.
  An enemy 'Mech whose ammunition explodes is out of the fight at once, as in GBL.
- **Missile reticle while reloading:** the plain ring while the selected weapon fires its volley or reloads, as in DOS.
- **Cockpit Controls:** you can type the configuration's name (Backspace, Enter / Esc to finish).
- **Joystick / mouse menu files:** the GIDDI\<driver>.STD files are read as the original reads them.
- **SDL3:** the port now runs on SDL3 (3.2.12 or newer) instead of SDL2, with the same OpenGL renderer; menus, missions,
  sound and controls work as before. The macOS app, the Windows zip and the .deb bring their own SDL3.
