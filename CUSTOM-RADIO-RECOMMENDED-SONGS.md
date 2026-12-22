# Custom Radio — Recommended Songs & Station Mapping

> **No copyrighted audio files are included in this repository.** Bring your own legally obtained audio files (`.mp3`, `.flac`, `.m4a`, `.wav`, `.aac`, `.wma`), name each file `Artist - Song Title.<ext>`, and drop it into the corresponding folder under `<InstallRoot>\vise-mods\custom-radio\stations\`.

Every track below is verified **absent from all 24 GTA VI (`1.0.2.1`) radio stations** (note: *Hall & Oates — Out of Touch* and *A Flock of Seagulls — I Ran (So Far Away)* appear only as live bar-band tracks at The Rusty Anchor, not on car radio).

## Quick Tips
- **Automatic in-game HUD display:** Naming a file `Artist - Song Title.mp3` automatically displays both the **Artist** and **Song Title** on the native GTA VI Radio Wheel HUD.
- **Special characters in titles (like `?`):** Windows filenames cannot contain `?`, so name the file without `?` (e.g., `The Smiths - How Soon Is Now.mp3`) and add an optional `tracks.ini` entry inside that station folder with `title = How Soon Is Now?`.
- **Loudness normalization across eras (recommended):** 1980s masters and modern remasters/synthwave can differ by 10+ dB. Measure integrated loudness (EBU R128) to `-14.0 LUFS` and set `gain_db = <value>` per track in each station's `tracks.ini` (lossless, zero re-encoding), then tune `MasterGainDb` in `bin\plugins\CustomRadio.ini` if you want all custom tracks louder or quieter relative to vanilla radio.

---

## Recommended Tracklist by Station (92 Tracks)

### `vice_city_fm` — Vice City FM (50 tracks)
*1980s pop, synth-pop, new wave, Hi-NRG & classic Vice City vibes*

- `A Flock of Seagulls - I Ran (So Far Away)`
- `a-ha - Take On Me`
- `Billy Idol - Eyes Without a Face`
- `Bronski Beat - Smalltown Boy`
- `Bryan Adams - Run to You`
- `Corey Hart - Sunglasses at Night`
- `Depeche Mode - Enjoy the Silence`
- `Depeche Mode - Never Let Me Down Again`
- `Depeche Mode - Personal Jesus`
- `Depeche Mode - Policy of Truth`
- `Don Henley - The Boys of Summer`
- `Duran Duran - Hungry Like the Wolf`
- `Duran Duran - Rio`
- `Duran Duran - Save a Prayer`
- `Echo & the Bunnymen - The Killing Moon`
- `Gary Numan - Cars`
- `Glenn Frey - You Belong to the City`
- `Go West - Call Me`
- `Hall & Oates - I Can't Go for That (No Can Do)`
- `Hall & Oates - Maneater`
- `Hall & Oates - Out of Touch`
- `Joy Division - Love Will Tear Us Apart`
- `Kim Wilde - Kids in America`
- `Laura Branigan - Self Control`
- `Men at Work - Overkill`
- `Men at Work - Who Can It Be Now?` *(filename: `Men at Work - Who Can It Be Now`)*
- `Michael Jackson - Billie Jean`
- `Michael Jackson - Smooth Criminal`
- `New Order - 1963`
- `New Order - Bizarre Love Triangle`
- `New Order - Blue Monday`
- `Pet Shop Boys - It's a Sin`
- `Pet Shop Boys - West End Girls`
- `Philip Bailey & Phil Collins - Easy Lover`
- `Prince - When Doves Cry`
- `Q Lazzarus - Goodbye Horses`
- `Simple Minds - Don't You (Forget About Me)`
- `Spandau Ballet - Gold`
- `Talk Talk - It's My Life`
- `Tears for Fears - Everybody Wants to Rule the World`
- `Tears for Fears - Mad World`
- `Tears for Fears - Pale Shelter`
- `Tears for Fears - Shout`
- `The Human League - (Keep Feeling) Fascination`
- `The Human League - Don't You Want Me`
- `The Psychedelic Furs - Love My Way`
- `The Smiths - How Soon Is Now?` *(filename: `The Smiths - How Soon Is Now`)*
- `The Smiths - There Is a Light That Never Goes Out`
- `Wang Chung - Dance Hall Days`
- `Yes - Owner of a Lonely Heart`

### `emotion_98_3` — Emotion 98.3 (22 tracks)
*1970s–1980s soft rock, power ballads & emotional late-night drives*

- `10cc - I'm Not in Love`
- `Al Stewart - Year of the Cat`
- `Berlin - Take My Breath Away`
- `Bonnie Tyler - Total Eclipse of the Heart`
- `Chris Isaak - Wicked Game`
- `Crowded House - Don't Dream It's Over`
- `Cutting Crew - (I Just) Died in Your Arms`
- `Cyndi Lauper - Time After Time`
- `Electric Light Orchestra - Telephone Line`
- `Fleetwood Mac - Dreams`
- `Fleetwood Mac - Everywhere`
- `Fleetwood Mac - Gypsy`
- `Fleetwood Mac - Little Lies`
- `Foreigner - I Want to Know What Love Is`
- `Foreigner - Waiting for a Girl Like You`
- `George Michael - Careless Whisper`
- `Jan Hammer - Crockett's Theme`
- `Kate Bush - Running Up That Hill (A Deal with God)`
- `Prince & The Revolution - Purple Rain`
- `Sade - Smooth Operator`
- `The Police - Every Breath You Take`
- `Toto - Africa`

### `v_rock` — V-Rock (11 tracks)
*1970s–1980s classic & hard rock*

- `Boston - More Than a Feeling`
- `Dire Straits - Sultans of Swing`
- `Eagles - Hotel California`
- `Fleetwood Mac - The Chain`
- `Journey - Separate Ways (Worlds Apart)`
- `Queen - Radio Ga Ga`
- `Scorpions - Rock You Like a Hurricane`
- `Supertramp - Breakfast in America`
- `Supertramp - The Logical Song`
- `Toto - Hold the Line`
- `Twisted Sister - I Wanna Rock`

### `stockyard_fm` — Stockyard FM (5 tracks)
*Indie electronic, dark synthwave & night-drive electro (also works great in `stations\custom\`)*

- `Chromatics - Shadow`
- `College & Electric Youth - A Real Hero`
- `Desire - Under Your Spell`
- `Kavinsky - Nightcall`
- `MGMT - Little Dark Age`

### `flash_fm` — Flash FM (4 tracks)
*2000s–2020s pop, indie-pop & dance-pop*

- `Daft Punk - Something About Us`
- `Empire of the Sun - Walking on a Dream`
- `M83 - Midnight City`
- `Tame Impala - The Less I Know the Better`
