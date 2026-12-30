GTA VI Custom Radio (CustomRadio.asi v3.3.1)
============================================

How to add your own songs (survives Tequila / VODKA bin\ upgrades!):
  1. Drop any .mp3, .wav, .flac, .m4a, .aac, or .wma file (plus .ogg/.opus when
     Windows Web Media Extensions is installed) into any station folder under
     stations\<station_name>\.
  2. Name files as "Artist - Song Title.mp3" so the in-game Radio Wheel HUD
     displays both the Song Title and Artist automatically.
     Example: stations\vice_city_fm\Hall & Oates - Out of Touch.mp3
     Example: stations\v_rock\Twisted Sister - I Wanna Rock.mp3
     Example: stations\emotion_98_3\Toto - Africa.mp3
  3. Optional per-station overrides: drop a tracks.ini inside any station folder:
       [Hall & Oates - Out of Touch.mp3]
       artist=Hall & Oates
       title=Out of Touch
       gain_db=-2.0
       weight=1.5
       enabled=1
  4. Empty station folders stay 100% vanilla (zero overhead, zero audio changes).
  5. Optional stations\custom\ folder: completely disabled when empty; when populated,
     plays 100% custom tracks on CustomStationHost (default: the_vault_radio in
     bin\plugins\CustomRadio.ini).

Vice City classic song shortlist (92 era-matched recommendations across
Vice City FM, V-Rock, The Chamber, Emotion 98.3, Flash FM, and more):
  See CUSTOM-RADIO-RECOMMENDED-SONGS.md in the gta6-immersion-mods repository.

Settings: bin\plugins\CustomRadio.ini (MixMode, CustomTrackChance, MasterGainDb,
FadeMs, optional ReloadKey / NextTrackKey / ToggleKey).
Log:      bin\plugins\CustomRadio.log
