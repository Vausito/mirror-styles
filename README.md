# Mirror Styles

GTA VI single-player mod (VISE plugin).

![Mirror Styles](screenshots/cover.png)

**Download:** see [Releases](../../releases) (`Mirror-Styles-1.0.3.zip`, with checksums).

**My profile on LibertyCity:** https://libertycity.net/user/vausito/

![Hairstyle at the mirror](screenshots/mirror-hairstyle.webp)

The safehouse mirror normally only lets you trim or shave. With this mod, the
hairstyles, beards and makeup you buy at a salon or barber stay available at the
safehouse mirror, and you can switch between them for free, as often as you like.

  * Lucia: hairstyles and makeup. Jason: hairstyles and beards.
  * Magazine styles you have unlocked (by scanning the magazine) are included.
  * A style you buy shows up at the mirror within about 20 seconds, no restart needed.
  * Styles bought before installing the mod: only the ones you are wearing are found
    (see Known Limits).
  * No more "Current hair is too short": long styles can be picked after short ones.
  * Nothing is unlocked that you have not bought or unlocked yourself.

Everything happens in memory while the game runs. No game file is modified, and
this download contains no game files, code or assets.


## Requirements
  * GTA VI v1.0.2.1, played on PC with a runner that loads VISE (LMB, VODKA, ...).
  * VISE 0.8 or newer, with its Luau runtime (plugins\vise-luau.asi) enabled.
  * Your own copy of the game.


## Install
Easy way:
1. Close the game and extract the whole zip anywhere.
2. Double-click Install.cmd. It looks for your LMB and VODKA installs (and other
   VISE runners), shows which ones have VISE, and installs where you choose.
   If yours is not listed, pick [B] and select the folder that contains
   vise_core.dll (VODKA: the vodka.exe folder; LMB: the bin folder).
   The installer is a plain PowerShell script (installer\install.ps1): it only
   copies the 4 files below, nothing else.

By hand:
1. Close the game.
2. Find your VISE folder: the one that contains vise.ini, plugins\ and scripts\
   (LMB: the bin folder; VODKA: the vodka.exe folder).
3. Copy the "plugins" and "scripts" folders from this zip into it, so you get:
       plugins\mirror.asi
       plugins\mirror.txt
       scripts\mirror_tracker.luau
       scripts\lib\mirror_candidates.luau

Then start the game, load your save, and go to a safehouse mirror.
The styles you are wearing are picked up within about 20 seconds of loading your
save, and so is every style you buy from then on.


## Uninstall
Close the game, run Install.cmd, pick your install and choose [R]emove.
Or delete the four files above by hand. Optionally delete
scripts\.data\mirror_tracker.json (the list of styles the tracker has seen).


## Files And Logs
  plugins\mirror.asi                 the plugin (C++, source in the "source" folder)
  plugins\mirror.txt                 data: the styles and the mirror list each one goes in.
                                     Do not edit.
  plugins\mirror.log                 log, written by the plugin
  scripts\mirror_tracker.luau        notes which salon / barber styles you own
  scripts\lib\mirror_candidates.luau the 254 styles it watches
  scripts\.data\mirror_tracker.json  styles seen so far (written by VISE)

If something does not work, mirror.log says what was found and what was changed.
The plugin checks every value before writing it; if a value is not what it
expects (another game version, another mod changing the same thing), it writes
nothing and says so in the log.


## How It Works
  1. The mirror is one of the "shops" of the game's shop catalog, with a short list
     per category. The plugin finds the catalog the game is really using (another mod
     can load its own), copies each list to its own memory, adds the Magazine styles
     and the styles you own, and points the game to the new list. New purchases are
     appended live.
  2. The mirror only applies styles that use the mirror's (free) tariff. For the
     styles added, the salon tariff is switched to the mirror tariff and its
     price set to 0 in the price catalog in memory.
  3. The "too short" message comes from a length check in the game's "shared"
     script. The plugin changes 8 values there so the check never finds the worn
     hair piece. It waits until the script has fully loaded (5 seconds intact
     in memory) before touching it. To find it, the plugin asks the game where it
     is, and searches the memory only when it gets no answer.


## Known Limits
  * Only works with game version 1.0.2.1.
  * Styles bought before installing the mod: the game only remembers the style each
    character is wearing, not the ones they wore before. So the mod finds the styles
    you have on, and every style you buy after installing. Older ones have to be
    bought once more, then they stay at the mirror.
  * After buying a style, keep it on for about 20 seconds before buying the next one,
    so the mod has time to note it.
  * Hair colours and creative styles are not added (the mirror has no category
    for them).
  * Mods that also change the mirror shop or the "shared" script may conflict.
  * Wardrobe Studio: works with it since 1.0.2 (tested in game with Wardrobe Studio
    1.0.8 and VISE 0.9.7, on VODKA).
  * ExtendedShops: not tested in game together yet. The extra styles it adds to the
    shops are not added to the mirror, only the game's own styles are.
  * Modmee Character Editor: if your new hair or makeup doesn't stay, press F5 and choose
    "Return to Defaults", then "Follow game hairstyle" for hair, and "Return to Defaults"
    for makeup. This worked for one player, but it also removed Lucia's eyebrows, and the
    preview can still show the old hairstyle.


## Changes In 1.0.3
  * Fixed: on some setups "Current hair is too short" could still show up, with "script
    not found" in mirror.log. The game can put its script at an address where the mod did
    not look. The mod now asks the game where the script is, and does a finer search of
    the memory if it gets no answer. The mirror lists and prices did not have this problem.
  * If the script is not as expected (another game version, or changed by another mod),
    mirror.log now says so. The mod still leaves it alone in that case.
  * Tested in game on LMB and VODKA. The fix itself was checked outside the game only: no
    setup with the problem has tried this version yet.


## Changes In 1.0.2
  * Fixed: with a mod that loads its own shop catalog (Wardrobe Studio), the bought
    styles could be missing from the mirror ("copies found, nothing written" in
    mirror.log). The plugin now uses the catalogs the game itself is using, for the
    lists and for the prices, instead of fixed positions in the original files.
  * No more search of the whole memory for the catalogs.
  * If another mod adds its own styles to the mirror, both are kept.
  * Making a style free at the mirror no longer changes the price of styles added to the
    shops by other mods.


## Changes In 1.0.1
  * Fixed: the plugin searched the whole game memory every second, even when its work
    was done, and read past the end of memory regions. LMB and VODKA write each of
    those reads to their log (0xc0000005 at mirror.asi), which could cause stutter and
    huge logs. It now checks one known place and searches at most once a minute.
  * Fixed: the "too short" rule could come back if the game loaded its script again at
    another address.
  * README corrected: styles bought before installing the mod are not found, except the
    ones you are wearing.


## Building From Source
Visual Studio 2022 (x64 tools): run `src\build.bat`, which produces `mirror.asi`.
The other files of the release (installer, data, scripts) are in `package/`.
sites.h holds the 8 script locations (24 bytes before each value, used to
recognise the place, and the original 4-byte value). find_shared.h finds the script in memory.


## Disclaimer
Fan-made, free, single-player only. Do not use online. Not affiliated with or
endorsed by Rockstar Games or Take-Two Interactive. Grand Theft Auto and GTA VI
are trademarks of Take-Two Interactive. Use at your own risk.

License: MIT (see LICENSE.txt).
