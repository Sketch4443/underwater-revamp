# Underwater Revamp

Brings the seafloor of Stormworks back to life: swaying kelp forests, coral and rocks, light rays, moving ripples of light, and water that gets murkier as it gets deeper.

An SWML mod (Stormworks Mod Loader) for Stormworks: Build and Rescue.

## What it does

- **Plants, coral and rocks** grow all over the seafloor by themselves, in every save. They are the game's own unused models, read from your install. They cast shadows and sway in the water.
- **Plants up to 4 m tall bend** when a vehicle or diver pushes through them. Taller ones stay standing.
- **Rocks are solid** within about 65 m of you, so you can land a sub on them, or crash into them.
- **A new underwater look**: light rays, ripples of light on the seafloor, and colors that fade with depth. It also works through the windows of a dry submarine.
- **Seen from above**, you can see the bottom near the beach, and deep water is dark and murky. There is less foam on the waves.

## Install

In the SWML window, open the **Community** tab, find Underwater Revamp and install it, then start the game through SWML. There is no addon to turn on.

## Multiplayer

You can use this mod on your own; nobody else needs it to see their game as normal.

Solid rocks are the one part that is more than looks. They only exist on computers that run the mod, so they work best when you host. If you host, vehicles near you can hit them, also those of friends who can't see the rocks. If you play on someone else's server, you can turn `solid_rocks` off.

## Settings

Change them in the SWML window. They update while the game runs.

| Section | What is there |
|---|---|
| `water` | color, clarity and darkness underwater, and how much sky you see through the surface |
| `depth` | how clear shallow water is, and where it turns murky. `shallow_tint` makes the shallows turquoise. |
| `surface` | murkiness of deep water, haze and foam, seen from above |
| `rays`, `ripples` | strength, size and speed of the light |
| `plants` | how many plants and rocks, how far away you see them, shadows, bending, solid rocks |

If the game gets slower, lower `distance` or turn off `shadows` under `plants`.

## After a game update

Made for Stormworks v1.15.33. On any other version, solid rocks and bending plants turn themselves off until the mod is updated. The water and plants keep working if the parts of the game they use haven't changed. The mod's line in the SWML window says what is on.

## How it works

- It changes the game's water and light shaders in the graphics driver while the game runs. A shader that isn't as expected is left alone.
- It draws the plants and rocks in the same step as the game's own solid objects, so the game's lights work on them.
- It reads where vehicles are from the game's physics, and sends rays straight down through it to measure how deep the water is.
- Rocks near you are added to the physics with the game's own functions for terrain, and taken out again when you leave.

It reads model and collision files from the game's `rom/meshes/undersea_assets` folder. It writes nothing except its log, changes no game files or saves, and doesn't use the network.

## Credits

- The live shader patching is based on [Glass Reflections](https://github.com/davidnendza/glass-reflections) by davidnendza (MIT license).
- The foam and the look of deep water from above come from the author's own Mountain View mod. Both can be used together.

## License

MIT, see `LICENSE`.
