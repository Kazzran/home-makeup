# Home Makeup (VISE Plugin)

![Home Makeup](assets/thumbnail.jpg)

A lightweight, vanilla-feel **VISE `.asi` plugin** for VISE that improves Lucia's and Jason's home mirror and sink freshening-up experience without custom menus or save edits.

> **Status (v1.3.x):** As of `1.3.x`, I am no longer looking to add features to the mod and am leaving it as-is for the foreseeable future, as it accomplishes what I wanted out of it to begin with (and I want to get back to actually playing!). I will still respond to comments, but as of right now the mod runs and performs how I want it to. It is built for a near-vanilla setup and is not compatible with large shop-overhaul mods that hook the same VISE catalog/unlock functions (such as ExtendedShops or Leonida Outfitters). Feel free to fork or download the codebase and tinker with it yourself under the MIT license. Thank you to everyone who has downloaded and rated the mod! :)

## Features

1. **Collected Makeup Magazines at Home (Native Submenu)**
   - Turns Lucia's Home Mirror **Makeup** menu into two native submenus matching the Salon: **Signature** (default + unlocked salon styles) and **Magazine Styles**, free to apply and remove at home while keeping Salon pricing untouched.
   - In `earned` and `off` modes, dynamically shows only the Makeup Magazine styles you have actually found/unlocked in-game. In `all` mode, unlocks all 8 Magazine Styles at home too.

2. **Buy-Once, Keep-Forever Salon Makeup Styles *(v1.1.0+)***
   - Buying any of the 54 Salon makeup styles at a salon permanently unlocks it for free in Lucia's Home Mirror (stored in `plugins/home-makeup-unlocked.txt` — your save files are never modified).
   - **Balanced Salon Pricing:** Unowned Salon styles cost **300%** of their base price at salons to reflect buying the look for keeps; once owned, having a stylist reapply it at a salon drops to a **50%** convenience fee and displays **`(Owned)`** next to the style's title at the Salon/Barber *(New in v1.3.1)*.
   - Configurable via auto-generated `plugins/home-makeup.ini` (`salon_styles = earned | all | off`, `salon_unlock_price_percent`, `salon_reapply_price_percent`).

3. **Buy-Once, Keep-Forever Hairstyles & Facial Hair at Home *(v1.2.0+ / Jason added in v1.3.0)***
   - **Lucia:** Buying any of Lucia's 86 Salon hairstyles at a salon permanently unlocks it for free in Lucia's Home Mirror **Hair** menu.
   - **Jason *(New in v1.3.0)*:** Buying any of Jason's 65 Barber hairstyles or 39 Barber facial hair styles at a barber shop permanently unlocks them for free in Jason's Home Mirror **Hair** and **Facial Hair** menus (using the same 300% unlock / 50% reapplication pricing in `earned` mode).
   - Organizes unlocked styles into dynamic native submenus matching the Salon/Barber layout, only showing submenus where you own at least one style.
   - **Hair Coloring & Creative Styles remain Salon/Barber-exclusive** with vanilla pricing.
   - **Hair Length Note:** The Game's native hair-growth length check still applies at home — if current hair is too short for a long style, it stays locked with the hint **`Current hair is too short (visit a salon for extensions)`**.
   - Configurable via `plugins/home-makeup.ini` (`hair_styles = earned | all | off`, `hair_unlock_price_percent`, `hair_reapply_price_percent`).

4. **Sink "Freshen Up" Refreshes Makeup Instead of Removing It**
   - In vanilla, using **Freshen up** at a sink washes off Lucia's makeup completely.
   - With this plugin, freshening up at a sink washes off dirt, blood, sweat, and wetness normally while **preserving** Lucia's currently worn makeup (including its applied checkmark in the mirror) and **resetting smudged/degraded makeup back to freshly applied**.
   - Manual removal (`F` / Remove Makeup in the mirror or at a salon) still works normally.

## Requirements

- **VISE** `0.6.2+` (ABI `1.6`)

## Installation

1. Download `home-makeup.asi` from the [Releases](../../releases) page.
2. Drop `home-makeup.asi` into your VISE `plugins/` folder.
3. Launch the game — no configuration required.

A small diagnostic log is written to `plugins/home-makeup.log` on launch. All runtime catalog and acquire-cost patches are cleanly restored on unload, and your save files are never modified.

If you're running a different mod handler like vicehook, feel free to fork the project or recompile it for your own setup.

## Building from Source

Requires **CMake 3.24+**, **MSVC (Visual Studio 2022 Build Tools)**, and the **VISE Developer SDK (`0.6.2+`)**.

```powershell
cmake -B build -DCMAKE_PREFIX_PATH="C:\path\to\vise-sdk"
cmake --build build --config Release
```

The compiled plugin is written to `build/out/Release/home-makeup-<version>.asi`.

## Credits

Developed by **Kazzran** with reverse-engineering and implementation assistance from **Antigravity (Gemini)**.

## License

[MIT](LICENSE)
