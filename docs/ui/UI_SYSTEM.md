# K2 UI system

The design language of the K2 screen, measured from the charger test.

Updated 2026-12-31: the Cable library in Tools, a cable's rows, Compat on one page, one last stop on a charger card (0.2)
Updated 2026-12-15: Link, the place, Battery and K2 identities on section text rows (5.17)
Updated 2026-12-22: PD Spec results two to a row (5.10), Lines volts two to a row, Log facts, the K2 header scrolls, one contract form, Scan protocols in Tools
Updated 2026-12-22: Ripple plot, Envelope row (0.2)
Updated 2026-12-19: test names Scan protocols / Validate PD Spec; the step walk, the PD sweeps and Then PD Spec left the charger test

- **Reference.** The charger-test flow is the language every page speaks. The user named it the reference.
- **Sources.** Geometry and colours come from the code: `include/k2/ui/kit.hpp`, `src/ui/kit.cpp`,
  `include/k2/ui/ui_style.hpp`, `include/k2/ui/ui_widgets.hpp`, `src/ui/ui_charger_test.cpp`.
- **Renders.** 2x scale PNGs; names in this file are render file names.
- **The code wins** when a render and the code disagree. Section 8 lists every disagreement found.
- **Related.** `docs/ui/UI_DESIGN.md` holds the hardware facts, the navigation map and the input language.
  The skill `k2-micro-gui` holds the work loop and the paint budgets.

All coordinates are logical content pixels: x 0..207 on twin-rail pages and x 0..223 on Home.

## 0 Fieldbook (2026-11-12)

The Fieldbook rework (concept, branch `k2/fieldbook`) replaced the paging hub with a
Meter and six places (seven since the Battery place, 2026-11-13). The Bench list became the ring of 0.2 on 2026-11-20.
This section is current where it differs from a later one. The later sections keep the measured geometry of the parts that did not change.

### 0.1 Theme

Classic is the only palette (user decision 2026-11-13: Night and Paper are gone, there is no Theme row). It is one
`constexpr Palette` in `include/k2/ui/theme.hpp`. Every token of `ui_style.hpp` is a compile-time constant read from it,
so the old palette tables, the boot-time copy and the Settings reboot prompt are gone. The settings store writes the theme bits
(byte 6, bits 4..5) as 0 and ignores them on read, so a record that names Night or Paper loads as Classic.
Classic keeps cyan for amps and focus.

Flow trends use the pre-Fieldbook drawing (restored 2026-11-13 from `3c59f9e1`, `paint_qty` in `src/ui/ui_home.cpp`; the
trend painter `src/ui/home_cell.cpp` never changed). The field is black. The quantity's colour paints the digits, unit and status
edge. A dark tint column (`kVoltT`, `kAmpT`, `kWattT`) sits under a brighter 1 px level line (`kVoltL`, `kAmpL`, `kWattL`), with a
1 px `kRule` cursor gap. Stale is the grey pair (`kPanelBg` tint, `kFaint` line). Idle draws no trend. Over the limit is
white on `kError` with a `kErrD` bar track. Near the limit is the orange chip with orange digits and bar. `tests/test_ui_flow_trend.cpp`
renders the charge, ramp, idle, LAST and unplugged scenes. It asserts the line and tint pixels (and their absence after LAST
and unplugged) and the digit/tint contrast (WCAG 2.x). `K2_DUMP=dir` writes the Flow scenes for `tools/panel2png.py`.

### 0.2 Navigation (ring, 2026-11-22; 7 stops with views 2026-12-05; new order and the overlay 2026-12-31)

One carousel of seven stops. The order is a table (`ring::kOrder`); the `Pos` numbers are stored (`Long Back`) and sent to the remote, so they never move. Numbers and Graph carry two views each (2026-12-05). The unified 3-slice `6 LINK` page and the dedicated `7 TOOLS` menu are stops. Battery moved under `Tools > Other` on 2026-12-02 and keeps its `Menu::Battery` wire ID. `include/k2/ui/ui_ring.hpp` is the pure model (`tests/test_ui_ring.cpp`); `Ui::ring_*` wires it.

```
Home > Link > Numbers (Readings | Lines) > Graph (Trends | Ripple) > K2 > Log > Tools > (Home)
```

| state | PLUS / MINUS | OK | short Back | long Back |
|---|---|---|---|---|
| Ring view (the page is shown, the masthead carries its name) | the overlay names the previous / next page, wrapping | enter the page (Numbers too) | Home | the page chosen in Settings > Long Back |
| Overlay up | move its aim one page further | open the named page, entered | cancel: the page stays | as in the ring view |
| Entered (the page's own rows and actions) | scroll the rows (or step Charger / Cable / Sink slice on Link) | the focused slice / row's action | up one level; at the top level back to the ring view | the ring view on the same page |

- **Ring overlay** (user 2026-12-31; `Ui::ring_aim`, `draw_ring_aim`, `ring_tick`). PLUS and MINUS do not draw the next page: they move an aim, and a box
  in the middle of the page names it (208 x 44, `kBar` with a `kFocus` border; the name in font 24 between the names before and after it in dim font 12; seven squares
  show the place in the ring). The page underneath stays and stays live.
  - `ring::kPauseMs` (700 ms) after the last key the page opens in the ring view. A key that is held down puts the pause off. When the aim is back on the page in view the box
    only goes.
  - A page that a run keeps out (`ports_busy()` refuses a menu) is not skipped: its name is dim, `busy_reason()` stands in place of the squares and OK is dim. The box goes after
    `kToastDefaultMs`, or opens the page when the run ends first. Long Back to such a page shows the same box.
  - The box is a pill with a slot of its own (`lcd::PillHold::kMid`, 5.x pills): a press sends its rectangle and the changed key labels (at most 10524 px), taking it away repaints
    that rectangle of the page (at most 21728 px with the page's own ticks). A page switch sends 57600 px and more. Toasts and warnings stand beside it.
  - A turn of the screen keeps it. Any page or menu change drops it (the remote `page`, a started run), and so does the OK + Back chord.
  - Remote: `page` stays the page on screen; GET_STATE part 1 names the aim (`ring_target`, null without the box). `k2_remote.py press plus|minus` waits until the page is open;
    `--no-wait` returns with the box up.
- Boot lands on Home in the ring view. `Ui::goto_page`, the remote `page N`, `open_connection`, `open_place` and a started
  charger test land entered, because the caller asked for the page by name.
- Two-view stops (user 2026-12-05, merge lab Q4-Q6): Numbers = Readings (`DetailPage`) | Lines (`LinesPage`); Graph = Trends (`GraphsPage`) | Ripple (`RipplePage`). Each view stays its own page and `Page` id.
  - Entered at the top level, a short PLUS shows the second view and MINUS the first (`ring::view_flip`, `Ui::view_switch`). The strip names the other view on that key (`Lines` / `Numbers`, `Ripple` / `Trends`) and leaves the other key blank.
  - OK keeps the view's own action (Graphs Zoom, Ripple settings, nothing on Readings / Lines).
  - Ripple's settings rows use the kit value editor (`value_edit.hpp`). OK toggles Capture, Trigger and Envelope. OK opens Time / div and Scale; - / + step them (stopping at the ends, applied at once); OK or Back closes.
  - Ripple's plot: header p-p (`PA1` in front until the VBUS factor is measured), frequency, RMS, then the chips time/div and mV/div (`A` = auto) and HOLD.
    The numbers cover 500 ms. The dotted grid is 4 x 4 divisions with 0 mV in the middle; dim dashes at the left edge mark the extremes of the 500 ms; amber edge
    pixels and an amber `PA1 clipped` mean the signal leaves the scale or the pin's range; a trace at or below the noise floor is grey. Envelope keeps the rows
    the trace has covered in `kOkT`. The page ticks every 43 ms (`RipplePage::kRefreshMs`), other pages every 100 ms. Why: `docs/research/ripple-scope.md`.
  - The masthead names the view (`NUMBERS` / `LINES`, `TRENDS` / `RIPPLE`) in the ring and entered. The opposite rail is the view's own, one rule for every view page (Readings and Trends PK W / SAG V / PK A, Lines and Ripple V / A / W).
  - The stop keeps the view last shown (`Ui::views_`, RAM, Readings / Trends at boot).
  - Readings has no line volts (CC1, CC2, D+, D-: Lines view only); its receipt is 7 rows.
  - `goto_page` / remote `page 1`, `page 3` show Numbers on that view in the ring view. `page 5`, `page 6` open Graph entered on that view. A rotation keeps an entered view entered.
- Home entered keeps Home 2c: PLUS / MINUS move the hero, OK cycles the span, long OK resets the energy, Back exits to the ring.
  Graph entered: OK = Zoom, PLUS = Ripple view.
- Home names the offer in use (user 2026-12-31, replaces the charger's best of 2026-12-05): the V cell's maximum and trend scale are its top
  voltage, and the `PD CHG/SNK` box shows it over what the sink asks (`5-11V 5A` over `9.90V 5A`, `9V 3A`, `15-28V 5A`). A line holds 11
  characters of font 12. A longer text (`3.3-21V 3.25A`, `20.50V 3.25A`) puts its amps on a second line, 10 px down, inside its own half: 3 px
  between its lines, 8 px or more between the charger's half and the sink's, 2 and 7 px in landscape (user 2026-12-31). Shorter texts keep their size and place. A
  Request whose offer is not known, or that the charger refused: the charger's best offer and highest voltage.
- Trends' V ceiling is the same top voltage (`home::max_volts`, user 2026-12-31): `/9V` on a 9 V contract, `/11V` on PPS 5-11V.
- `6 LINK` is `ConnectionPage` in 3-slice Overview mode (`View::Overview`): full-height `208 x 238`, no permanent bottom footer.
  - Three sections of text rows (5.17): `CHARGER`, `CABLE` and `SINK`; the focused one expands. The contract is an outlined info box pinned to the bottom of the screen (user 2026-12-20): a document icon, `CONTRACT`, the PDO in use with the agreed current and the live V A, with Neg and Act watts in its heading. It takes no focus and scrolls with nothing.
  - The cable's power `LIMIT` is judged in the kind of the live contract: the best fixed offer for a fixed or no contract, the PPS / AVS APDOs for a PPS / AVS one. A cable that carries that offer by current and voltage never limits, and a 20V cable carries SPR's PPS 21V.
  - A section with data (the charger's offers, a read or plain cable or a direct plug, a request or an Identify read) lists one badge row per offer sorted by watts, the active mode kept in view. A state section (`No charger`, `Not read`, `PD missed`, `Type-C` ...) shows its word and up to two dim lines.
  - Chips mark exceptions (`3A?`, `LIMIT`, `LIM`, `CHIP`, `WARN`, `NO PD`) next to the plain facts (`PDx.y`, `Dual-role`, `SELF`). There is no provenance letter and no `LIVE` / `INLINE` chip, because an inline link is a normal state. The offer and e-marker source (sniffed or probed) stays in the data, the remote and the journal.
  - Entering (`OK`) enables Direct Slice Focus: `-/+` steps across Charger, Cable and Sink (the contract box is not a stop), `OK` opens that section's page (`View::Place`, 0.3).
- A detach ends the session. The held Charger and Cable slices stay readable but stale (grey hero, a `LAST` pill
  replacing the chips, no amber or green) until the next attach, which drops the old offers, e-marker and Request at once. A
  sink that leaves while the charger stays shows its Sink slice stale the same way.
- A section's page (`View::Place`, 2026-12-31: one page in place of Actions, the spec sheet and the Log; layout in 0.3). `Reset & re-read` (`Act::ResetLink`) is on Charger, and on Sink while a device is inline. With a spoof armed it presents the identity (Ra + re-attach) and, like the Ask, takes over a 5 V PDO 1, non-EPR contract, but only one nobody holds; when the Ra is refused the plain rescan runs and the toast names why (`Spoof not shown. Contract`).
  - On Charger, `Ask for 5A/EPR offers` (strip `Ask`) leads the actions when nothing is offered above 3 A and the cable may be why (`rdintent::link_cable`): PDO1's EPR bit, a charger rating (SCEDB PDP) above the best offer, or a top fixed level of 20 V at exactly 3 A. One press, never by itself: the K2 re-attaches as a 5 A EPR cable. Note `As a 5A cable. VBUS drops`, or `As a 5A cable. K2 reboots` when the charger powers the K2. Inline it is blocked (`Live sink. Unplug load`). Because the note says VBUS drops, the press takes over any 5 V PDO 1, non-EPR contract of the K2's own, held or not; a level above 5 V, EPR, the supply or its fuse, a trigger or a run refuse it with their reason, and a refusal leaves the spoof as it was.
  - The `CABLE 3A` chip needs certain evidence: the EPR bit, or a rating above 60 W over a 20 V 3 A top. Once a 5 A identity was presented and the charger kept 3 A (toast `Charger kept 3A`), the chip goes for that attach; the row stays.
  - Inline links, including mid-session links, arm a 2-press Hard Reset confirm, refused when bus-powered.
  - Standalone K2-owned contracts send sink Hard Reset when host-powered.
  - Other standalone/detached states run rescan + survey.
  - Cable has `Read e-marker` and `Save cable`, Sink has `Ask device` and `Save as twin`. A read ends on the same page, with the rows filled in. `Ask device` on an attached source reads `Asking` until a sign of a sink side shows; without one it ends in `No sink`, `Charger only, no sink side`, never the charger's own identity (`fusb302::identify_sink`). The tools and the three libraries open from Tools only.
- `7 TOOLS` is `ToolsPage` (`Menu::Tools`, appended right before `Menu::Count` to preserve wire page IDs): a full-height `kit::RowList` under two dim non-selectable section headers, with live readiness tags/notes.
  - **Charger**: `Scan protocols` first (the charger test; Back and Long Back from it return to Tools), `Trigger` (`Menu::Trigger`, rail `TRIGGER`; PD offers and FC modes in one list since 2026-12-05, `Menu::PdTrigger` kept as an alias), opt-in `PD Limit` (`K2_PDLIMIT=1`, off by default since 2026-12-13), `PD Spec`, and opt-in `PD Stress`.
  - **Other**: the libraries first and side by side, a few presses from the top: `Charger library`, `Cable library` (`Menu::Emarker`), `Sink library`; then `Battery` (`Menu::Battery`), `Bench supply`, `Fuse`, `Charge limit`, `Spoof` and opt-in `Loop probe`.
- Cable library (`EmarkerPage`, flow `EmMenu` in `ui_emmenu.hpp`, rail `CBL LIB`): the list, then a cable's page (2026-12-31): seven facts and under them the rows `Compat` and `Delete cable`, nothing scrolls. +/- move between the two rows, long OK shares. Delete arms in its row (amber `DELETE?`, OK reads `Confirm`, any other key only disarms); the second OK deletes, shows the list and the toast `Cable deleted`. `Compat` is left out where no menu level is free. The remote opens the list as `page cables`; `page emarker` keeps opening Link's Cable tab.
- `Compat` (`Menu::Compat`, `CompatPage` in `ui_compat.hpp`) opens from a charger card, a saved cable and a sink twin, all by a drill-in row. One page since 2026-12-31, one Back leaves it:
  - The kit verdict band (word + watts the sink gets), a 2-row KvTable (`Pick` without watts; `Limit`, coloured only when the cable or the charger holds the sink back), then one RowList from y74: the Source, Cable and Sink rows (icon, name, watts; a saved cable's rating as its note), a 2 px rule and the offers with verdict markers.
  - OK on an item row opens its picker; Back in the picker changes nothing. OK does nothing on an offer.
  - The cursor starts on the picked offer. After a pick that completes the set it goes there too; after a swap it stays on the row, for the next try.
  - While an item is missing the band says what to do (`PICK A CHARGER`, `PICK A SINK`), `Pick` and `Limit` read `n/a`, and the cursor is on the row to fill (`Pick charger`, `Pick sink`).
  - A charger without a saved PD list: its row reads `No saved PD list` in caution ink with the charger's name as the note, the band `SCAN CHARGER FIRST`.
- A charger card ends in one stop past its last row (2026-12-31): the card's head, the `Compat` row (focused first) and the 64 px Delete cell under it, + goes to the cell. Without a free menu level (PD Spec > Last result) only the cell stands there.
- Offer stability (`pd::HeldOffers::capture_settled`): Link shows the list the charger offers now, of more power or less, once it has
  stood for 800 ms. A Hard Reset, a gap without caps, or a list replaced sooner (a multi-port rebalance, a short 15 W fallback) changes
  nothing on the page. The most the charger gave on this attach is only in the Charger header (`50W, up to 65W`, `pd::PowerCut`); while
  it gives less, `CABLE 3A`, `3A?` and the 5A / EPR ask do not show, except when the charger names the cable.
  - The EPR rows stand beside the SPR offers they were read with. While the charger offers others, the EPR row says `not asked`, and
    the badge, the offer count and the watts leave the EPR list out. It comes back with its SPR offers.
  - A lower list that follows a change of the K2's own cable identity (spoof or Ra, on or off: a charger test's attach behind a legacy
    unit) is no power cut: the EPR rows stay beside it.
- Battery (`Tools > Other > Battery`) is `BatteryPage`, Log is `DiagnosisPage::as_place`, K2 is `SettingsPage`. Battery, Log, K2 and the Meter
  faces have no actions, so they only scroll when entered.
- A tool page opened from a place or `7 TOOLS` pops back to that page. Back from a tool over Lines exits to the
  owner's ring page (`Menu::Trigger`, `Menu::PdTrigger` and `Menu::Battery` belong to `Pos::Tools`). While `ports_busy()`
  refuses menus (charger test, release guard, twin, PD stress, PD spec, loop probe) the ring overlay says why instead of opening one.
- ChargerTest: Back goes up to Tools; long Back stops the run and shows Tools in the ring.
- Long Back target: an optional 9th byte of `/prefs.cfg`, written only when non-zero (older firmware reads a 9-byte
  file as defaults). It keeps the nine-page numbering (`uiprefs::kNineOf`), so older firmware reads the same page; a stored
  Lines or Ripple lands on Numbers / Graph. The K2 row `Long Back` picks one of the seven ring stops in the value editor; Home is the default. The
  remote list is 0..6; `k2_remote settings set long_back Lines|Ripple` are aliases.
- Charger test settings row `Huawei/Samsung` (toggle, 7.10a): OFF by default. It hides the FCP, SCP and AFC
  units from the charger test (presets, Custom list, plan, Results). It is stored as bit 7 of the `/prefs.cfg` orientation byte (set =
  shown, so old files read hidden) and as remote view flag bit 15 (set = shown).
- Long PLUS is unused. The OK + Back 3 s reboot chord and the Back-Hold cancel are unchanged.
- Browsing shows no focus (user, 2026-11-25). A ring page that is not entered draws no focused row (no `kFocusT` fill, no
  3 px bar, every row 26 px, no note) and no ActionCell outline. The kit owns this (`kit::set_browse`, set with the ring state):
  `RowList` paints as if nothing were selected and keeps the selection and window. Entering lights the remembered row again.
  Entering or leaving repaints the focused row and the rows below it (they move by the 14 px the open row gives back), never
  the rows above.
- Ring vs entered is visible. The masthead (slot 0 of the opposite rail) shows the page's own rail name (`LINK`, `TOOLS`)
  in the ring view and the place's name (`LINK`, `CHARGER`, `CABLE`, `SINK`, `TOOLS`) when entered. Session flag `RingView` (bit 6)
  is reported by GET_STATE (`ring_view`).
- Remote page names: `page N` is 0..6 for Home, Detail, ChargerTest, Lines, Settings, Graphs, Ripple; a showing submenu is 7 + its
  `Menu` index (`Menu::Tools` = index 20 -> page 27, `"tools/tools"`). Menu page names keep the `tools/` prefix.

### 0.3 Place page (Charger, Cable, Sink)

| part | geometry |
|---|---|
| Identity | y0..47, a two-row section (5.17, `kit::paint_ident`): the place name (`CHARGER`, `CABLE`, `SINK`) and its chips in the heading, the headline row in unit colours (`60W`, `3A 20V`, `20V 3A`), the line row dim (`2 offers, ID not asked`), then the section rule |
| Action rows | a RowList from y48 (`kit::kPlaceListY`), one to three rows of 26 px, the focused one 14 px taller while it has a note; a blocked action is dim with its tail word, the note says why |
| Fact rows | under a hairline at `ConnectionPage::facts_y()` (y88, y114 or y140): 7, 6 or 4 rows of 21 px with one, two or three actions; whole-row scroll, thumb lane |
| Keys | the page opens on the first action. Up/Dn move over the actions; Dn past the last one, while facts are hidden, gives the facts the whole page (9 rows from y48, `facts_mode()`) and then scrolls them. OK, or Up at the top, returns to the actions. Back goes to the overview. One exception: after a reboot the K2 made itself for Reset & re-read or the 5A/EPR ask (toast `Rescanned (rebooted)`) the page opens on the facts, so an OK pressed over the dark screen does not reboot it again |
| Order | Charger: `Limit` when a limit is known, the offers with the one in use marked, `Used`, the identity rows, one row per question with its answer, `Read` last. Cable: the e-marker rows. Sink: `ID`, `Request`, `State`, `Pwr`, then the rest |
| Changing lists | the cursor stays on its action (`place_sel` keeps the action, not the row number), and the facts keep their scroll position, when the offers or the actions change |

**The charger's answers** (2026-12-30). Nothing below shows without its answer, and a byte that means "not reported" shows nothing.
- Headline: `45W, up to 65W` while the power now is below the maximum. `DPS` dim at the right end of this row: the heading
  has no room for a fourth chip beside `PD3.2 PPS 20V 3.25A`.
- First row `Limit` in caution: the watts and the reason (`hot`, `shared`, `low input`), or `cable 3A`; no row without a reason.
- The rows under the identity add `Power`, `Min`, `Temp`, `Battery`, `Country` and the UFCS rows (`UFCS`, `UF temp`, `UF ID`, `UF ver`, `UF cbl`, `UF err`).
- One row per question: the answer itself, `no answer`, `not supported`, `refused`, or `not asked` when the K2 never sent it. `Read` counts the answers.
- Toast (caution) when the power falls: `Charger cut to 45W: hot`, or `Charger cuts power` when the watts are not told.

The empty state is the identity in dim (`No charger`, its line) over the action rows. No Details page: the fact table is
on the place page.

### 0.4 Log place and K2 place

- **Log** (dense, 2026-12-04): the PD diagnosis list under a 33 px stamp (`DiagnosisPage::kStampH`). The stamp has the verdict's fill
  (fail red, warn orange, a healthy link green, else `kSurface`), a 12 px verdict cell at x5, and the word (`screen::word`,
  at most 16 chars) in font 16 from x22.
  - A finding is never repeated. When the word is the top finding's label (`screen::names_top_finding`) the list starts at the
    second finding, and that finding's evidence (`screen::evidence`: "count, note") is the stamp's sub-line (font 12, y+19).
    With no finding to name, the word is centred and the list holds every row.
  - After the findings come the facts (`DiagnosisPage::Fact`): the contract, and the session with its resets. The place shows no verdict toast,
    because the stamp says it.
  - The list is the dense RowList (5.4a): a Verdict marker on every row (lanes and waiting rows the dim empty
    mark), the label (info findings dim), the count in its column one space after the longest label, the time as the tail.
  - OK opens nothing (the Black Box row went with its page, 2026-12-12).
- Status words that start a phrase use sentence case (`None on either port`, `Not read`, `No session, 3 captures`);
  units and values keep their case (`mV`, `5.27V`).
- **K2**: the identity section (0.3): `K2` and the hash chip (amber on a dirty build) in the heading, the version with
  `serial 4ED13138` dim at the right of its row (`kit::Ident::side`: this K2's USB serial), then
  `up 1h05m  USB HID+WebUSB` (this boot's mode, `usbcfg::describe`); the settings list from y48.
  The identity section shows while the focus is on the rows down to Long Back; below that it scrolls away and the list takes the whole body (8 rows). The Display, Home boxes,
  USB, QR codes, Memory and System sections (7.10) follow.
- A RowList that starts below an identity section or a stamp ends above y220. The page fills that gap once
  (`kit::fill_list_gap`, or `RowList::fill_gap` for any pitch).

### 0.4a Battery tool

`BatteryPage` (`src/ui/ui_battery.cpp`, opened from `Tools > Other > Battery`) shows the battery efficiency recorder (`docs/features/BATTERY_RECORDER.md`). Its texts and rows are pure in `k2/ui/battery_view.hpp` (`tests/test_ui_battery.cpp`).

| part | geometry and copy |
|---|---|
| Identity | the place identity section (`kit::Ident`, `kit::paint_ident`, 0.3), heading `BATTERY`: `No run` dim with `Charge, discharge or round trip`; `Charging` / `Discharging` with a `1 of 2` / `2 of 2` chip on a round trip and `Same port, 1h05m12s, 5.431Wh in`; `Charged` + `1 of 2` and the swap instruction between the phases; done: the efficiency (`80.0%`, Ok chip `Round trip`) or the Wh (`Charged` / `Discharged` chip, outline `Cut short` after a power loss) and `Run 7, 2h01m, Same port` |
| List | kit RowList from y48 (`kit::kPlaceListY`): the facts first (In / Out in `kEnergy` with the mAh in the note, Time with the gaps or the split in the note, Efficiency with "so far" while the discharge runs), then the actions. Idle or done: Start charge, Start discharge, Start round trip, Wiring (`Same port` / `Moved`), End below (`50mA`), End after (`60s`, `2m`..), Saved runs (chevron), Share as QR when done. A run in progress: End charge / End discharge, Finish run (a round trip's charge), Start discharge (between), End below, End after |
| Saved runs | identity `Saved runs` / `Newest first, OK opens one`; rows `#7 Round trip` with the efficiency, the Wh or `cut` as tail and `6.115Wh in, 5.001Wh out, 19m` as note; OK opens the run (its identity, facts and Share as QR); BACK returns to the list, then to the main view |
| Keys | Up/Dn move; OK runs the row (strip verb Start, Stop, Toggle, Cycle, Open, Share; View in Saved runs); End and Finish arm first (row text `kCaution`, strip `Confirm`, Caution footer `OK again ends the charge`) and run on a second OK within 5 s; moving off disarms |
| Footer | Info `Nothing measuring` / `Ends under 50mA for 60s` / `Discharge starts by itself`; Ok `Round trip 80.0% efficient` / `Run 7 saved`; Caution `Run not saved to flash`, `Phase cut by a power loss`; Error `No power monitor`; a refusal (`Last run not saved yet`) for 2.5 s |
| Running dot | while a run measures or waits: a 5 x 5 `kFocus` square at content (219, 0) on every page but a QR code (`Ui::draw_release_notice`); the page repaints whole once when the run stops |
| Bench row | `No run`, `Charging 1h05m, 12.34Wh`, `Charged 12.34Wh, waiting`, `Round trip 80.0%`, `Discharged 9.87Wh`, `Cut short, 12.34Wh`; battery icon |

### 0.4b Bench supply, Fuse, Charge limit

`GuardPage` (`src/ui/ui_guard.cpp`, three rows in Tools after Battery, mastheads `SUPPLY`, `FUSE`, `CHG LIM`) over `k2::guard`. One page class, tested in `tests/test_ui_guard.cpp`.

| part | rule |
|---|---|
| Live values | volts and amps in font 48, the state word beside them (`CV`, `CC`, `ARMED`, the trip), then one status line: what runs, what ended it, or what the cut could not do |
| List | the action first, then its settings. OK opens a value, a second OK takes the fine step, a third closes it. Values are locked while the fuse or limit is armed |
| Confirm | above 5 V, a link reset for an inline device and a retry take a second OK; Back or a move cancels |
| Back | `Stop` while the supply is on; long Back leaves with the output on |
| A cut by itself | a toast on any page: `Fuse tripped. Output off`, `Charge limit. Still 5V`; behind a sink `Current stopped` after a reset, `Unplug it` only while current flows, else `Charge limit reached` |
| Behind a sink | the reset is a PD Hard Reset where a contract is known or the CC line reads Rp with no fast-charge session, else a D+/D- clamp, which also follows a Hard Reset that left VBUS up. `Disarm`, `End` (and `fuse off`, `charge-limit off`) end the resets still to come |
| Over temp | a dim `n/a` row: the connector NTC is not calibrated |

### 0.5 Changed parts

| part | Fieldbook |
|---|---|
| Running verdict cell | 2 px `kAccent` outline along the cell's edge, no dot (5.9) |
| Reboot HoldCard | square orange (`kCaution`) card x10..213, y70..153, 2 px `kInk` frame, `Reboot in N` font 24 and `release to cancel` font 12 in `kSpotInk`, a 10 px `kSpotInk` bar filling along the bottom |
| Chips | `kit::draw_chip` (solid) and `kit::draw_chip_frame` (1 px outline), width `kit::chip_w` = 6 px a char + 8 |

### 0.6 Not done yet

- QR page tiers (concept 6.1: framed up to a 180 px box, cleared up to 224, bare above). Every code is still the
  full-panel bare page.
- Empty-state words are still upper case in the tabbed Who's attached page (`include/k2/ui/text/connection.hpp`); the place
  pages show the same words.

## 1 Principles

1. **One language.** A page states what it shows. The kit draws it. Every page uses the kit's parts as they are.
2. **Edge to edge.** Full-width rows, 1 px hairlines, 2 px rules between sections. The only rounded shape is a tail pill (the reboot HoldCard is square since Fieldbook, 0.5).
3. **One line, and it fits.** Text stays whole on one line. A row that needs more opens a second line.
4. **Colour is an exception.** Unit colours name quantities. Amber and red mean an abnormal state. Green means a
   good state. Every state also has a shape or a word.
5. **One thing per key.** OK does the one verb on the strip. PLUS and MINUS move or change. BACK retreats, and it
   stops a live run first.
6. **The footer states one fact.** It never names a key.
7. **A number has a fixed place.** An absent value is a short dim lower-case word in the same box: `n/a` (no answer or not read), `none` (nothing there), `off`, `open`, `no PD`. Never `--`, `Unknown`, `?` or `None`. A survey reason reads `not asked`, `no answer` (only a question that was sent), `no SVIDs` (Discover Modes had none to name). A head word (the title of a band or slice, not a row value) keeps Title case: `None`, `No cable`, `Not read`, `No charger`, `No PD`, `No sink`, `No source info`.
   The device on the other port is the **Sink** everywhere (place, tool, tab, slice tag), and `No sink` when nothing is attached. Never `Device` or `NO DEVICE` (user, 2026-11-29).
8. **Paint only what changed.** There is no framebuffer. Every part has a signature and repaints on a change only.
   `tests/test_ui_redraw.cpp` replays each page over time and holds it to a budget of bytes sent, wasted and flashed per
   second, in four rotations (`K2_REDRAW_TABLE=1` prints the numbers, `tools/overdraw_where.py` names the caller).

## 2 Grid

### 2.1 Canvas

| item | value | source |
|---|---|---|
| Panel | 240 x 240 | `kScreenW`, `kScreenH` |
| Standard content | 208 x 240 portrait / 240 x 208 landscape | `ContentViewport`, `kTwinContentW`, `kTwinContentH` |
| Home content | 224 x 240 portrait / 240 x 224 landscape | single-strip Home |
| Button strip | 16 px thick, on the button edge | `kPanelThickness` |
| Opposite rail | 16 px on the opposing edge | `OppRail` |
| Strip slots | 70, 58, 58, 54 px (mirrored on Left/Bottom) | `kSlotLens` |
| Portrait (rotation 0, 2) | content drawn 1:1 between rails | |
| Landscape (rotation 1, 3) | content mapped between top/bottom rails | glyphs and markers keep their native size |

Design standard pages in 208 x 240. Home keeps 224 x 240. Check all four rotations. A 1 px line can vanish in landscape, so the kit draws markers at native size (`draw_marker`).

### 2.2 Vertical bands

| y | height | band | owner |
|---|---|---|---|
| 0..1 | 2 | content margin | `kBodyY` = 2 |
| 2..239 | 238 | full-height page body | `kFooterY` = 240 |
| floating near bottom | 16 | transient action/error toast, 4 px from the edge | `draw_toast` |
| floating at the top, 4..21 | 18 | the same over a page's fixed head (Results, Steps, a card), and over Review's first row while its last one has the cursor; it covers a font 16 row's words whole | `draw_toast_at` |

There is no permanent horizontal TopBar or Footer. Page names, step dots and live telemetry live on `OppRail`.

A floating pill (a toast, a notice, a page's status pill) owns its panel rectangle while it is up
(`k2/drivers/pill_hold.hpp`, in front of the black map): what the page draws under it stays off the panel. When the pill
goes, the page is painted once more with only that rectangle open (`Ui::restore_pills`): wiped and drawn in one pass,
nothing outside it: fills, text and icons skip the other rows (`ContentViewport::band`, `lcd::clip_to_band`). No page erases a pill; a page that owns one reports its going with `pill_hold.drop`. The FC release
line is a safety line: no toast or notice is drawn over it. A grid under a status that stays ends above it
(`ResultGrid::set_bottom(kPillTop)`), so the focused row is never covered; a `RowList` ends above it by its geometry.
The charger test's Review reaches the foot with its last row, so its status pill floats at the bottom and changes to the top while
"Last result" has the cursor: it never lies over the focused row.

**Standing warnings** (`Ui::draw_release_notice`, one bottom line, the first that holds): the FC release (safety, red once
unsafe), the HID-cable loop 5 V lock (amber), a PD Stress or PD Spec run's line (`kBar`), then the K2's own warning (amber), one at
a time: **`Over 10A: 10.5A`**, then **`K2 is hot, 76C`** (2026-12-28; `k2/core/mcu_heat.hpp`), then **`Over 6A: 7.1A`** (2026-12-31;
`k2/core/current_warn.hpp`: the live current, at most one change a second, never a figure below the limit). It is the K2's own
condition, so where a page has a warning row it uses that instead of the line: Home's diagnosis row (solid amber) and the Graphs diagnosis word. It never covers a red alert: a red
row or word stays, and every other pill (`Pill::Status` and up) goes over the line (`Pill::Warning`), which comes back after.
No line over the charger test, PD Spec, PD Stress, an open charger card, a twin's Details, a QR code, or a PD diagnosis that
shows a Fail. On other list pages the line covers the bottom of the list while the warning holds. It is drawn when its figure
changes, not every tick.

The rail stays physically anchored to the K2 bezel in every rotation: title (54 px) at the female-port end, then three telemetry
cells (62 px each) toward the male-plug end, and the PC-link icon at the male-plug corner of the last cell (`kOppSlotLen`,
`opp_slot_rect`, `rail_text_dir`). Flipping 180 degrees keeps the title and icon at the same physical ends, while horizontal
cells still read left-to-right.

A masthead is the page's own name, or the row or page you came from, in upper case. It is shortened only when it does not fit:
at most 8 characters, 5 with three step dots (`rail::Title`, `include/k2/ui/rail_title.hpp`: consteval, a compile-time
width check, unique names). The charger test Results say `RESULTS`, the Charger library says `CHG LIB` (beside `SINK LIB`), the
cable read says `CABLE`. Shortened names: `FAST CHG`, `PD REQ`, `BLK BOX`, `STRESS` (PD Stress), `PROBE` (Loop probe), `SYSTEM`
(System state), `HOME BOX`, `AUTOROT`.

Icons (`Icon`, 12x12) draw at native pixel scale; a landscape viewport stretches fills around them, never the bitmap. Pills
(chips, unit badges, the toast: `draw_pill_box`), verdict marks and leader dots also draw at native size from their mapped
origin, and the toast is centred.

### 2.3 Columns

| x | use | source |
|---|---|---|
| 0..2 | focus bar, 3 px `kFocus` | `draw_row_cb` |
| 4 | title, footer text, InfoBlock tag | `kFooterTextX`, `kInfoTagX` |
| 6 | key of a KvTable, body text, hero overline, bars | `KvLayout::label_x` |
| 8..19 | row marker, 12 x 12; row text and note of a list with no marker | `kMarkX`, `kMarkSize`, `text_x(false)` |
| 28 | row text and row note of a list where any row has a marker | `kTextX`, `text_x(true)` |
| 52 | InfoBlock value | `kInfoValueX` |
| 60 | ResultGrid rule; labels end at x55 | `kResultLabelW` |
| 72 | KvTable value, short keys | `kKvValueX` |
| 92 | KvTable value, long keys | Step detail `kDet` |
| 104 | dim second column of a row | `kCol2X` |
| 112 | centre rule of a two-column row | Waiting |
| 198 | right edge of a row tail, count or chevron | `kTailX` |
| 202 | right edge of right-aligned body text and note box | `kNoteMaxPx` = 174 from x28, `note_max_px` = 194 from x8 |
| 205..207 | scroll lane, 3 px | `ListView::kBarW` |

Gaps: 8 px between a row text and its tail (`kTailGap`; 6 px before a dim tail, so a 5-char second-column value fits beside a margin tail). 4 px before the second column.

### 2.4 Row heights

| row | height | text top | rule |
|---|---|---|---|
| List row, KvTable row | 26 | y+6 (font 16) | 1 px `kRule` on the top line of the row |
| Open list row | 40 | y+6, note at y+24 (font 12) | same |
| InfoBlock row | 20 | y+2 (font 16) | none |
| ResultGrid row, volts only | 26 | centred in 25 px | last line `kBg` |
| ResultGrid row with currents | 40 | 24 px cell, bracket text at y+25 | last line `kBg` |
| Section rule | 2 | | `kRule`, counted in the row that follows |
| AlertBand, verdict band | 36 | word at y+6 (font 24) | starts at y22 |
| ActionCell | 64 | centred | y156..219 |

`row_text_y(pitch, font_h)` = 1 + (pitch - font_h) / 2 gives the text top inside any row.

### 2.5 TopBar geometry

| part | place | style |
|---|---|---|
| Band | y0..19, full width | `kBar` |
| Icon (menu pages only) | x4, y4, 12 x 12 | `kDim` |
| Title | x4 (x20 behind an icon), y4 | font 12, `kText` |
| Wizard step | `n/3 ` in front of the title | same run of text |
| Role badge (`PAS`, `SNK`, `Rd pin CC2`) | right-aligned to x132, y4 | font 12, `kDim`, behind a 1 px `kFaint` rule 5 px to its left |
| Flow chevron | x140..149 | `kFlow`, only while current flows |
| Volts | x152, 5 characters | font 12, `kVolt` |
| Multiplication sign | x184 | font 12, `kDim` |
| Amps | x190, 5 characters, ends at x219 | font 12, `kAmp` |
| `LAST` pill (stale) | right-aligned to x222, y2, 14 px tall | `kStale` fill, black text, replaces the readout |
| Bottom edge | y20 | 1 px `kRule`, or the progress rule |
| Progress rule | y20..21, three segments of 74 px, 1 px gaps (x0..73, x75..148, x150..223) | done and current `kFocus`, to do `kRule` |

Title width: 101 px (16 characters) with a `PAS` or `SNK` badge and no icon, 85 px (14 characters) behind an
icon. A value too wide for its 5-character slot reads `OVR`.

Home has no TopBar and no Footer.

### 2.6 Footer geometry

| part | place | style |
|---|---|---|
| Band | y222..239, full width | fill by tone, section 4.3 |
| Text | x4, y223 | font 16, at most 27 characters (x4..219), `kFooterCells` |

The band is composed in one row buffer and sent once. It repaints only when the tone or the text changes
(`draw_footer_cached`): 224 x 18 = 4032 px.

### 2.7 Strip geometry

| part | value |
|---|---|
| Thickness | 16 px, fill `kPanelBg` |
| Slots | 66, 54, 54, 66 px. Rotation 0, top to bottom: BACK, MINUS, OK, PLUS |
| Divider | 2 px `kPanelLine` on the leading edge of slots 2..4 |
| Label | font 12, centred between a 4 px pad at both ends |
| Room | 9 characters in a 66 px slot, 7 in a 54 px slot |
| Pressed | the slot turns `kPanelHi` for at least 120 ms (`kPressFlashMs`); a long press stays lit until release. A held OK whose long press is `Share` reads `Share` meanwhile (`held_label`, kit-wide). A blank slot (the key does nothing) stays as it is |
| Long press | `short/long` when both fit, else the short word. A long-only action ends in `*` |

## 3 Type

All fonts are Atkinson Hyperlegible Mono, 4 bpp, monospaced.

| size | name in code | advance | line height | glyphs | use |
|---|---|---|---|---|---|
| 12 | `kLabelFont` (`font_12`) | 6 | 12 | ASCII + arrows | TopBar, strip, row note, overline, grid labels and brackets, hints. Never a primary value |
| 16 | `kSmall` (`font_16`) | 8 | 16 | ASCII + arrows | rows, keys and values, footer, body lines, cell labels in cells 22 px and taller |
| 24 | `kMid` (`font_24`) | 12 | 24 | ASCII but the three braces and bar, no arrows or symbols (a missing glyph fails the host UI tests) | alert word, verdict word, action verb, hero unit, close-up primary values |
| 48 | `kBig` (`font_48`) | 24 | 30 | `0-9 . - space` | walk-by value: VBUS while waiting and running, Home ledger |
| 64 | `kHero` (`font_64`) | 32 | 39 | digits | Home hero only |

Rules:
- At most three sizes on a screen, plus one hero.
- A unit sits on its value's baseline (`top_for_baseline`), 3 px behind a hero.
- Stacked numbers align on the decimal point.
- Viewing levels: Home, Waiting and Running are walk-by, values at least 48 px. Every other page is close-up:
  primary value at least 24 px, body 16 px.
- A new size goes through `tools/gen_font.py`, digits only where possible.

## 4 Colour

### 4.1 Tokens (`include/k2/ui/ui_style.hpp`)

| token | RGB565 | tint | use |
|---|---|---|---|
| `kBg` | 0x0000 | | ground |
| `kBar` | 0x08A9 | | TopBar, Info footer |
| `kRule` | 0x2945 | | hairlines, section rules, bar and gauge tracks |
| `kSurface` | 0x18E3 | | band behind a verdict with no fill (Step detail), `NO VBUS` pill |
| `kSurface2` | 0x2124 | | HoldCard overlay |
| `kText` | 0xFFFF | | values, row text |
| `kDim` | 0x8410 | `kDimT` 0x2104 | keys, notes, tails, placeholders in a list |
| `kFaint` | 0x630C (3.4:1 on black since 2026-12-22, was 2.1:1) | `kFaintT` 0x1082 | "no data", pending cells, zero hero |
| `kVolt` | 0xFFE0 yellow | `kVoltT` 0x2120 | volts |
| `kAmp` | 0x07FF cyan | `kAmpT` 0x0124 | amps |
| `kWatt` | 0xFB2C coral | `kWattT` 0x3083 | watts. Never a warning colour |
| `kEnergy` | 0x07E0 green | `kEnergyT` 0x0120 | Wh |
| `kCharge` | 0x5D1F blue | `kChargeT` 0x0866 | Ah |
| `kOhm` | 0xB5B6 silver | | ohms |
| `kDPlus` / `kDMinus` | 0xFB20 / 0x2D7F | 0x3080 / 0x0108 | D+ and D- tags |
| `kFlow` | 0x07E0 | | flow chevron, one colour for both directions |
| `kOk` | 0x07E0 green | `kOkT` 0x0120 | pass, good state |
| `kCaution` | 0xFC00 amber | `kCautionT` 0x2900 | abnormal, look |
| `kError` | 0xF800 red | `kErrorT` 0x3000 | failure, blocked |
| `kStale` | 0xC618 | `kStaleT` 0x2104 | frozen values, LAST pill |
| `kFocus` | 0x07FF cyan | `kFocusT` 0x0146 | focus bar and fill, picked marker, progress, running dot |
| `kPanelBg` / `kPanelHi` / `kPanelLine` | 0x2104 / 0x07FF / 0x8410 | | strip ground, pressed slot, divider |

### 4.2 Rules

| rule | detail |
|---|---|
| Unit colours are information | A value takes its unit's colour where the unit matters: `5.00V` in `kVolt` in a Steps tail, Step detail and the hero |
| Exception colour | Amber and red appear only for an abnormal state. A normal value is never amber or red |
| Green is a state | Pass, ok, active. Never a label or a tag |
| Redundant coding | A verdict is a fill plus a word or a shape. An alert is a fill, a triangle and a word. A picked marker is solid, an unpicked one hollow |
| Text levels | `kText` value, `kDim` key or note, `kFaint` no data |
| Focus | `kFocusT` fill on the row and a 3 px `kFocus` bar at x0..2 |
| A never-offered mode | no fill, `kDim` ink. It is never red |
| Stale | grey everywhere plus the `LAST` pill |
| Offer-kind badges (accepted deviation, user 2026-12-01; every screen since 2026-12-03) | A kind badge is filled in a fixed colour per kind, a normal state: `PD` #d9c800, `PPS` #19c7d6, `AVS` #b47cff, `EPR` #ff6f8f (`kit::kKindFill`); on the Link sections the cable's `5A` amber, `EPR` #ff6f8f, `3A` / `USB` / `PAS` / `R` grey, `ACT` #b47cff. Black text on the fill; a stale, unused or never-offered badge is grey. Rule and placements: 5.18 |

### 4.3 Footer tones (`footer_style`)

| tone | fill | text | use | seen in |
|---|---|---|---|---|
| Info | `kBar` | `kText` | a neutral fact, a count, progress | `b_ct_algorithms.png`, `b_ct_running.png` |
| Ok | `kOkT` | `kOk` | a good or active state | `mock_loop_done.png` |
| Caution | `kCautionT` | `kCaution` | the user should look; an armed confirm | `b_ct_confirm.png`, `b_ct_steps.png` |
| Error | `kErrorT` | `kError` | a failure or a blocked action | `mock_tools.png` |

Info covers an instruction, an empty list and a state in progress.

## 5 Components

One implementation each, in `k2::kit`. Painters are stateless. Caches are small value types.

### 5.1 TopBar: `kit::draw_top_bar`

| | |
|---|---|
| Purpose | Names the page and the wizard step. Carries the live V x A on every page except Home |
| Geometry | section 2.5 |
| States | plain (hairline); wizard step 1..3 (progress rule); stale (`LAST` pill) |
| Repaints | the left band when the title or step changes; the readout area x140..223 on its own signature |
| Seen in | `b_ct_running.png` (plain) |

The charger test's masthead is `SCAN` on every stage, with no step dots: its setup is Review and the lists Review opens (2026-12-31).

### 5.2 Footer: `draw_footer_cached`

| | |
|---|---|
| Purpose | One fact about the screen: what is picked, how far the run is, what failed |
| Geometry | section 2.6 |
| States | Info, Ok, Caution, Error |
| Repaints | the whole band, only when tone or text changes |
| Seen in | every charger-test render |

A short message may take the footer for 2.5 s and then give it back (a refusal, a result).

### 5.3 Strip: `PanelLabels`

| | |
|---|---|
| Purpose | Says what each of the four keys does now |
| Geometry | section 2.7 |
| States | idle, pressed, dim (shown but unavailable), blank (the key does nothing) |
| Repaints | a slot when its text changes; the pressed slot on press and release |
| Seen in | `b_ct_algorithms.png` (`Back`, `Up/Prev`, `Pick`, `Dn/Next`), `b_ct_review.png` (`Start`), `b_ct_confirm.png` (`Confirm`) |

Vocabulary: section 6.2.

### 5.4 RowList: `kit::RowList` (one instance, `ctx_.rows`)

| | |
|---|---|
| Purpose | Every list: choices, settings, steps, actions |
| Row | 26 px. Rule on the top line. Ground from y+1 |
| Marker | 12 x 12 at x8, y+7 |
| Text | font 16 at y+6: x28 when any row of the list has a marker, else x8 (per list, so the column never zig-zags; `RowList::draw` reads it from the RowSpecs, hand-placed text uses `kit::text_x(marked)`) |
| Second column | font 16, `kDim`, at x104 |
| Tail | font 16, right-aligned to x214: a value, a count, a 6 x 9 drill chevron, or a 14 px pill in font 12 |
| Note | font 12, `kDim`, at the text x, y+24, ending at x202: 174 px (29 characters) from x28, 194 px from x8. Static notes must fit 174. Only on the focused row |
| Open row | 40 px, only when the focused row has a note |
| Scroll thumb | 3 px at x221..223, `kDim` thumb on a 0x2104 track, only when the list overflows; eases 160 ms |
| Window | (222 - y - 14) / 26 rows; 7 at y24 |

Markers (`kit::Marker`):

| marker | off | on | other |
|---|---|---|---|
| `Radio` (pick one) | hollow 1 px frame, `kDim` | solid 12 x 12, `kFocus` | no circles on this panel |
| `Box3` (group) | frame | frame + 6 x 6 block | part: frame + 6 x 2 bar |
| `Check` | frame | frame + check | |
| `Verdict` | | a label-less VerdictCell, section 5.9 | |
| `Icon` | 12 x 12 icon, `kDim` | `kFocus` on the focused row | a tone colour when the page sets one |
| `None` | | | x28 if another row of the list has a marker, x8 if none has |

Every marker state rewrites its whole 12 x 12 box.

### 5.4a Dense rows: `RowList::init_dense` (user 2026-12-04: the Log and the Black Box; the Black Box page went 2026-12-12)

The same RowList, selection and note, drawn by the same painter from a second geometry (`kRowGeo` in `kit_hot.cpp`).
Level-2 close-up pages use it, and only when a page names it on purpose.

| | |
|---|---|
| Row | `kit::kDenseRowH` 16 px (a log of one-line rows may pass a tighter pitch: the timeline 14 px); up to `ListView::kMaxRows` 14 on screen |
| Marker | `kDenseMark` 10 x 10 at `kDenseMarkX` x6, y+4. Verdict, Radio, Box3, Check; no Icon markers |
| Text | font 12 at `kDenseTextX` x20 (x6 when no row has a marker), 1 px higher in the landscape rows whose last glyph line would lie on the next row |
| Second column | font 12 in the list's own column (`init_dense` `col2_x`), `kDim`; on a row without a marker `marker_color` inks it |
| Tail | font 12, right-aligned to `kDenseTailX` x202, or the chevron |
| Heading | `section_before`: dim text at x6, dim tail, 1 px `kRule` under the row, no marker |
| Note | font 12, `kDim`, at the text x, y+17 (`kDenseNoteH` 15 px open row): the landscape map squeezes rows to 87 %, the text and the note must not touch |
| Budget | `kDenseTextPx` 182 px (30 cells) from the text to the tail edge |

A pick list can be derived from live data: the Tools PD limit picker (7.4) builds its rows from the charger's offers
(`pd::lim_picks`, a pure function over the PDO list), one `Radio` row per level with the PDO in the second column. The
rows live in a page-owned table; `row_fn` is stateless, so a changed list repaints through the row signature.

States of a row:

| state | look |
|---|---|
| idle | `kBg` ground |
| focus | `kFocusT` ground from x3, `kFocus` bar x0..2, opens to 40 px when it has a note |
| picked | marker solid; independent of focus |
| caution choice | text in `kCaution` (`Start anyway`) |
| data | the text is external (a saved name): fitted with `fit_data`, counted, not failed |
| yielding tail | a hint tail is dropped when the name would not fit beside it; the name then runs to the scroll lane (24 characters) |

Repaints: a row that stays in its place keeps its ground; only the mark, tail, second column, text or note that differs is
wiped and drawn (`RowMemo`), a ticking value only its changed digits. A focus move
repaints two rows. A change of the open height re-lays the rows below it.

The Tests list: the four presets and `Custom...`. The level is set on the charger test settings page (7.10a), which Review's Depth
row opens over the charger test, so BACK returns to that row.

The Tests list's preset tails count what the run would make at the level set (`ct::planned_tests`: runnable tests plus spec checks).
That count is the real plan with caps, or `ct::nominal_caps()` without caps. It is cached by input key. The Charger and Cable tabs keep their last read over sleep
and detach (same charger, same cable). When empty, they say `No offers read` (no second line; the test caption went 2026-12-19) and `Not read` / `Use Read e-marker`.

Seen in: `b_ct_algorithms.png` (radio, count tail, note, chevron), `b_ct_cable.png` (second column),
`b_ct_steps.png` (verdict marker, volt tail, thumb), `ra_guard_refuse.png` (choices, no marker).

### 5.5 KvTable: `kit::kv_static`, `kv_cells`, `kv_row`, `kv_row_open`

| | |
|---|---|
| Purpose | A review: fixed keys, one value each |
| Row | 26 px, rule on the top line, one more rule closing the table |
| Key | font 16, `kDim`, x6 |
| Value | font 16, left edge at a page-fixed column: x72 (18 characters) or x92 (16 characters) |
| Value colour | `kText`; the unit colour for a measured value; `kCaution` for the abnormal row; `kDim` or `kFaint` for `--` |
| Row that opens | `kv_row_open`: a row the cursor can stand on and OK opens. The value starts 8 px earlier (the charger test: x64), a dim tail (a count, a rating) ends before the drill-in chevron at `kTailX`. Focused, it wears a list row's look (`kFocusFill` ground, the 3 px `kFocusBar`, `kOnFocusDim` key and tail); the strip says `Open` |
| Repaints | one row (its pitch x the width) when its key, value, colour, tail or focus changes |
| Seen in | the charger test's Review (`mock_ct_review*`, `wizard_0_open*`), `b_ct_detail.png` (x76: Target, Measured, Window, Reason, Header or Mode, Scope; 16 cells of font 16, a Reason past them in font 12, 21 cells, `ct::reason_words` short forms, 2026-11-28) |

### 5.6 ActionCell: `kit::ActionCell`

| | |
|---|---|
| Purpose | The one thing OK does on a review page |
| Geometry | full width, y156, 64 px (y156..219). The charger test's Review (2026-12-15): y134, 48 px (y134..181) under the rule at y132, then its "Last result" row at y186. 48 is the floor for a hint: under the landscape squeeze (2 rows in 15) a 44 px ticket lets the hint's native-size glyphs run 1 px past it. A 1 px `kRule` closes the table above |
| Idle | `kFocusT` fill, 2 px `kFocus` outline, verb in font 24 `kText` centred. Optional hint under it: 11 px `kCaution` triangle + font 12 `kCaution` text |
| Idle, not focused | when the cursor stands on a settable KvTable row instead (`draw_idle(..., focused = false)`): `kBg` fill, 2 px `kRule` outline, verb and hint in `kInk2`, so the focus is never on two things at once |
| Armed | `kCaution` fill, black action word with a question mark (`START?`, `SEND?`, `DELETE?`, `PROVE?`; never a bare `CONFIRM`) in font 24, black font-12 line `closes in 5s`, 4 px black bar along the bottom that drains to the left over 5 s (`Ui::kConfirmWindowMs`) |
| Repaints | the whole cell on a state or text change; each second of the countdown sends its digit (under 72 px); the bar repaints only the columns it leaves |
| Seen in | `b_ct_review.png` (idle, hint `other port must be empty`), `b_ct_confirm.png` (armed) |

### 5.7 AlertBand: `kit::draw_alert_band`

| | |
|---|---|
| Purpose | Stops the flow for something the user must decide |
| Geometry | full width, y22, 36 px (`kAlertH`). 20 px black triangle at x8, y+8. Word in font 24, black, at x36, y+6 |
| Fill | `kCaution`, or `kError` for an error |
| Below | lines in font 16, `kText`, at x6, 20 px apart (y64, y84). Then a RowList of choices (y110) |
| Repaints | static |
| Seen in | `ra_guard_refuse.png` |

### 5.8 Verdict band (Step detail)

| | |
|---|---|
| Purpose | The verdict of the one item a detail page shows |
| Geometry | full width, y22..57 (36 px). 20 x 20 verdict glyph at x6, y30. Word in font 24 at x32, y28. Item name in font 16 right-aligned to x218, y32 |
| Fill | the verdict's fill; `kSurface` for a verdict with no fill |
| Words | `PASS`, `FAIL`, `CAPPED`, `SKIP`, `RUNNING`, `PENDING`; a Light run's listing reads `LISTED` (a level the source offers; the PD family's on the green Pass look, a UFCS or SCP level on the Skip look) or `NOT RUN` (a legacy level above 5 V, Skip look) (`result_layout::verdict_word`) |
| Seen in | `b_ct_detail.png` (FAIL), `ufcs_cuktech_detail.png` (PASS) |

It is drawn by the page today (`paint_detail`). It belongs in the kit beside AlertBand: same box, same word place.

### 5.9 VerdictCell: `kit::draw_verdict`, `verdict_style`

| verdict | fill | ink | shape with no label | extra with a label |
|---|---|---|---|---|
| Pending | none | `kFaint` | 2 x 2 dot | |
| Running | none | `kFaint` | hollow `kAccent` square (the glyph box, 2 px deep) | 2 px `kAccent` outline along the cell's edge, steady, no dot (Fieldbook, user 2026-11-12) |
| Pass | `kOkT` | `kOk` | check | |
| Fail | `kError` solid | black | cross | |
| Partial | `kCautionT` | `kCaution` | tilde | 2 px `kCaution` bar on the bottom edge |
| None, Stopped | none | `kDim` | 2 px dash | |
| Skip | none | `kDim` | 2 px dash | 1 px strike through the label |
| Noted | none | `kText` | upright 2 px `kDim` bar | 2 px `kDim` bar down the cell's left edge (`kNotedBarW`); never struck |

- **A Light run records without measuring.** What the PD family advertises (a Skip with reason `Advertised` in the PD group:
  a fixed PDO, a PPS or AVS APDO, an EPR level) draws with the **Pass look** (`kOkT` fill, `kOk` ink): "we have it", nothing was
  requested (`result_layout::advertised`, `vmap` in `ui_charger_test.cpp`). Light sends no PD Request at all (the 5 V PDO is a listed row too).
  Counts stay honest ("7 listed, 2 skip"). The roll-up counts them as pass for tone only (`Tally::adv`). The footer word is "advertised"
  and the Step detail band says `LISTED`.
  The card agrees: the PD group and a range with nothing measured read green and say "Advertised" (the sheet's Verdict word,
  the JSON/summary "✓ advertised", the page's `advertised` word). The card's head is green when PD is listed and nothing failed.
- **The charger test's Results have no Noted cell** (user 2026-12-23: "We shouldn't have blank black fields, if they were not
  run they should indicate as Skipped"). K2 Results, cards, the web grid, the share pages and the JSON summary read the same:
  - A protocol that answered (a legacy group at 5 V in a Light run, "detected") and a claimed OEM power level are green.
  - A level nobody ran or measured is a **Skip**: a legacy level a Light run never asks (`LightLevel`), a UFCS mode or SCP
    level known only from adapter data (`Advertised` outside the PD family), an OEM level not tested.
  - On Results such a level leaves its unit's line. The **Skipped lines** list it, one line per unit: label `Skipped`, the
    family word in dim, then the levels struck, with the watts an SCP level claims over them. A line out of width wraps and
    repeats `Skipped` and the family word. A family with no result at all is one word on the `Skipped` words row.
  - The head strip's skip count is in steps, as its pass and fail counts and the `34/34` beside it (`result_layout::skipped_count`),
    so it can be higher than the entries these lines list: VOOC is one word and three steps. A listed PD offer, `None` and
    `Class A` are not skips.
  - Running keeps every level on its unit's line in plan order with the Skip look; its strip counts the same.  - Steps keeps one row per level with the skip mark and the note "Listed" or "Not run"; the toast gives the claimed watts.
  - A `PortCuts` skip ("port cuts without load": a USB-A port that cut its own 5 V twice in one row) is a plain Skip: the row
    was not measured and nothing was advertised.
  - The kit's Noted verdict belongs to the other pages (Device twins, PD Spec, Limit, Compat, the Steps fact grids).
- **The QC3 line reads its maximum** (2026-12-28): one green word, `max 12.3V`, where the run's 20 V climb ended, on Results,
  cards with steps, the web and the share pages. A failed or missed level, or a run without that climb, keeps the level chips
  (`result_layout.cpp` `qc3_top_mv`, `ctgrid.js` `qc3Top`).

- Label font: 16 in a cell 22 px or taller, else 12. The label is centred.
- Glyph size: the cell's short side minus 4, at most 12.
- Sizes in use: 12 x 12 (row marker, Results counters), 14 x 14 (Waiting checklist), 20 x 20 (verdict band),
  grid cells.
- Repaints: one cell. The running outline moves alone: its rim (`kit::run_mark_px(w, h)`, 2t(w + h) - 4t^2 with
  t = `kRunFrame` = 2) to erase on the old cell, the new cell's rim to paint. The rim never touches a grid label
  (`kit::mark_hits_label`; a cell where it would repaints its row instead).
- Seen in: `flight_step15.png` (pass, fail, pending, running outline), `ufcs_cuktech_running.png` (partial, skip),
  `b_ct_results.png` (none, skip strike).

### 5.10 ResultGrid: `kit::ResultGrid`, `draw_result_row`

| | |
|---|---|
| Purpose | Every step of a run as one cell; shared by Running and Results |
| Label strip | x0..59. Font 12, `kDim`, right-aligned to x55, at most 52 px. 1 px `kRule` at x60 |
| Cells | x61..223, up to 5 per row, equal width, 1 px `kBg` gaps |
| Row, volts only | 26 px: a 25 px cell |
| Row with currents | 40 px: a 24 px cell, then one bracket per run of equal current: font 12 `kDim` text at y+25, a line at y+31 with 3 px end ticks |
| Order | Results and saved cards (K2 and web): PD first, then QC2, QC2B, QC3, QC3B, QC3+, UFCS, then FCP, SCP, AFC, Xiaomi, VOOC family, VIVO, the facts, the folded `No reply` / `Skipped` rows last (user 2026-12-10), the per-unit `Skipped` lines before the `Skipped` words row (user 2026-12-23). Running keeps the run order (its live row never jumps) |
| Section | a 2 px `kRule` above the first row of a family; no header text. The PD Spec tool's Results grid and the card's PD SPEC section use the same rows (7.4) |
| Range chip with a sweep (PPS, SPR AVS, EPR AVS) | ONE chip per APDO, no separate Sweep row. The chip's verdict is the worst of the APDO's range steps and its sweep (Fail > Partial / Caution / Capped > Pass). The chip is Skip or none only when every part is. A sweep part that is pending or running makes the chip Pending, so the running dot sits on it. The range chips of one kind word share lines of their own: every PPS APDO on one `PPS` line, SPR and EPR AVS on one `AVS` line. A line holds as many chips as fit, and the rest wrap onto another line of the same kind (user 2026-12-08). The kind badge is the line's label. Once a sweep part ran (not skipped), the label reads `PPS+S` / `AVS+S`: the badge, then `+S` (font 12, `kSweepGap` = 2 px after the badge, `kSweepMarkW` = 12 px) in the worst sweep tone of the line's chips (`result_layout::line_sweep`: `kOk` pass, `kCaution` a fold or deviation, `kError` a failed part, dim while pending). One rule covers PPS, AVS and SCP (`SCP+S`: the text label, then `+S` with no gap; user 2026-12-08). The web reads `PPS +Sweep` / `SCP +Sweep`. The cell carries no mark, and Running (no label strip) shows none. Opening the row (Steps) lists the range steps and the sweep entry. The row's Results footer reads the sweep when it has something to say (fold text, `peak X V@Y V`, or `sweep failed` when a failed sweep recorded no point). Any range line's Results footer puts its reach first, then the line's counts when both fit the 27 cells (`PPS: 3.3-11V, 38/39 pass`; `result_layout::with_counts`, user 2026-11-28). A range that reached its whole span reads the span, with no `reached` |
| PD block (Running and Results) | ONE block for every PD step. Every line wears its label, a wrapped one too (user 2026-12-23), the sweep's `+S` on the first only. **One test family, one line** (user 2026-12-08, K2 and web): PD fixed, EPR fixed, PPS, AVS, UFCS, SCP, QC2, QC3, FCP, AFC... each start a line of their own. A line wraps only when its equal cells no longer fit the width really available. On the K2 that is 153 px beside the label strip, and the 5-cell row capacity `kit::kResultMaxCells` never breaks a line first (`test_the_cell_cap_never_wraps_early`). On the web it is the grid's real width (`CtGrid.webMetrics`), with no cell cap, repainted on resize. The web card report keeps the K2's metrics: it reads "as the K2 draws them". Order: the SPR fixed levels as volt chips with their current brackets (PD 2.0, PD 3.x, ascending); then the EPR levels that ran (above 20 V, as the Offers grid) on their own line under the `EPR` badge, never a second `PD` line; then each PPS range as a chip `PPS 5-11V` over its bracket `5A`; then each SPR and EPR AVS range as `AVS 15-28V`. On Results the kind word is the line's badge label (not in the cell, not in its width). On Running's label-less column it leads the cell. The range chips of one kind word share lines of their own (`PPS`, `AVS`) and never sit beside a fixed level. A kind the source never offered has no chip (its placeholders fold into `None`, below). A source that offered no PD at all folds to `No reply: PD` (never ran: `Skipped: PD`). The grid drops the EPR "offered / entered" row and chip, because the levels that ran are volt chips. A skipped EPR level or EPR AVS range leaves the block's lines and is listed in the Skipped lines like any level (cable, refused, over the cap included); the PD Steps page gives the reasons. The placeholders of a PD kind the source never offered (EPR, EPR AVS on an SPR source) fold into a dim `None` row (was `No offer` until user 2026-12-15; its words, those of the `Skipped` row and the names of skipped steps tell the two AVS kinds apart, user 2026-12-24: `EPR` the EPR fixed levels, `AVS` SPR AVS, `EPR AVS`; a skipped EPR AVS range reads `EAVS 15-28V`, with no badge, on the block's `Skipped` line), never `Skipped` (user, 2026-11-28; the Deep-only checks' rows `Cable`, `D+/D-`, `Switch` stand before the folded rows, words only, not openable, user 2026-12-15): footer `Not offered by charger`, each step a None cell (dim, no strike) reading `NOT OFFERED` on Steps and Detail. OK on a line of the block opens the steps behind that line's chips (a range line its APDOs with their sweeps, the fixed line its levels; `result_layout::line_pick`). The footer names the focused chip's kind. **Layout B** (Results of a Deep run with its spec stage): a range line takes its kind as the label (`PPS | 3.3-21V 5A | shape`), and each range's spec word is a cell of its own right after its chip (web, older Deep records), under a 2 px rule above the block's first range line (CHARGER_TEST_FLOW "PD spec section"). The cell is Pass fill for "spec", Caution or Fail for a group word, no fill for "-". Rows differ in height (26 / 40 px): scroll works on lines |
| Lone cell that never ran | spells its reason: `None`, `no reply`, `needs load` |
| Deep check rows (Results and card, 2026-12-15) | `Cable`: one chip per identity, its top current over a bracket naming the identity (`none`, `3A`, `EPR`), a flagged read amber (Partial), a skipped one struck; OK toasts the reads in words (`Over 3A w/o e-marker`, `5A cable, still 3A max`, `Same offer on every cable`, `Offers follow the cable`). `D+/D-` (the divider name) and `Switch` (PD, the legacy unit, PD) are words; none opens a Steps page |
| OEM level row (Results, VOOC family) | the detection chip, then one chip per power level by its watts (`SVOOC 65W`, cell `SVOOC` over the bracket `65W`). `claimed` is green (user 2026-12-23), `not reached` is none (dim), `not tested` is skip and moves to the Skipped lines. Footer: `up to 120W claimed` (`docs/features/CHARGER_TEST_FLOW.md`, OEM power levels). OK: `VOOC` lists its lead unit's steps, `SVOOC` the other family units' (`result_layout::row_has`) |
| Focus (Results) | the label strip turns `kFocusT` with the 3 px bar; label and bracket text turn `kFocus` |
| Scroll | by pixels, whole rows only, up to 8 rows on screen |
| Running | the unit under test's levels on the right column ("Live run"): volt-only rows, no label column, no current bracket; a level nobody will ask stays on its line, struck. No follow, no scrolling |
| Repaints | a row when its shape changes; single cells when only verdicts change; the running outline alone (`sync_dots`) |
| Seen in | `flight_step15.png`, `flight_deep_scrolled.png`, `results_end.png`, `results_scrolled2.png`, `fold_results.png` (merged PPS chip) |
| Report card (Tools > Charger library, open card) | The same grid under the card head (y60..footer), fed from the stored card (`cards_grid`, `ui_cards.hpp`), with tones through `report_card::tone` and the Results' `tone_verdict`. One unit per row. `PD` shows the highest SPR level that passed, the first fixed target that failed, and one cell per EPR level. Each range shows `3.3-11V` over its current, the label `PPS+S` when a sweep is stored, caution amber for a fold or deviation (else green), then `caps 19.4V` / `at 13V`. Each tested legacy protocol shows its top level passed and first target failed, or `no reply` when it never answered. A `NOTES` heading then sits over one-word rows: Xiaomi one cell per mode (a card without steps), `Firmware` and `Cable` (the build and cable the test was made with). There is no Handover, QC, OPPO, SCP or Lists row (user, 2026-12-10). PLUS/MINUS move the unit focus and scroll. OK raises the row's value as a top toast (`cards_range_toast` / `cards_group_toast` / `cards_note_toast`, at most 30 cells, cut only at a clause; `Caps at 19.4V of 3.3-21V 5A`, `5V max, failed at 10V`, `Xiaomi 55W pass`). A stored-steps row without a group gets its own words (`No reply: VOOC UFCS VIVO`). There are no sheets. Head: the title (`ANKER 100W N3`, `Charger N3`) and `100W  ZIMI` (or `No PD identity`), no fingerprint. A handover fault, reboot or dark charger replaces that line with `Handover fault` / `Rebooted in the handover` / `Charger dark: unplug 3min` in `kError` (as the Results' best line). The list note reads `Scan 3/6 pass, spec 30/37`. The list has a row for every list of a charger (`Store::numbers_with_lists`: the lead, then its other lists newest first); a user-named card of a charger with several lists reads `<name> N<no>`, an auto name carries its number already. PD Spec's Lists and Last result open the run's own card on its PD SPEC section whichever list it is. PLUS past the last unit (or the last PD SPEC check) opens the Delete page: the card head and a `DELETE` ActionCell (`History is lost for good`). OK arms it to `CONFIRM`, the bar drains over the confirm window, a second OK deletes, any other key disarms, and BACK or MINUS leave. A card with stored steps draws the Results grid from them, but OK still raises the toast: there is no Steps page on a card (the steps stay in the shell and the web, `k2_remote cards steps`) |

**Pair row** (`ResultRowSpec::label_w = kResultPair`, 2026-12-22): two units side by side, each on its 104 px half: a left-aligned label (`kResultPairLabelW` 50 px, font 16, font 12 when it is wider) and one cell.
`label` / `cells[0]` / `focus` are the left unit, `label2` / `cells[1]` / `focus2` the right one; with `n` 1 the right half is blank. The group's name is an overline (`section`, `heading`).
The PD Spec Results and the card's PD SPEC section use it (`spec_row.hpp`; `spectext::pair_pos` / `pair_item` map the cursor's item to a row and a half). The cursor steps item by item, left to right.
A cell holds at most 8 characters: the worst value, `ok` / `fail` / `note` for a word check, the dash for a skip. The limit, the fail count and the reason are the OK toast's.

### 5.11 ProgressBar: `kit::ProgressBar`

| | |
|---|---|
| Purpose | Steps done of total. The Running view counts rows the run executes (`result_layout::run_progress`: Pass and Fail over every row that is not a Skip), so plan-time skips are not work and a fresh run reads empty |
| Geometry | 3 px tall. Running: the run strip's rule, x0, y22, 208 px (edge to edge) |
| Colours | `kRule` track, `kFocus` fill |
| Repaints | only the span that changed, between steps |
| Seen in | `running_hold_in_rot0.png`, `ufcs_cuktech_running.png` |

### 5.12 HeroReadout: `kit::draw_hero`

| | |
|---|---|
| Purpose | The one live value of a walk-by screen |
| Geometry | font 48 digits right-aligned in a fixed box; unit in font 24 on the baseline, 3 px behind |
| Running | digits x68..163, top y67, 4 characters, `V` after them; `kVolt`. A sweep row reads to the mV (`kit::HeroTail`, user 2026-11-27): the first 4 characters at 48 px, the rest in font 24 on the baseline right behind the box (native cell offsets, so no landscape drift), `V` last: `7.25`+`3V`, `20.0`+`43V` |
| Waiting | right edge x170, top y34, 5 characters, overline `VBUS` in font 12 at x6, y26 |
| Colours | `kVolt` when up; `kCaution` between 0.5 V and the start threshold; `kFaint` at 0 |
| Format | 2 decimals below 10 V, 1 above; `--` when unknown |
| Repaints | changed characters only, at most 4 times a second |
| Seen in | `running_hold_in_rot0.png`, `start_waiting.png` |

### 5.13 Window bar (Running): `kit::WindowBar`

| | |
|---|---|
| Purpose | VBUS of the step under test against the verdict's window, on one horizontal volts line under the Window row (user 2026-12-15: replaces the vertical ladder) |
| Geometry | x6..201, y125..132 (`runlay::kWinBar*`). Fills only, stretched in landscape: a 2 px `kRule` track centred, the window band (`kOkT`, 1 px `kOk` ends), 2 px ticks, a 3 px needle; no labels (the Window row names the bounds) |
| Scale | A fixed step: its window x ~2.4 each side (`runview::ladder_scale`). A sweep point: zoomed on the set point as a fixed step (over the point's `±kErrOkMv` window, user 2026-11-28); the position in the range is the phase's `Sweep n%`. The whole range (`runview::sweep_range_scale`) applies only before a sweep has a set point. The probe's vSafe5V baseline scales as a fixed step. The OPPO test (SVOOC ceiling) scales to the VOOC range. A new scale applies only on a new row or interlude, or a sweep's next set point (`WindowBar::rescales`) |
| Marks | A fixed step has one `kFocus` tick. A sweep has one `kFocus` tick at the set point. VOOC and the OPPO test show the range band only. The identity probe shows the vSafe5V baseline (never judged), so no bar is empty |
| Needle | VBUS in `kVolt`, `kError` when judged (holding, sweeping) and out of the window; clamped to the ends |
| Repaints | The whole bar (196 x 8 px) in one budgeted call, only when its model or the needle's column changes (signature-gated) |
| Pure logic | `include/k2/ui/run_view.hpp` (scales, bounds, side), `kit::bar_col`; tests `test_run_view`, `test_kit` |

### 5.14 InfoBlock: `kit::kInfoPitch`, `kInfoTagX`, `kInfoValueX` (painted through a `KvLayout`)

| | |
|---|---|
| Purpose | Tag and value lines where a table's rules would be too heavy |
| Geometry | 20 px rows (`kInfoPitch`). Tag font 16 `kDim` at x4. Value font 16 at x52, up to 21 characters |
| Repaints | the whole row is wiped and redrawn (224 x 20) |
| Seen in | Home `b_home_flat.png` (y196..239), Loop probe `mock_loop_running.png` |

Values use the protocol row formats of section 6.4.

### 5.15 Line cells and checklist (Waiting)

| part | geometry |
|---|---|
| Two-column line row | 26 px rows at y86 and y112. Tags font 16 `kDim` at x6 and x118. Values font 16 at x42 and x154, 8 characters. 1 px rule at x112 and under each row |
| Timeout bar | 2 px at y138..139, `kDim` fill on `kRule`, drains to the left |
| Checklist row | 26 px rows at y141, y167, y193. 14 x 14 VerdictCell at x8, y+6 (pass or none). Text font 16 at x28, y+5: `kText` when met, `kDim` when open |

Seen in `start_waiting.png`, `wait_line_moved.png`, `pdspec_waiting_r0.png`. One painter draws them for the charger test and PD
Spec (`runbody::lay_wait` / `paint_wait`, `include/k2/ui/run_body.hpp`).

### 5.16 Patterns

**Review first.** The charger test (2026-12-31, was a three-step wizard), `wizard_0_open*`
- The page opens on its Review with the cursor on START and the last picks filled in: two OK presses start it, as they do on PD Spec.
- Each pick is a Review row that opens its list (`kv_row_open`). A pick returns to Review on START; BACK without a pick returns to the row.
- BACK on Review leaves the page. No step dots, no "Next" row.
- With nothing picked since the boot the rows show the defaults in the same words as a pick: `All tests`, the stored level, the stored cable
  or `EPR 50V 5A`.

**Pick and return.** `b_ct_algorithms.png`, `b_ct_cable.png`
- A RowList with `Radio` markers. The solid one is the stored pick, and the cursor opens on it.
- OK on a row picks it and returns. Strip: `Pick`.
- The focused row shows what the choice means in its note. The tail shows a count or a rating.
- A row that opens a sub-list carries the chevron. Strip: `Open`.
- Footer: `Picked: <name>`.

**Review, arm, confirm.** `b_ct_review.png`, `b_ct_confirm.png`, `planned_reattach_confirm.png`
- KvTable of what will happen, then an ActionCell with the verb.
- First OK arms: amber cell, the action with a question mark, 5 s bar. Footer turns Caution and says what the second press does
  (`Press again to start`). Strip: `Confirm`.
- Second OK inside the window starts. Any other key, or the window running out, disarms.
- PLUS and MINUS move between the rows that open (`kv_row_open`), the ActionCell, which has the focus by default, and the "Last result"
  row. They are blank on a review page where only the ActionCell takes the cursor.
- A hazard that does not block rides in the cell as the hint line.
- **Review reminder (charger test, 2026-11-21, the user's decision).** Review has no alert band. The ActionCell hint `other port must be empty`
  under START is the only reminder: the K2 cannot see a device there, and START's arm + `START?` is the acknowledgement. The five kv rows
  (Tests, Depth, Spoof, Peak, Power) lay up under the rule at y132 above the 48 px START ticket. Tests (tail: how many run), Depth and Spoof (tail: the
  rating) open their lists; the cursor passes Peak and Power. Under START, a "Last result" RowList row (2026-12-31): the tail says which it opens, `In memory` (the
  run in RAM, when it belongs to this charger or no card is stored) or `Saved` (the card), and the focused row's note names the card or says
  `Not saved to a card`. Absent when there is neither. PD Spec's Review has the same row under an `Unlocks` toggle row (Check marker, tail On green / Off dim, OK reads Toggle); a START of several runs ends on its Lists page (RowList, Verdict markers, offers text, red `nF` tail, note with the cable / fails / score; `test_ui_pdspec_tool` dumps both in four rotations). Tests counts only the rows that will run: a plan's dropped rows are never named on the K2 (Q5,
  2026-12-15). `test_ui_no_truncation` covers it in four rotations; renders `mock_ct_review*`, `mock_ct_confirm*`.

**Alert with choices.** `ra_guard_refuse.png`
- AlertBand, two body lines saying why, then the choices as a RowList. The first choice is the default.
- The risky choice is in `kCaution`. BACK cancels; there is no Cancel row.
- Footer in Caution states the safe way (`Direct plug is the sure way`).

**Wait.** `start_waiting.png`, `wait_line_moved.png`, `wait_no_charger.png`
- Hero, the line cells, a draining timeout bar, a checklist.
- The footer gives a cause only when the lines prove it. Strip: `Cancel` on OK.

**Live run.** `running_<state>_rot<r>.png` (`K2_DUMP=dir host-build/test_ui_charger_test`: hold in and out of the window,
SCP sweep, QC3, UFCS window, handshake, OPPO listen, VOOC, ceiling, probe, EPR AVS, no reply; four rotations)

Only the unit under test: the run strip, then a key / value stack on the full width (user 2026-12-15: kit parts and text
instead of the ladder), then the unit's cells. Keys font 12 `kDim` at x6, values at x68. Geometry in
`include/k2/ui/run_layout.hpp` (`runlay`, `kBoxes` proven apart in both mappings by `static_assert`). PD Spec's Running uses the
same rows under its own title strip, with its check cells in place of the unit's; the keys, rules, Step and Window rows, the Error
text and the bar's model are one shared painter (`include/k2/ui/run_body.hpp`).

| y | part |
|---|---|
| 3 | `done/total` font 16 at x6; pass / fail / skip counters (glyph + number; `kOk`, `kError` or `kCaution` when only capped, `kDim`; a 0 is dim; skip leaves out the `None` steps); clock `m:ss` right-aligned to x202 |
| 22..24 | ProgressBar as the strip's rule, full width |
| 27 | Step: the step's name (`PD 9V`, `PPS 3.3-11V`, `QC3 5V`; a handshake, the OPPO test (phase Trigger) and the identity probe name the stage), font 16 (12 when long), `kText`, the offer kind's badge first |
| 45 | Phase, font 16: `Hold`, `Sweep n%` (the set point's place in the row's range, `runview::sweep_pct`), `Retry N` in `kCaution` while a PD retry requests. No limit word (2026-12-15: nothing is loaded) |
| 64 | 1 px rule |
| 67..96 | VBUS hero (5.12) |
| 105 | 1 px rule |
| 107 | Window: `min  set  max`, the set font 16 `kText` centred in x68..203, the bounds font 12 at its edges. Fixed rows: absolute volts (`8.55  9.00  9.45`); PPS / AVS rows and sweeps: offsets (`-0.36  7.20  +0.36`); VOOC: the range alone. The crossed bound turns `kError` (`runview::put_bounds`, `side`) |
| 125..132 | Window bar (5.13), x6..201 |
| 135 | Error: `Δerr` font 16 at x68: `kOk` inside, `kError` outside, a `kFaint` `Δ` until judged |
| 154..155 | 2 px rule |
| 156..239 | the unit's levels as volt-only ResultGrid rows on the full width (26 px, up to 5 cells a row, no label column, no current bracket): the running cell outlined, passed `kOkT`, skipped struck, pending `kFaint`. The identity probe and the OPPO test outline no cell |

- PLUS and MINUS do nothing (blank labels). Strip: `Stop` on OK. No toasts and no footer.
- Digits and the Window and Error rows repaint on a change, at most twice a second during a step; a new step or phase at once (a row's first beat may leave the Error row to the next tick under the budget). The bar repaints when its model or needle column moves.
- The page holds the reading, the window it is judged against and the bar's model (`hero_mv_`, `win_`), taken on that beat. A whole render (a screenshot, a rotation) repaints what is held and takes a reading only when the beat is due, as the panel would. So the render equals the panel (`test_ui_paint_census` checks every 10 s of a Deep run), and the panel after it keeps a judged Δ. The running cell's outline on a finished cell (a PD spec point) repaints the cell in the Running look.

**Live result grid.** `results_end.png`, `b_ct_results_sel.png`

| y | part |
|---|---|
| 3..20 | Running's run strip with no clock (`runbody::paint_strip`): `done/total` font 16 at x6, then the pass / caution / fail / skip counters, a 12 px verdict glyph and the count (dim at 0); the amber caution counter only when a step is a caution (Running too); a wide strip steps down to font 12 and tighter gaps (`runview::strip_layout` tiers); skip leaves out the never-offered steps (`None`, `result_layout::never_offered`) |
| 24 | 1 px rule |
| 29 | best line, font 16, x6, 26 characters: the PD version first, then the best modes, two spaces apart, trailing modes dropped before the version (`PD3.0  PPS 11V 5A  Mi 55W`; `PD3.2*` when the charger's Revision answer is under its offer; `PD3.0  No passing mode` in `kDim`; no version without PD). A handover fault, reboot or dark charger takes its place in `kError`: `Handover fault`, `Rebooted in the handover`, `Charger dark: unplug 3min` (`charger_test::handover_warning`, user 2026-12-10) |
| 48..49 | 2 px rule |
| 50..239 | ResultGrid with a unit focus |

- Footer: the focused unit's counts. Tone follows the unit: Caution when it has a fail.
- OK opens the focused row's own Steps: only that row's steps, its grid lines on top (at most two, each with its label). A folded
  row shows its units, without a header. A fact row shows, under its own lines, the steps of the protocol it is about: `SV cap` the VOOC family, `SOURCE` (read from PD data)
  every PD step. Every fact fits two grid lines in all four rotations: the K2 words
  are short, the long ones the web's. The QC label keeps "via PPS" / "via PD" / "Qualcomm VID" except Moto TurboPower, and an aborted
  `SV cap` shows its cause (2026-11-30). Only these two facts show (user, 2026-12-10); the QC label, OEM name, OPPO SVID, SCP cap and Mi auth stay in the
  record and the shell. Strip: `Steps`. Long OK shares the card.

**Detail drill-in.** `b_ct_results.png` to `b_ct_steps.png` to `b_ct_detail.png`
- Grid unit, then a RowList of its items (verdict marker, name, measured value in the unit colour, note with the
  reason), then one item: verdict band and KvTable.
- Each level's title names what it shows. BACK goes one level up.
- A detail page has no cursor: the PLUS and MINUS labels are blank.

### 5.17 Section rows (Link Overview): `kit::Section`, `kit::paint_section`

Text rows under a heading (user 2026-12-15: layout B, focus-expand; replaces the Stack slices and their live-row compat mark of
2026-12-01). Constants `kSec*` in `kit.hpp`.

| part | geometry |
|---|---|
| Heading | 15 px: the name font 12 `kDim` at x8; chips (`Ident::Chip` kinds; `Plain` reads as dim text) right-aligned to x202, to `kSecChipEnd` when focused (the drill chevron at x202), in the order added; a chip that does not fit is left out whole with the ones after it. Charger: `LIM`, `CABLE 3A`, `PEAK`, `3A?`, `N offers`, the revision; Cable: `LIMIT`, the maker (`fit_data`, 12 cells) or `no e-mark`; Sink: the request state when rejected, `Dual-role`, the Identify revision, the device's name; contract: `Neg 28W`, `Act 25W` |
| Rows | 15 px, font 12: badge 22 x 12 at x8, value at x34 in unit colours (`draw_units_text`), watts dim right-aligned at x202; the live row a 2 px `kInk` bar at x4 (`kInk2` stale), the K2's own contract too. A 28-cell row fits (`static_assert`) |
| Gap | 3 px: ground, a `kRule` hairline, ground |
| Pinned box (`Section::pin`) | an info box, never focused: a 1 px `kInk3` outline at x2..w-3 with 1 px of ground inside it, the heading and rows at x3..w-3, no gap rule; `pinned_h(n)` = 19 + 15 n px (34 for one row). `Section::icon` puts a 12 px icon at x8 before the name (name at x24); the caller places the box at a fixed y. The outline is the only cue that it is not a row, so no pill or focus colour is used on it |
| Focus / warn | focused: `kFocusFill` ground, the 3 px `kFocusBar`, the drill; warn (a limiting cable): `kCautionT` ground and a 3 px `kCaution` bar |
| Stale | grey text and badges, the chips replaced by the `LAST` pill |
| Repaint | one signature per section (content, y, row count, focus); a builder streams its rows twice (hash, then paint), so no row array sits on the stack |

Link Overview: Charger, Cable, Sink from y2, the contract box pinned at `kPinY` = 206 (its outline ends on the last pixel row). Unfocused (and in the ring view) a section shows one row: the
Charger its top offer, the Cable its rating, the Sink its live row, a state section its word (or its caution reason, the
replug hint). The focused section takes the rows the others leave (8 in portrait and landscape), `+N more` only when its rows
still overflow, the live row kept in view. The contract box is never focused and always shows (the layout does not depend on the data): the `Report` icon, `CONTRACT`,
the PDO in use (a range and its current; a fixed level with the agreed current, not its rating, as Trends and Numbers `Used` print it) `→` the reading (`PPS 5-11V 5A → 9.02V 2.65A`); no contract: `no PD → 5.02V 1.20A` or a dim `none`; after a detach it goes grey with the `LAST` pill. A reading tick repaints the box alone.

Rows: Charger = its offers (watts first, equal watts the higher volts first, `offers::build_stack`; fixed PDOs of one kind and
current share a row, `5/9/12/15V 3A`); Cable = the rating
(`EPR` / `5A` / `3A` badge, `20V 5A 100W`), `USB` speed (`unknown` for a plain cable), `PAS Passive` or
`ACT Active, re-timer`; a direct plug `Direct plug` dim; Sink = its sink PDOs (Get_Sink_Cap or Identify) with the requested
one live. A state section: its word (`No charger`, `Not read`, `PD missed`, `Type-C 5.02V 3A 15W` ...), then up to two dim
lines.

### 5.18 Kind badge: `kit::draw_kind_badge`

Only the visual areas wear it (user, 2026-12-04): Home, the Link page and the charger test's Running and Results. Everywhere
else the kind is the plain word in the row text. 12 px tall, font 12, black on the kind's fixed colour (4), grey (`kInk2`)
when the row is stale, unused or never offered. PD kinds `PD`, `PPS`, `AVS`, `EPR` (22 px). The blue FC badge (#5b8cff,
`OfferKind::Fc`) carries a non-PD fast-charge word inside, as the sources produce it (`kit::fc_badge_word`): `QC2`, `QC3`,
`QC3+`, `QC2B`, `QC3B`, `AFC`, `FCP`, `SCP`, `VOOC`, `SVOOC`, `SVOOC65`, `UFCS`, `VIVO`, and `MI` for a Xiaomi
mode (`Mi`) or the Xiaomi row; width `kit::kind_badge_w`: 22 px up to 3 cells, then 6 px a cell (`UFCS` 28, `SVOOC65` 46).
One painter; pages do not draw their own.

| where | how |
|---|---|
| Home protocol row, Graphs info row | the badge replaces the tag: `[PD] CC1`, `[QC3] 3.6-12V`, `[SVOOC] 9.0V6.5A`; on Home two compositor items. The badge and its gap never take more than the "TAG " text (static_assert), so the value rule is unchanged. `CC`, `DCP` stay text |
| Link Stack rows | 5.17 (the same box); the Cable slice's rating key reads `EPR` (pink) for an EPR-capable e-marker, else amber `5A` / grey `3A` (kept as shipped, 2026-12-04) |
| Link Charger / Sink sheet | the key column: `PD` (SPR fixed), `EPR`, `PPS`, `AVS`; grey on a `none` row or a stale sheet |
| Charger and Sink head chips | `Ident::Offer`: the `EPR` / `PPS` / `AVS` capability chips, filled in the kind colour, grey when stale. The cable chips stay outline |
| ResultGrid label strip | the caller marks the label (`ResultRowSpec::label_kind`, `draw_result_row(..., label_kind)`): `build_grid_row` (Charger library, the Steps header lines, cards) sets it for a kind word and, on the Xiaomi row, labels it `MI` in blue. Grey when every cell is None or Skip (part of the row's shape signature). PD Limit, PD Spec, PD Stress and twin Details leave it 0: their labels are text |
| VerdictCell with a kind | `ResultCell::kind` / `draw_verdict(..., kind)`: Running's unit column (`[PPS] 3.3-11V`), `kKindCells` blank cells under the badge, grey on a None or Skip cell |
| Running Step row | the badge before the step's value (`[AVS] 12V`, `[PD] 20V`) |
| Charger library best line | a kind or FC word's cells are left blank and the badge sits on them at the line's native advance (`PD3.0 [QC3] 5V [UFCS] 15W [MI] 55W`; a 3+ cell word is never narrower than its badge); a 2-cell word (`PD`, `Mi`) takes a third cell while the line has one to spare. `PD3.x` is a revision: text |

Text, not badges (user, 2026-12-04): PD Limit rows (`PD` / `PPS` / `AVS`, "cut by PD"), Compat offer rows and Pick
(`PD 20V 5A`, `PPS 11V 2.25A`; V and A keep their unit colours, `kit::kv_row_units`), twin detail facts and Details, the PD
Trigger offer list and Offer row (`PD` / `EPR` / `PPS` / `AVS`), the charger-test Steps rows, PD Spec, the Charger Info
Proto row, the Spoof page. Also text (2026-12-03): the PD revision, notes, toasts, footers, box titles, tool names, `Var` /
`Bat` rows, the sheet's `Used` row value, Review lines, the collapsed `Skipped` cells. Cable badges and the `EPR: yes/no`
row are not offer kinds.

Compat offer rows (2026-12-03): marker + value in font 16, no tail word. The marker is the verdict (check = pick, white bar =
usable, amber = the cable caps or blocks it, dim dash = unused, dim text). No note under the focused row (user, 2026-12-04,
overrides the 2026-12-03 note): the marker carries the verdict. The Pick line never repeats the watts the band shows.

The web follows its own worker's scope; the words map the same way: SPR fixed = `PD`, EPR fixed = `EPR`, `PPS`, AVS (SPR or
EPR) = `AVS`; what did not run says `EPR AVS` (Results' None and Skipped rows and their steps, K2 and web). PD Spec's CAPS check for the fixed offers reads `PD` (`spectext::kCheckGrid`).

### 5.19 HelpBox: `kit::paint_help` (2026-12-05, charger test settings)

A fixed help window under a short one-line list (`RowList::init_rows`: the window is exactly its rows, no open row), so the
list never moves. At y (the rows' end): a 2 px `kRule` rule; a font-12 `kFocus` head `<Setting>: <value>` at y+6; up to
`kHelpLines` (4) font-12 `kText` lines from y+24 on a 15 px pitch, x8, each within `kHelpMaxPx` (174 px, 29 cells;
static_assert per table). Each line is one slot with its own signature and budget item (the head carries the rule), painted on
its band of the ground around the text (`paint_texts`). The page resets the signatures in `invalidate()` and `draw_static()`.

## 6 Copy

### 6.1 Footer voice

- One fact, at most 27 characters. Pattern: `[state]. [cause or action]`.
- Never a key name. Say what will happen, not which key does it: `Press again to start`.
  The one allowed key name is the hold-plus hint on Waiting (`No VBUS. Hold + few secs`).
- Sentence case. No closing full stop on a single clause.
- A count carries its unit: `25 steps, 5 failed`.
- Constant footers are checked at compile time with `all_fit`.

| screen | footer |
|---|---|
| pick list | `Picked: All tests` |
| group list | `4 of 6 families on` |
| armed | `Press again to start` |
| alert | `Direct plug is the sure way` |
| running | none on screen; the remote view's message keeps `FCP: step 1 of 3` |
| results | none (the counts are the page's); `Card not saved. Storage off` / `Card waits. Storage full` |
| steps | as results; OK on a row raises the step's toast (`7.14V in 6.78-7.50V`, `Not run: no VCONN from source`) |

### 6.2 Strip vocabulary (`label_violation`, `kOkVerbs`)

| slot | text | rule |
|---|---|---|
| BACK | `Back` | `Stop` only while a run it would stop is live |
| MINUS / PLUS on a list | `Up` / `Dn` | long press `Prev` / `Next` on a rotation page |
| MINUS / PLUS on a value | `-` / `+` | never mixed with `Up` / `Dn` |
| MINUS / PLUS on a page with no cursor | blank | |
| OK | one verb from `kOkVerbs` | names the focused item's action |
| OK, second press | `Confirm` | |
| long press | `word*` or `short/long` | long OK is `Share` where a screen has one thing to share |

Charger-test verbs: `Pick`, `Open`, `Toggle`, `Set`, `Next`, `Start`, `Confirm`, `Cancel`, `Stop`, `View`,
`Steps`, `Diff`, `Resume`.

### 6.3 Row copy

- **Row text.** A name. Sentence case. No verb unless the row is an action (`Start anyway`).
- **Note.** Sentence case (capital first; the RowList painter capitalises a composed note), no full stop, at most 31 characters. A row has
  one only for a blocked reason (`Load attached. Unplug it`), a needed action (`Charger in, bank on output`, `Replug to apply`) or a
  data value (`Fail: timeout`, a twin's `PPS up to 33W`); an option note stays compact (`PD, QC, UFCS, vendor modes`). A note that
  restates the row's name goes (user, 2026-11-29); a row without one does not open.
- **Raw ids** (PDO positions, SVID numbers, VDO words, XID, counters) stay off the K2 screen; the shell and the web have them. Vendor
  names and VID:PID stay.
- **Tail.** A number with no label when the column is obvious (`15`), else a value (`5.0V`), else a short word.
- **Upper case** only for the alert word, the verdict word, the action verb and pills.
- **Ports** are "top port" and "bottom port".
- **Absent values.** A short dim word in its field (`n/a`, `none`, `off`, `not asked`), never `--`. An empty list is one dim row that names what is missing, its note says how to add one.

### 6.4 Number formats

| quantity | format | example |
|---|---|---|
| Volts, hero | 2 decimals below 10 V, 1 above | `5.00`, `20.0` |
| Volts, measured in a table | 2 decimals | `5.00V` |
| Volts, measured in a list tail | 1 decimal | `5.0V` |
| Volts, a level | trimmed | `5V`, `4.5V`, `12.5V` |
| Amps, a level | trimmed | `3A`, `2.25A` |
| Milliamps | whole | `0mA` |
| Watts | whole | `100W` |
| Watts, an OEM level or chip | 0.1 W below 100 W, whole from 100 W, at most 5 characters | `22.5W`, `65W`, `120W` |
| Range | hyphen, no spaces, one unit | `4.75-5.25V`, `3.3-21V` |
| Elapsed | `m:ss` | `0:04` |
| Duration | 1 decimal | `1.5s` |
| Count | number, space, unit word | `41 run, 5 skip`, `1/46 steps` |
| Step of | words | `step 1 of 3` |

- A unit takes no space from its number: `20.01V`, `60s`, `2min`.
- Several quantities in one value take one space between them: `20V 5A 100W`.

Protocol rows (InfoBlock, Home): one space before the current, fixed level or range (2026-12-22). Home and the Graphs info row
draw `PD` / `PPS` / `AVS` / `EPR` as the kind badge and a fast-charge word (`QC3`, `FCP`, `SCP`, `UFCS`, `SVOOC`) as the blue FC badge (5.18).
`CC` and `DCP` stay text, and the InfoBlock (Charger Info Proto) is text.

| source | row |
|---|---|
| PD fixed / EPR | `PD 20V 5A` / `EPR 28V 5A` |
| PPS | `PPS 3.3-21V 5A` |
| AVS | `AVS 15-28V 140W` |
| QC2 | `QC2 9V` |
| QC3 / QC3+ | `QC3 3.6-12V` |
| AFC / FCP | `FCP 9V 2A` |
| SCP | `SCP 10V 2.25A` |
| UFCS | `UFCS 5-20V 5A` |
| VOOC / SVOOC | `SVOOC 10V 6.5A` |
| Type-C only | `CC 5V 3A` |
| BC1.2 | `DCP 5V 1.5A` |

### 6.5 Plain prose on the K2 (user, 2026-12-10)

K2 text follows the LPS-100 plain prose specification as far as the 240 px screen allows. Compact wins over full
sentences. The web and the docs follow LPS-100 in full.

- **Labels stay terse.** Row names, row keys, tails, pills, strip words, reason codes and one-line statuses keep the
  label exception (LPS-100 Rules 1.3 and 2.4): `no PD`, `not offered`, `Stopped`.
- **A colon separates a key from its value only**: `Basis: its sink caps`, `Send again: 9V 3A`, `PD Spec: stopping`,
  `Refused: <short form>` (Trigger, 2026-12-05).
- **Notices, toasts and help read as sentences.** A state followed by an action or a verdict is two clauses, never a
  colon reveal: `Load attached. Unplug it`, `Stopped. VBUS too high`, `Charger asleep. OK wakes it`. Pattern:
  `[state]. [cause or action]`.
- **Detached by USB** (`pd detach`): Trigger reads `Detached by USB. OK attaches`, Link `Detached by USB`. A key (OK on Trigger,
  Reset & re-read, Reset link) or a USB command attaches; opening a page does not.
- **No splices.** No `;`, `·` or dash between clauses: `Every 100mV at 1A. Opt-in`. A `·` stays only between metadata
  items (`Standalone PD read · no PD seen`).
- **State the positive** (`Reset & re-read wakes it`). Keep a negation for a failure, an absence or a
  limit (`Card not saved. Storage off`, `Resumes at 5V. Never raises`), and keep its strength.
- **Shortenings allowed**: `w/`, `w/o`, `max`, `min`, `approx`, the units, the protocol names.
- **Line breaks.** A help window (`kit::paint_help`, 4 lines of 29 cells) wraps one sentence over its lines. A notice
  has at most one line break, in place of a second sentence.
- **Fit before cut.** Where a sentence does not fit its box, shorten with the list above, then break the line, then drop
  a word. Never drop a fact, a limit or a warning.
- **Left as they are**: reason codes mirrored in the report card and the web (`name(Reason)`, PD Spec check names,
  `UNSAFE: unplug source`), the Waiting hints (section 7 of the k2-micro-gui skill), `Powah metah startin`, and log,
  shell and wire text.

### 6.6 No truncation

- Text cut to `...` is a build failure.
- Constant strings: `static_assert(all_fit(table, advance, box_px))` beside the table (`trunc.hpp`).
- Runtime strings: host builds log every cut; every UI test fails on one; `test_ui_no_truncation` walks every
  page in four rotations.
- External data (saved names, vendor strings) goes through `fit_data`: counted, not failed.
- The fix is to reword, or to let the focused row open its second line. Never a smaller font.
- Runtime numbers in a fixed lane need a worst case that fits: the PD limit toasts (`kLimToasts`) are asserted against the
  toast width, the note "hides offers above 100W" against `kNoteMaxPx`, and the Home suffix (7.9) against its 16-char lane.

## 7 Page audit

What each page outside the charger test does differently, and how to align it. These are proposals. Where there
is a real choice, the options are listed and none is marked.

### 7.1 Ranked by payoff

| # | page | change | why it pays |
|---|---|---|---|
| 1 | Device twins | the decided redesign, section 9 | names are cut today (`Galaxy S2...`); no way to see why a device is limited |
| 2 | Who's attached | empty states, table rows and footers in the kit language | the most text-heavy page; three different looks on one page |
| 3 | Tools | focused row opens its hint; calmer blocked rows | the hub is opened most often; the hints are written and not shown |
| 4 | every page | strip pair spelling, footer fill in landscape, who reads `Stop` | small, visible on every screen |
| 5 | Loop probe, PD trigger setup | verdict marks for step results; the Waiting checklist instead of the card | brings two more run pages into the run language |
| 6 | Lines (Numbers' second view) | plain tags, one verdict row | removes pills from a normal state and a literal `...` |
| 7 | Detail | words spelled out, fewer placeholders | read-only page, low traffic |
| 8 | Settings, Diag, PD diagnosis | footer wording, blank keys | already close |

### 7.2 Every page

| finding | where seen | proposal |
|---|---|---|
| The list pair has four spellings: `Up/Prev` + `Dn/Next`, `Up/Prev` + `Dn`, `Up/Prv` + `Dn`, `Up` + `Dn` | `mock_tools.png`, `mock_settings.png`, `mock_twin_list.png`, `mock_diag.png` | Rotation pages: `Up/Prev`, `Dn/Next`. Menus: `Up`, `Dn`. `list_strip()` adds the long alternative `Prv` even on a menu, where no long press exists; drop it there |
| A tinted footer stops at panel x224 in landscape; the last 16 px stay `kBar` | `b_ct_confirm.png`, `mock_tools.png`, `mock_diag.png` | `draw_footer` fills `s.w` (224) inside a 240 px band. Fill the band's width |
| Who reads `Stop`: charger test puts `Stop` and `Cancel` on OK and keeps `Back`; twins and Loop probe put `Stop` on BACK and blank OK | `b_ct_running.png`, `mock_twin_running.png`, `mock_loop_running.png` | Option A: the charger-test way everywhere (OK stops, BACK reads `Back` and stops first). Option B: BACK reads `Stop` everywhere, OK is free for `View`. The reference is A |
| Table row pitch: 26 (kit), 25 (Detail), 22 (Diag), 20 (Who's attached, PD trigger). Key font 16 (kit) or 12 | `b_ct_review.png`, `mock_detail.png`, `mock_diag.png`, `mock_pd_cable.png` | Option A: 26 px and font-16 keys everywhere; dense pages scroll or merge rows. Option B: allow one dense variant in the kit (22 px, font-12 key) and name it |
| A footer names a key | `mock_pd_source.png`: `OK > Refresh to read all` | State the fact: `Caps not read yet` |

### 7.3 Who's attached (Source, Cable, Sink)

The attach's auto read (the charger's identity, modes and extended caps, once per attach, only on the K2's own contract) shows as
a toast `Reading charger n/m`, then `Read: 4 got, 1 unsupported`, while the rows move from `Asking...` to the answer. A row
nothing asked reads `not asked`. An aborted read leaves `Inline: blocked` / `Charger test` on the rest.

The Source tab (the Charger place) leads with the offers. The logic is pure, in `include/k2/ui/offer_rows.hpp` (`test_offer_rows`).

- The hero is the largest offer of the live list in watts (the EPR list merged in; the SPR list only when the cable limits the link), never the Source_Capabilities_Extended PDP. The sub-line counts the real offers (EPR survey
  included, gap slots not) and the identity state.
- PD (the SPR fixed offers), EPR, PPS and AVS follow, always in that order, each keyed by its kind badge (5.18). A kind with no PDO is a dim `none` under a grey badge
  (EPR on an EPR-capable charger whose list was not read shows the survey word).
- PD and EPR PDOs are grouped by current (`5/9/15V 3A`, one current per row, a row never ends in another group's current). PPS and AVS take a row per APDO.
  An AVS range is rated in watts (`15-28V 140W`, `kWatt`).
- The offer in use wears the live mark of the Overview (`kit::live_mark`, 5.17): a 2 px `kInk` bar left of its badge. In a row of several levels
  a 2 px line under its digits says which one (user 2026-12-31). The hero stays the charger's best. No mark without a contract, after a detach, once the
  sink left, or for a Request that was refused (it has no `Used` row either) or whose offer is not listed. The K2's own contract is marked too.
- The Sink tab's line reads `Asks 50W of 55W`: of the offer in use, not of the charger's best. A fixed level asked whole reads `Asks 27W`.
  A Request whose offer is not known keeps `Asks 27W of 105W offered`. The `Pwr` row below it is the watts alone (`50W`), or `60W by cable`;
  without a request the charger's best.
- The row's tail run is drawn from the head's origin with a native pixel offset (`kit::TextRun::dx`). The landscape map stretches run origins, not glyphs,
  so a tail placed by its own origin drifted right.
- The old `PD`, `Ext` and `EPR` detail rows are folded in (the Ext row survives only as `PDP nW EPR mW` when an EPR rating exists).
  The Sink tab's PDO rows share the same builders.

Renders: `mock_pd_source.png`, `mock_pd_sink.png`, `mock_pd_cable.png`, `mock_pd_cable_no_chip.png`,
`mock_pd_cable_not_probed.png`, `mock_pd_cable_chip_silent.png`.

| diverges | proposal |
|---|---|
| Empty states are an upper-case font-24 headline (`NO CHIP FOUND`) and three lines of dim prose. Upper case is for alerts and verdicts | Use the verdict band: 36 px, `kSurface`, dash glyph, the word (`NO CHIP`). One body line in font 16. Keep the rows that still hold a fact (Type-C, Draw) |
| The footer repeats the headline (`No chip found` under `NO CHIP FOUND`) | The footer gives the next fact: `Plain cable, no e-marker` |
| Body prose names a key (`then OK -> Read cable.`) | Drop it. The strip says `Actions` |
| Table rows are 20 px with font-12 keys; 8 rows on the Cable tab | With the kit table: merge Current, Voltage and EPR into `Rating 5A 20V 100W`; six rows fit under the tabs. Or keep the dense variant of 7.2 |
| The tab strip looks like the wizard's progress rule (same 74 px segments, 2 px underline) but means "one of three" | Option A: keep; tabs have names in them, the rule has none. Option B: fill the active tab with `kFocusT` so it reads as focus, not progress |
| Source tab with no PD is one line and an empty body | Show what is known as rows (`Type-C 5V3A`, the BC1.2 or QC row) in InfoBlock format |

### 7.4 Tools

Superseded by the ring and the place pages (0.2, 0.3); the hub list below no longer exists.

Renders: `mock_tools.png`, `mock_tools_end.png`.

**PD Spec** (Tools row `kToolPdSpec`, `PdSpecPage` in `ui_pdspec_page.hpp`; the run is `PdSpecSession`; checks in `docs/features/PD_SPEC_CHECK.md`):
kit parts only, the charger test's flow without its Steps stage (grouping B: the checks are the rows).

| Stage | Body | Strip |
|---|---|---|
| Review | KvTable (Charger, Checks, Output), ActionCell START (two-press confirm); a refusal is the footer (`StartResult` words; a self-powered K2 reads START dim). Under it one RowList row "Last result" (Report icon, tail the card's name when it fits, else the focused row's note; absent when no card has a PD SPEC section) | Up / Dn move the focus (START, row); OK Start / Confirm, or Open on the row (the card's section, BACK returns) |
| Waiting | the charger test's Waiting: VBUS at 48 px, the give-up clock, the checklist (Rd presented, VBUS up, Source caps) | BACK Stop (gives up) |
| Running | family and item over a ProgressBar; pass / fail / skip counters; VBUS at 48 px (the keep-alive and Hard Reset families add a word); the item's min / elapsed / max; at most `kRunBudgetPx` painted a tick | BACK Stop |
| Results | the charger test's Results strip (`runbody::paint_strip`, no clock): checks with a verdict of all checks, then pass / noted (amber, when any) / fail / skip; the revision-claim line (font 12, `spectext::claim_line`: "Claims R3.2 (Revision): 1 missed", its word the verdict, kOk / kError ink) and a ResultGrid: the Claim first under CAPS (the claimed revision in a verdict cell; OK toasts the first rule missed, `claim_toast`), then the checks two to a row (pair rows, 5.10; six groups, worst value in the cell, 8-character labels from `spec_text.hpp`); the footer names how the run ended and "Not saved to card" when the save failed | Up / Dn, OK Open |
| Detail | verdict band + the check's worst value, limit, count and place; Up / Dn step through the checks | Up / Dn |

The card's PD SPEC section (Charger library) paints the same rows with the same grid painter; the list tail reads T (charger test), S (spec) or
T+S. A Deep charger test has no spec stage any more. Renders: (`pdspec_*_r0..3`, `cards_spec_*`, two contact sheets).

**PD limit row** (only in a `K2_PDLIMIT=1` build since 2026-12-13; no tool slot, `ToolsPage::kLimitRow`): name "PD limit", tail the armed value
(`27W`, amber) or `Off` (dim). The focused row's note reads "hides offers above 27W" (armed) or "hides offers above a limit".

OK opens a pick-one picker (`ToolsPage::View::PickLimit`, `Radio` rows, strip Pick / Select). Its rows are `Off`, then one row per
distinct power level of the charger's real offer list below its maximum (fixed PDOs, V x I, clamped to 5..100 W; at most
7 rows), the second column the PDO (`5V3A`). A 65 W charger offering 5V3A, 9V3A, 15V3A, 20V3.25A gives Off, 15W 5V3A, 27W 9V3A, 45W 15V3A.

OK picks, applies at once through `Ui::pd_limit_arm` (the path of the remote command `Cmd::PdLimit`) and returns to the
list. Back returns to the list with the limit unchanged. A refusal or an empty list is a toast (`No charger offers yet`,
`Port in use. Stop it first`, ...). When the limiter gives up (rate, charger or sink resets, sink ignores it, EPR), the
Tools page shows "Limit off: <why>" once, if visible.
Renders: `mock_pdlimit_picker_100w.png`, `mock_pdlimit_picker_65w.png`.

While armed, the LINK page marks it on the CHARGER slice with an amber chip `LIM 27W` (`SliceSpec::Warn`, first chip). The chip goes
when the limiter is off or gave up (`mock_pdlimit_link_chip.png`). The connection page mixes the limit into its cheap
signature, so arming repaints once and nothing repaints per tick.

| diverges | proposal |
|---|---|
| The focused row does not open. `tool_hint()` holds a note for every tool and the page does not use it | Give each row its hint as the note (`charger on top or bottom`). The window stays 7 rows |
| Blocked rows carry a red upper-case word (`LOAD`) as plain text; with a load attached three rows and the footer are red at once | Option A: icon in the tone colour, tail word in `kDim`, the footer alone carries the red. Option B: the kit tail pill for the exception (`kErrorT` fill), as `ARMED` on the cable list |
| The footer reads `Ready` in the Ok tone for a ready tool | Info tone with a fact, or the blocker reason when blocked. A ready tool needs no green band |

### 7.5 Loop probe

Renders: `mock_loop_idle.png`, `mock_loop_confirm.png`, `mock_loop_running.png`, `mock_loop_cc.png`,
`mock_loop_done.png`, `mock_loop_refused.png`.

Already speaks the language: KvTable, ActionCell, arm and confirm, ProgressBar and InfoBlock while running.

| diverges | proposal |
|---|---|
| Step results are words in the value (`done 1.5s`, `skip none seen`, `running` in cyan) | A verdict mark per row (`kv_ground` already takes marks): check, dash, running dot. The value keeps the number: `1.5s`, `none seen` |
| The footer does not change when armed (`Cable into own HID port`, Info) | Caution, `Press again to start` |
| `START` again after a run, under a green `Done. Result saved` | Keep. Option: the verb `RUN AGAIN` |

### 7.6 Trigger, Spoof

No current render. Read from the code and the 2026-11-08 renders.

| page | diverges | proposal |
|---|---|---|
| Trigger (PD + FC, 2026-12-05) | | Done: one RowList (PD/PPS/AVS offers, 2 px divider, Scan, FC modes), then one Value (KvTable + 48 px hero + range bar), Confirm (ActionCell) and Live (Offer / Asked / Got / Resets, VBUS hero) for both sides; scan grid and release monitor kept |
| Spoof | two table rows, then a radio list | fine. It is the charger test's cable list; only the armed identity is a filled square, the charger test's pick is hollow with the dim `test` tail (2026-12-04) |

### 7.7 Lines

Render: `mock_lines.png`. Since 2026-12-05 the second view of the Numbers stop (strip `Numbers` on MINUS, masthead `LINES`); the only place the line volts show.
Since 2026-12-15 (UI slim, user) six rows of 26 px from y4: D+ and D-, CC1 and CC2 two to a row (volts, faint under 0.1 V; 2026-12-22), then Rp,
D+/D-, VREF (+ MCU temp), Result (the verdict word in its tone ink, its detail beside it when both fit 18 cells, else the
detail). No bars, ticks or pills. With a cable in the CT003 four-wire load the row's key reads `Cable` and its value `91mOhm V55 G36`
(total, VBUS leg, GND leg; 2026-12-30); for 8 s after the load goes the key reads `Last` and the value is `kStale`.

### 7.8 Detail

Render: `mock_detail.png`. The grid (two columns, 24 px rows) is an approved decision; since 2026-12-05 it is the Readings view of the Numbers stop, the line cells moved to the Lines view (user, Q6 B). 7 rows: Wh|PDO, Ah|Cable, Time|Max, Temp|FC, R|Flow, then USB and Alt each across both columns (2026-12-23: "3.2 Gen2 10G" and "DP 4-lane, TB3/4" are wider than a column).

| diverges | proposal |
|---|---|
| Cut words: `Unkn`, `FastChg` | `n/a` for an absent value (never `Unknown`), `Fast chg`; both fit their cells |
| Idle, most cells are placeholders in several spellings (`-.-/-.-`, `--`, a lone dash) | One placeholder, `--`, in `kFaint` |
| No footer and no OK action | Option A: keep (a pure instrument). Option B: 7 rows of 26 px and a footer for the stale state; frees a row by dropping the parked USB and Alt cells |

### 7.9 Home

Renders: `b_home_flat.png`, `b_home_idle.png`, `mock_home_diag_case1.png`. Home 2c is an approved design and a
walk-by screen with its own grid.

| diverges | proposal |
|---|---|
| The diagnosis word is red text on black (`Power short`). The reference marks a failure with a fill | Option A: keep (a word plus a colour). Option B: tint the row `kErrorT` like an Error footer |
| Nothing else | The InfoBlock rows already use the kit and the protocol row formats |

**Protocol row with a PD limit armed.** A live PD contract gets the suffix ` lim<W>W` (`hm::format_limit`): `PD 9V3A lim27W`,
`PD 20V3.25A lim100W`. The value lane is 16 chars (`hm::kProtoChars`, x52 to the elapsed time at x180, asserted in
`ui_home.cpp`). If value + suffix would pass 16, the value is cut after its voltage (`3.3-21V lim100W`, `5-11V lim27W`), so the
suffix always fits and the limit is always visible. Other protocols, idle and stale rows carry no suffix. Render: `mock_pdlimit_home.png`.

### 7.10 K2 page (Settings, Display, Home boxes, USB, QR codes, Memory, System)

The K2 place is one list of 43 rows (44 with `K2_NET`) under the identity section,
with dim section headings (`section_before`): settings, `Display`, `Home boxes`, `USB`, `QR codes`, `Memory`, `System`.
The Memory, Display, Autorotate, Home boxes, Diag and (2026-12-31) USB Link sub-pages are gone; their menu ids stay reserved and alias to their
first K2 row (`SettingsPage::alias_row`), so `k2_remote.py menu` / the web still land there.

- **Scan setup** (chevron, note `Level, sweep, AFC/FCP`) opens the charger test settings (7.10a). It is the first row because OK on the ring overlay enters
  the page at once, so a second OK must change no setting. (The page keeps its cursor until a reboot: after a visit OK acts on the row last used.)
  The USB toggles sit lower, because switching HID off ends the remote.
- **Wake port** (OK toggle; back from Scan setup 2026-12-31, it is about the port at idle, not about the test): the note is `Wakes a sleeping charger` when on,
  `Reset & re-read wakes it` when off (the action on Link > Charger).
- **USB**: `HID` (`Logs and remote`), `Network` (only with `K2_NET`), `WebUSB` (`Web and remote`), `On` / `Off` as the tail. OK flips the row and stores it; Network turns HID on and
  WebUSB off, WebUSB turns Network off, HID off turns Network off. While the stored choice differs from this boot's the note is `Replug to apply`. A refused flash write shows the toast `Flash error`.
- **QR codes**: `Boot info` (this boot's K2B1 record) and `Share log` (the newest log), OK `Share`. Nothing to share, or a run that owns the screen, answers with a toast.
- **Value editor** (kit, `RowSpec::tail_edit`, logic in `include/k2/ui/value_edit.hpp`): Smoothing,
  Long Back, Brightness, Dim after, Screen off after and Box 1-3. OK boxes the tail (1 px `kFocus` frame, `kTicket` fill,
  arrows). `-` / `+` step and apply live, clamped at the list ends (the dead key dims). OK or BACK leaves and
  keeps the shown value (one flash write on close). Long BACK leaves and goes on to its usual target. Strip: `Done`, `-`, `+`.
- Two-value settings (Rotate buttons) stay a plain OK toggle.
- **Autorotate: OK cycles** Auto, Fixed 0, 90, 180, 270 and wraps, applied and stored at once (strip `Toggle`; -/+ move the
  cursor). It has no editor: a live -/+ step under Rotate buttons swapped the keys at 180, so the next + stepped back (2026-12-05).
- `Reset boxes` arms (`RESET?` tail on a caution tint), a second OK restores the defaults, any other key or the confirm
  window disarms. `Scrub storage` is an action row with a result toast (`Storage clean`, `Scrubbed N block(s)`, `Scrub failed`).
- Memory rows show compact values (`memstat::row_short`, at most 13 chars) in the level colour; FS free opens the store
  note when low. System rows (USB state, resets, ISRs, log sent / dropped, FUSB302 with `no answer` / `VCONN trip` /
  `chip hot` in red, RX, poll gap, meter, model) are read-only.

Renders (`test_ui_mockup`): `settings`, `settings_ct`, `k2_autorotate`, `settings_longback`,
`k2_display`, `k2_brightness_edit`, `k2_screenoff_edit`, `k2_homeboxes`, `k2_box1_edit`, `k2_reset_armed`, `k2_memory_low`,
`k2_scrub`, `diag`, `diag_vconn_ocp`, `diag_chip_hot`, `k2_system_end`, `usblink`, `usblink_replug`, `k2_wake_{off,on}`, `k2_bootinfo`, `k2_sharelog`.
The ring overlay: `ringaimNN_<page>`, `ringaim_blocked`.

| diverges | proposal |
|---|---|
| `ON` / `OFF` tails | A user decision (`UI_DESIGN.md` 3.3). Keep |

### 7.10a Charger test settings (`CtSettingsPage`, masthead `SETUP`; the charger test's own masthead is `SCAN`, user 2026-12-19)

Lab (user 2026-12-05). One page, two entries: the K2 page's `Scan setup` row and the Depth
row of the charger test's Review. It is a menu (`Menu::CtSettings`, remote page `ctsettings`, `settings/ctsettings`) pushed over
the opener, so BACK returns to the row that opened it. By name (remote) it opens over the K2 page on its Scan setup row.

- One-line rows, no notes (`RowList::init_rows`): `Test level` (Light / Medium / Deep) and `Sweep step` (100mV / 200mV /
  20mV, default 100mV) are value editors (7.10); `Huawei/Samsung` is an OK toggle (`On` green).
- `Then PD Spec` is gone (user decision 2026-12-19): the two tests run alone. Sweep step now sets the Deep UFCS and SCP sweeps.
  The Phone step is gone too (user decision 2026-12-19; its 20mV windows were PPS only): a stored Phone reads as 100mV, and the
  remote refuses it.
- Under them sits the help window (5.19): `<Setting>: <value>` in `kFocus`, then 2-4 lines on what the shown value does. It follows
  the cursor and the open editor's value.
- Strip: `Back` / `Up` / `Dn`, OK `Set` (value rows, as on the K2 page) or `Toggle`; editor `Done` / `-` / `+`, the dead key dim.

Renders (`test_ui_mockup`): `settings_ct`, `ctset_level`, `ctset_level_{light,medium,deep}_edit`, `ctset_sweep`,
`ctset_sweep_{100,200,20}_edit`, `ctset_spec_{deeponly,deeponly_toast,off,on}`, `ctset_units_{off,on}`, `ct_setup` (the Tests list).

### 7.11 Diag and PD diagnosis

The PD diagnosis is the Log place since Fieldbook (0.4); Diag is the K2 page's System section since 2026-12-05 (7.10).

Renders: `mock_diag.png`, `mock_diagnosis_case1.png`, `mock_diagnosis_case1_r3.png`, `mock_diagnosis_empty.png`,
`mock_place_log.png`, `mock_place_log_case1.png`, `mock_place_log_ramp.png`.

| page | diverges | proposal |
|---|---|---|
| PD diagnosis | one row uses an icon among verdict markers (`Data lanes`) | Give it a verdict too, or the dash |
| PD diagnosis | everything else | It is the Steps list. No change |

### 7.12 Black Box (page removed 2026-12-12), Report cards, Cable library

No current render. From the 2026-11-08 renders.

| page | diverges | proposal |
|---|---|---|
| Black Box | the footer in the old render is cut (`3 captures. Idle, not sa...`) | Check it against the gate; reword to 27 characters |
| Black Box timeline | a colour-coded message log in upper case and many colours | Done (dense, 2026-12-04): two font-12 head lines (trigger, #id, span and messages; the group key), a 24 px VBUS strip, 14 px dense rows: the time since the previous event right-aligned in 8 cells, the event at x60 (`RX SrcCap` white, `TX Request` `kFocus`, events red); +/- walk a focus |
| Black Box list | | Dense (2026-12-04): group headings (key and vendor, `xN`), one line per capture (Verdict marker, trigger, `#id span`, age `<1m`/`46m`/`2h`/`3d` or `REC`), the empty state as a heading row, `Live link` last. Link: dense key/value rows |
| Report cards | `Back/Del` on BACK | Done (2026-11-29): BACK reads `Back`; Delete is an ActionCell on the stop past the open card's last row, under the Compat row (OK arms, OK confirms, any other key disarms) |
| Report cards, open card | was a list of protocol rows | Done: the Results grid (section 5.10, "Report card") |
| Cable library | RowList with chevrons, then a table over the Compat and Delete rows | Done (2026-12-31), 0.2 |

### 7.13 Decisions (user, 2026-11-12)

Scope: every interactive page takes the unified design; the read-only instrument pages (Home, Detail) keep theirs.

1. **Stop key: BACK reads `Stop`** on every page while a run is in flight (charger test, twins proof, Loop probe, PD
   trigger, FC trigger). OK is free: `View` where there is something to open, otherwise blank. BACK stops first; a
   second BACK leaves.
2. **Tables: one named dense variant.** The kit table stays 26 px with font-16 keys; 16 px font-12 rows
   (`kit::kDenseRowH`, lists 5.4a) are the dense variant, chosen per page on purpose (Log; the Black Box until its page went, 2026-12-12).
3. **Tools, blocked rows: option A.** The name dims, the tail word lower case in `kDim`; only the footer
   carries the red.
4. **Who's attached tabs: option B.** The active tab is filled `kFocusT`, so it reads as focus, not progress.
5. **Who's attached is split into three tools** (later the same day; the tabbed page did not work well). Tools lists
   `Charger ID`, `Cable read` and `Sink ID` (renamed from `Device ID`, 2026-11-29). Each is `ConnectionPage` locked to one tab (`lock()`):
   - It has no tab strip, and rows start at `kBodyY`. Plus/Minus never switch the tab.
   - OK runs the tool's own action (`Refresh`, `Read`, `Ask`). The other actions are plain rows under the result
     (RowList look: label at x10, focus `kFocusT` + 3 px bar), walked with Up/Dn. Up past the first row returns to the
     tool's action. The list scrolls by whole rows.
   - A greyed action row names its reason in the footer while focused. The tool's own action gives its reason only on OK (the footer would
     repeat the band).
   - Long OK still shares (QR).

   `K2_WHOS_ATTACHED=1` brings the tabbed page back behind the three rows. The host tests build with it and switch the
   single tools on with `Ui::set_single_tools`.
   Rows stay 20 px in the single tools too (user, 2026-11-12): nine results and one action row show before scrolling.

## 8 Code against renders, labs and the old skill

| item | code (wins) | other source |
|---|---|---|
| TopBar title | font 12 at x4, y4 | the lab and the skill said font 16 |
| Progress rule | y20..21 | the lab drew it at y21..22 |
| Row hairline | top line of the row | the lab drew it on the bottom line |
| Strip | 16 px thick | the skill said 20 px |
| Review keys | Tests, Depth, **Spoof** (these open their lists), Peak, Power | the skill said Cable |
| Cable warning | band `Cable connected`; choices `Start anyway`, `Start, skip spoof`; BACK cancels. A pulsing USB-A port (pattern `usb-a-sink-probe-pulse`) with a spoof chosen: band `USB-A port`, lines `USB-A has no e-marker.` / `The spoof won't apply.`, footer `Skip spoof on USB-A`, same choices, the cursor opens on `Start, skip spoof` (2026-12-18, rendered in 4 rotations) | the skill said `Cable on plug` and a `Cancel` row |
| List warning | stage `ListWarn` (Charger test and PD Spec, same layout as Cable warning): band `List changed`, two font-12 lines (power now against the card's last run; the changed PDO with the most power, `20V 3A -> 20V 2.25A`, plus `+N`), choices `Start anyway`, `Cancel` (a remote START confirms it too); toast `Other port in use?`; BACK cancels and gives Rd back; reached after the caps arrive, when the charger has a card (its id decoded, or a stored list of the same voltage shape: no id needed) (2026-11-29, `k2/card-lists`; worst text rendered in 4 rotations) | new |
| Card NOTES rows | only Xiaomi (a card without steps), Firmware and Cable (user, 2026-12-10: the Handover, QC, OPPO, SCP and Lists rows are gone; a handover fault, reboot or dark charger is the head's kError line); the list row, auto-name and T/S icons show the lead list | new |
| Step detail rows | Target, Measured, Window or Reached, Reason, Header or Mode (a `Revision` row, caution ink, `3.1 < AVS 3.2`, when the answer is under the offer), Scope | the skill listed a `Settled` row |
| Results best line | no `Best:` word; the PD version leads: `PD3.0  PPS 11V 5A  Mi 55W` | the skill said `Best: ...` |
| VerdictCell lead | 12 x 12 marker; 14 x 14 and 20 x 20 in two places | the skill said 22 x 22 |
| AlertBand | 36 px | the skill said about 34..40 |
| Stop while running | BACK reads `Stop` everywhere (decision 7.13.1; the charger test changes) | the code had OK reads `Stop` on the charger test |
| Landscape renders | positions are mapped 224 x 240 to 240 x 224 | measure from code, not from a landscape png |
| Tinted footer in landscape | the fill covers 224 of 240 px | a defect, section 7.2 |

## 9 Device twins

The first page built from this document. The user decided the design. A gap is filled with the system's rule and
marked **(system default)**.

Flow: Tools, Sink library (list, masthead `SINK LIB`), OK on a twin, twin detail.

### 9.1 List

Title `Device twins` with the phone icon. Kit RowList at y24. One row per twin, then `Learn from device` (focused note
`Best inline: K2 on a charger`; the Sink tab's `Save as twin` row has the same note).

As shipped (user, 2026-12-23), the list marker tells the grade by shape and colour, with the Spleen symbols: a green dot
(full), an amber diamond (partial), a red ring (poor). The offer in use on the Trigger list wears the green dot. The
marker and ink rows below are the first concept.

```
y0   +--------------------------------------------------------+
     | [i] Device twins        | PAS        > 5.00V x 0.00A   |  TopBar
y20  +--------------------------------------------------------+  hairline
y24  |= [#] Google Pixel 9                                    |  focused row, 40 px
     |=     gets 33 W, device max                             |  note, font 12 dim, y48
y64  |  [ ] Lenovo ThinkPad X1 Carbon                         |  26 px
y90  |  [=] OnePlus 15                                        |
y116 |  [=] Samsung Galaxy S24 Ultra                          |
y142 |  [v] Apple 140W                                        |  proved on this charger
y168 |  (c) Learn from device                                 |  chip icon
     |                                                        |
y222 | PD 20V3A: 2 of 5 full                                  |  Footer, Info
y239 +--------------------------------------------------------+
       [#] solid   [=] half-filled   [ ] hollow   [v] VerdictCell pass   = focus bar
```

| part | spec |
|---|---|
| Name | font 16 at x28, `kText`, `data = true` (`fit_data`). No tail and no second column, so the name runs to the scroll lane: 24 characters, the longest the library stores. It is never cut |
| Marker | 12 x 12 at x8, y+7. Codes the prediction for the charger on the port by shape |
| Solid square | full power: `present::is_full()` |
| Half-filled | limited: 1 px frame, the lower six rows solid **(system default: the lower half, like a level)** |
| Hollow | 5 V only: `Kind::FiveV`. Tested before "full" |
| Marker ink | `kText` in every state **(system default: a prediction is neutral; cyan stays the pick colour, amber and red stay verdicts)** |
| No contract | a dim 2 px dash **(system default: the None glyph)** |
| No charger | no marker; note `no charger to predict from` **(system default)** |
| After a live proof on this charger | a kit VerdictCell: pass (`kOkT`, check), fail (`kError`, cross), stopped and skipped (dim dash); the note names the reason |
| Another sink proved on the same attach | each row keeps its own verdict (2026-12-24) |
| Another charger attached | the proofs no longer apply; markers return to shapes (`live::Runner::attach_now`) |
| Kit change | one new marker, `Marker::Level` with state 0 hollow, 1 half, 2 solid. Every state rewrites the 12 x 12 box |

Focused row, 40 px, note in font 12 `kDim` at x28:

| state | note |
|---|---|
| full | `gets 33 W, device max` |
| limited | `gets 36 of 55 W, cable` or `gets 36 of 55 W, charger` |
| 5 V only | `5 V only, device`, `5 V only, charger`, `5 V only, cable` |
| no contract | `no contract, charger` **(system default)** |
| no charger | `no charger to predict from` |
| proved | `proved 36 W` |
| refused | `charger refused 12V` |
| other failures **(system default)** | `no PS_RDY at 12V`, `out of band 7.4V`, `charger sent no caps`, `charger reset at 12V`, `unsafe VBUS, stopped` |
| stopped **(system default)** | `stopped` |
| Learn row | none (no explainer notes, 2026-11-29) |

The longest note, `gets 100 of 240 W, charger`, is 26 characters; the box holds 31.

Footer, Info tone:

| state | footer |
|---|---|
| charger on the port | `<top offer>: <full> of <n> full`, for example `PD 20V3A: 2 of 5 full` |
| no charger | `No charger. No predictions` |
| no charger list, a device inline | the list gets a last row `Ask charger again` (rotate icon, no note, OK label `Ask`). Armed: `Resets the link. Confirm` (Caution); sent: `Asking the charger again`; then for 2.5 s `Charger offered again` (Ok) or `Charger did not offer` / `Reset not sent` / `Tool or test running` (Caution) |
| empty library | `No twin yet. Learn one` |
| learning | `Reading the device`, then for 2.5 s `Twin learned`, `Twin updated`, `Already known`, `Plug a device in alone`, `Device did not answer`, `Library full` |
| learning inline (a device behind its charger) | armed: `Resets the link. Confirm` (Caution, OK label `Confirm`); running: `Resetting the link` / `Asking the device` (Back label `Stop`); then for 2.5 s `Twin learned`, `Learned. Contract changed` (Caution), `Device did not answer`, `Stopped. Link reset`; refusals `Tool or test running`, `K2 holds the contract`, `K2 runs on this VBUS` |
| nothing to ask (VBUS dark, no charger listing, no device alone) | `No power. Add a charger` (Caution, 2.5 s) |

- The top offer uses the protocol row format of section 6.4.
- It is the charger's highest-power fixed or EPR level **(system default: a range row such as
  `PPS 3.3-21V 5A: 10 of 12 full` is 29 characters and would be cut; the worst fixed case,
  `PD 20V3.25A: 12 of 12 full`, is 26)**.
- `full` counts the solid markers.

Strip: `Back`, `Up`, `Open` (a twin) or `Learn` (the last row), `Dn`.

### 9.2 Detail

```
y0   +--------------------------------------------------------+
     | Twin                    | PAS        > 5.00V x 0.00A   |  TopBar
y20  +--------------------------------------------------------+
y24  | Source                                  OnePlus 15     |  header: dim "Source" left, the name right (font 16)
y44  | gets 36W                   |             wants 55W     |  font 24 values, font 12 words, grade ink
y70  | ###########################+#########..............    |  bar, 3 px, x6..217; the hairline runs under it
y76  | 12V3A                      |       limit: cable        |  font 16, limit font 12 dim
y96  +========================================================+  2 px rule
y100 | 5 9 15 20V                 |         5V 9V 12V         |  facts: charger left (fixed voltages; over the column a span "5-48V 144W", never a current), device right (20 px rows)
y120 | PPS 5-21V 3A               |      PPS 3.3-11V 5A       |  only when either side lists a range
y140 +--------------------------------------------------------+
     |= Prove live                                            |  RowList, focused row
     |=   asks the charger for 12V3A                          |
y222 | Basis: its sink caps                                   |  Footer, Info
y239 +--------------------------------------------------------+
```

**Since 2026-12-15 (UI slim, user):** the block above is one KvTable of font-16 rows on the 20 px InfoBlock pitch, keys at x6 and values from x66 (17 cells): `Source` (the name), `Gets` / `Asked` / `Proved` (watts in grade ink, then the level in unit colours), `Wants` / `Draws`, `Limit` (none, device, charger, cable), `Charger` and `Device` (their fixed levels, then the range row when either side has one). The 24 px values, the bar and the split are gone; the action RowList follows the rows and they scroll off as before. The split paragraphs below describe the old block.

**The split.** Under the header the block has two sides and one 1 px `kRule` hairline at x104 between them, from the
gets line down through the bar (the bar crosses it) and the contract line to the end of the facts rows. Everything
left of the hairline is the charger's (the header word `Source`), everything right of it is the device's (the header
carries its name):

| side | content |
|---|---|
| left, left-aligned from x6 (room x6..100) | `gets`, the contract `12V3A`, the offer: fixed span `5-20V 3A`, then `PPS 5-21V 3A` |
| right, right-aligned to x218 (room x110..218) | `wants`, the limit text, the device's fixed levels `5V 9V 12V`, then its range row: `PPS 3.3-11V 5A`, else a variable `var 5-20V 3.2A` or battery `bat 5-20V 60W` |

- There are no tags in the facts rows: the header is the tag. A pair of cells in one row takes font 16 when both fit
  their halves (11 and 13 characters), else both drop to font 12, so a row never mixes sizes.
- The limit text is one of `full power`, `limit: device`, `limit: charger`, `limit: cable` (at most 14 characters,
  84 px at font 12), right-aligned to the right edge (x202 in the 208 px body): it starts at x118 or later, at least
  15 px clear of the hairline at x102 in every rotation (`static_assert` in `ui_twin.cpp`, 4 px minimum). The cable
  amps stay on the contract line.
- Header: the name takes font 16 right-aligned; one that does not fit beside `Source` drops to font 12 on the same
  baseline (24 characters fit at font 12), then `fit_data`.

Gets and wants block:

| y | part | spec |
|---|---|---|
| 44..69 | gets | word `gets` (`proved` after a live proof) font 12 `kDim` at x6, on the value's baseline. Value font 24 at x6 + word + 4: the watts, packed `36W` |
| 44..69 | wants | value font 24 right-aligned to x218. Word `wants` font 12 `kDim`, right-aligned 4 px left of the value |
| 70..75 | bar | 3 px at y71, x6, 212 px. Track `kRule` = what it wants. Fill = what it gets, in the grade ink. Kit ProgressBar with a fill colour argument **(system default: the kit bar's span and height)** |
| 76..95 | contract | font 16 at x6: volts in `kVolt`, amps in `kAmp`: `12V3A` |
| 76..95 | limit | font 12 `kDim`, right-aligned to x218, top y81: `limit: cable`, `limit: device`, `limit: charger`, `full power` |
| 96..99 | rule | 2 px `kRule` |

**Grade ink.** Both numbers (`gets` and `wants`) and the bar fill take one colour, the grade of the prediction
(`twin::grade`, `predict.hpp`): the power it gets (`out.mw`) against the power it wants (`twin::want_mw`):

| grade | rule | ink |
|---|---|---|
| Full | gets at least 100 % of wants | `kOk` |
| Partial | gets at least 60 % | `kCaution` |
| Poor | below 60 %, or no contract | `kError` |

- The grade uses the power ratio only, whatever the kind: a 5 V device that gets its 15 W is Full (green); a charger that falls back
  to 5 V for a 55 W device is Poor by the ratio (27 %). Only `Kind::None` (no contract) is Poor without a ratio.
- With no prediction yet (no charger on the plug), a dim `gets none` and a neutral `kText` `wants` show, never red.
- The grade is a second cue: the contract, the limit text and the list note say the same in words.
- While a proof runs, these lines hold still (section 9.4). The grade repaints once, when it ends.
- Both values at font 24 fit their halves: `proved 100W` ends at x94 (the hairline is at x104) and `wants 240W` starts at
  x136 **(system default: the words are font-12 labels, the values font 24, because a close-up primary value is at
  least 24 px)**.
- No charger: a dim `gets none`, an empty bar, contract a dim `no charger`, no limit text (user decision 2.9/2.10: an
  empty field is a dim word, never `--`). A charger on the plug that has not offered: contract a dim `not offered`. A listing the
  policy finds nothing in: a dim `no contract`. No sink PDOs and no live draw: a dim `draws none`.
- A device as the source (a dual-role phone alone powering the K2: PDO1 sets Dual-Role Power and USB Communications,
  not inline; `pd::source_is_device`): its 5 V is no charger's offer, so nothing is predicted (`twin_hw::predict`
  returns false, the list and shell `twin predict` too). The page shows `gets none` dim, `wants` neutral, an empty bar, no grade,
  contract a dim `no charger`, no limit text, the left fixed cell a dim `none`, and Prove live dim with the note
  `no charger. Device is source`. A power bank (DRP without USB data) stays a charger.

Facts rows (20 px, from y100): one or two rows. USB is not shown on the K2 (the detection is unreliable, user
2026-11-26); the shell keeps it (`twin show`, `twin usb`).

| row | charger (left) | device (right) |
|---|---|---|
| fixed levels | `5-20V 3A` | `5V 9V 12V` |
| range, only when either side lists one | `PPS 5-21V 3A` | `PPS 3.3-11V 5A`, else `var 5-20V 3.2A` / `bat 5-20V 60W` |

- No charger, or a device as the source: the left fixed cell is a dim `none`; a device with no fixed level, a dim `none` right.
- The action list starts at y120 or y140 for one or two rows.

Action rows: a kit RowList right under the last facts row.

| row | note on focus | strip verb | marker |
|---|---|---|---|
| `Details` | none | `Open` | chevron; opens 9.10 |
| `Prove live` | `asks the charger for 12V 3A` | `Run` | none; a VerdictCell after a proof |
| `Re-learn from device` | `Best inline: K2 on a charger` | `Learn` | none |
| `Delete twin` | none | `Delete` | none |

- The detail opens on `Prove live`; `Details` sits above it. The list starts at y120 or y140 for one or two facts rows.
  It shows the rows that fit (the page also
  scrolls whole lines off the top so the focused action fits);
  the kit thumb appears when rows are hidden **(system default: a RowList windows and scrolls; section 9.8,
  question 2)**.
- `Prove live` with nothing to prove (no charger, or 5 V only) is in `kDim` and OK answers in the footer:
  `No charger to run against` **(system default)**.
- Rename stays off the device.

Footer, Info tone **(system default)**: the basis of the prediction. `Basis: its sink caps`, or
`Basis: its sniffed Request` when the prediction comes from a Request seen on the wire. With no charger:
`No charger. No predictions`.

Strip: `Back`, `Up`, the row's verb, `Dn`.

TopBar: `Twin`. The name sits in the first body line, right of the `Source` word (see 9.8, question 1); a longer name is
fitted with `fit_data` **(system default)**.

### 9.3 Prove live: armed

First OK on `Prove live` asks the runner without the confirm. A refusal shows in the footer for 2.5 s
(`Tool or test running`, `Device inline. Unplug it`, `Power monitor not ready`, `No charger to run against`).
Otherwise the row arms, as the charger test's START does.

```
y150 | USB   2.0 480M                                         |
y170 +########################################################+  ActionCell, armed
     |#                      PROVE?                          #|  kCaution fill, black font 24
     |#                    closes in 5s                      #|  font 12
     |#===========================================           #|  4 px black bar, drains left
y220 +--------------------------------------------------------+
y222 | Asks the charger for 12V                               |  Footer, Caution
```

| part | spec |
|---|---|
| Cell | the kit ActionCell, armed state. It takes the action list's box: y = list top, height = 220 - list top (90, 70 or 50 px). The 50 px case still holds the word, the line and the bar |
| Window | 5 s (`Ui::kConfirmWindowMs`) |
| Footer | Caution: `Asks the charger for 12V` (the contract's volts) |
| Strip | `Back`, blank, `Confirm`, blank |
| Disarm | any other key, or the window running out. The list returns with `Prove live` focused |

### 9.4 Proving

```
y170 | ------------------------------------.................. |  timeout bar, 2 px
y174 | Asked 12V 3A                                           |  InfoBlock
y194 | VBUS  11.98V                                           |  live, kVolt
y222 | Live proof running                                     |  Footer, Info
```

| part | spec |
|---|---|
| Box | the action list's box. The gets block and the InfoBlock stay |
| Timeout bar | 2 px at the list top, `kDim` on `kRule`, drains over the proof's time limit **(system default: the Waiting bar)** |
| Rows | InfoBlock at list top + 4: `Asked` the request, `VBUS` the live reading in `kVolt`, at most 4 updates a second **(system default)** |
| Footer | Info: `Live proof running` |
| Strip | BACK reads `Stop`; the other three are blank (today's behaviour; section 7.2 lists the choice) |
| BACK | stops the proof and asks 5 V back. Footer for 2.5 s: `Stopped. 5 V back` |
| Leaving the page | stops a proof this page started |

### 9.5 Proved

```
y24  | proved 36 W                                wants 55 W  |  word changes from "gets"
...
y170 |= [v] Prove live                                        |  VerdictCell pass
     |=     proved 36 W at 12.0V                              |
y222 | Proved 36 W at 12.0V                                   |  Footer, Ok
```

| outcome | block word | `Prove live` marker | row note | footer |
|---|---|---|---|---|
| granted | `proved` | pass | `proved 36 W at 12.0V` | Ok: `Proved 36 W at 12.0V` |
| refused | `gets` | fail | `charger refused 12V` | Error: `Charger refused 12V` |
| other failure | `gets` | fail | the list note of 9.1 | Error: the same words, capital first |
| stopped | `gets` | stopped (dim dash) | `stopped` | Info: `Stopped. 5 V back` |
| skipped (nothing was asked) | `gets` | skip (dim dash) | `skipped, nothing usable` / `over monitor limit` / `request not built` / `twin unreadable` | none |

- The measured volts in the note and footer are **(system default)**; the list note stays the decided
  `proved 36 W`.
- The result holds on the attach the run ended on, whatever page is up; the runner owns that for the page, the list and `twin status` /
  `twin result`. An offer the charger adds, or its power claim read again, on the same attach moves the prediction and keeps the result.
  A detach ends it. When the K2 itself gave back the Rd of a charger it woke, the result stays until a charger lists on another attach. Back on the list, the twin's marker is the VerdictCell.
- `Proved` and the notes show the level the run asked for, which can differ from the prediction on a longer list.

### 9.6 Delete twin: confirm

```
y170 +########################################################+
     |#                      DELETE?                         #|
     |#                    closes in 5s                      #|
     |#===========================================           #|
y222 | Deletes this twin for good                             |  Footer, Caution
```

| part | spec |
|---|---|
| Cell | the armed ActionCell of 9.3, same box, same 5 s window **(system default: one confirm look for every armed action)** |
| Footer | Caution: `Deletes this twin for good` |
| Strip | `Back`, blank, `Confirm`, blank |
| Second OK | deletes, returns to the list, footer for 2.5 s: `Twin deleted` |
| Any other key | disarms |

### 9.7 Re-learn and auto-name

Re-learn from device **(system default: no confirm; it reads and never asks for power)**:

| step | screen |
|---|---|
| OK | footer `Reading the device`; BACK reads `Stop` |
| read done, same device | footer for 2.5 s, Ok: `Twin updated`, or Info: `Already known` |
| a dual-role device learned alone (a power bank) | Caution: `Saved. Best done inline` (here and on Sink `Save as twin`; the Learn rows' note says the same) |
| another device answered | the twin is kept. Caution: `Other device: twin kept` |
| nothing alone on the K2 | Caution: `Plug a device in alone` |
| no answer | Caution: `Device did not answer` |

Auto-name for a new twin (decided): vendor plus the most watts it wants, then ` 2`, ` 3` on repeats.

| case | name |
|---|---|
| vendor and sink levels known | `Google 33W` |
| a second one with the same name | `Google 33W 2` |
| vendor not in the name table | `VID 1234 33W` **(system default: today's fallback plus the watts)** |
| no vendor ID | `Device 33W` **(system default)** |
| no sink levels read | the vendor alone: `Google` **(system default)** |
| longer than 24 characters | the vendor part is shortened; the watts and the suffix stay **(system default)** |

### 9.8 Decisions on the open questions (user, 2026-11-12)

These override the defaults above where they differ.

1. **Long names.** The TopBar on the detail reads `Twin`. The full name is the first body row, font 16 at x6
   (`fit_data`, never cut at 24 characters). Every block below moves down by that row.
2. **Actions.** The whole detail page scrolls (PLUS/MINUS walk the action rows, the page follows the focus);
   the info stays above the actions.
3. **Units are packed everywhere on the twins pages**, as in the protocol rows: `gets 36W`, `wants 55W`,
   `12V3A`, `5V only, device`, `proved 36W`, `limit: cable 3A`.
4. **Marker ink.** Solid (full) in `kText`; half-filled (limited) and hollow (5 V only) in `kCaution`, a second
   cue next to the shape.

### 9.9 Wake on prove (user, 2026-11-12)

`Prove live` (page) and `twin run ... confirm` (shell, remote) work against a charger that has not offered yet. The
run presents Rd itself, wakes the charger, reads its caps at 5 V, predicts, then proves as before. Opening the page
or arming presents nothing: Rd goes on only at the confirm.

| when | what |
|---|---|
| Wakeable | a charger waits on the plug (`WaitKind::ChargerWaiting`), or VBUS is up (1 V or more) with no caps; never a device inline, never a `DualRolePort` (a phone toggling its Rp). Anything else keeps `No charger to run against` |
| Before the confirm | list footer, detail footer and the list note read `Charger has not offered` / `charger has not offered`; the Prove row is not dimmed and its note reads `wakes the charger first`; armed, the footer reads `Wakes the charger. Confirm` |
| Waking | footer `Waking charger`, note `waking the charger`, proof box `Step` / `Waking charger` (nothing is asked of the charger yet); `Back` reads `Stop` |
| Caps arrive | the runner takes the charger's 5 V contract (never more before the proof), the page repredicts and the proof runs as in 9.4 |
| No offer | after 8 s (`kWakeMs`) the slot is `NoCaps`, the run ends with reason `no offer`, Rd goes back at once, footer `Charger did not offer` (Caution) |
| `Back` while waking | the wake ends, Rd goes back, footer `Stopped. Charger released` |
| Rd afterwards | the page keeps the woken Rd after a finished proof (without it the caps vanish and the verdicts would hide) and gives it back in `leave()`; a run the shell started releases it at its end |

All footers are 27 characters at most and checked by `static_assert`; none names a key.

### 9.10 Details (read-only)

OK on `Details` opens a read-only kit RowList (rail title `TWIN`, no focus, `select(-1)`); PLUS / MINUS scroll it with
the kit thumb, BACK returns to the detail with `Details` focused. Rows come from `twin_rows::row` (`src/ui/twin_rows.cpp`,
`test_twin_rows`): key dim at x28, value right-aligned (at most 14 characters, key plus value at most 20 at font 16).
Sections are split by 2 px rules:

| section | rows |
|---|---|
| name | the name (`fit_data`, external data) |
| how | `Learned` `inline asked` / `inline sniff` / `device alone`, as the learner stored it (record version 4), dim `not recorded` for an older record; `PD` `rev 3.1 v1.0`, else `rev 3.x` / `rev 2.0` / dim `not read` |
| identity | `VID:PID` `18D1:4EE7` (dim `not asked`), the vendor on a key-less row, `UFP` / `DFP` product types |
| sink caps | dim `Sink caps not asked` with none; `Needs more than 5V` (the PDOs themselves are the grid above); `PDP SPR 100W` from the twin's Sink_Capabilities_Extended, the Sink tab's PDP form (`twin_rows::put_skedb_pdp`) |
| Request | `Position 4, Fixed`, `Asked 20V 3.25A`, `Max` when it differs, `Against 20V 3.25A` |
| modes | `SVIDs FF01 8087`, `Mode SVID VDO` |

- The sink PDOs open the page as the charger results' ResultGrid (`twin_rows::grid_row`, `test_twin_rows`): label strip
  `PD` with the fixed levels five to a line (`5V 9V 15V` over a `3A` bracket per run of equal current), then a line per
  range kind (`PPS`, `AVS`, `Var`, `Bat`), two ranges to a line (`3.3-11V` over `5A`; AVS and Bat brackets in W), a 2 px
  rule above each kind. Every cell is `Noted` (the listed-not-measured look): a capability, never a pass/fail fill.
- One scroll index runs over the grid lines, then the rows: while it is inside the grid, the grid starts at that line and
  the rows follow under it; past it the rows own the body. The grid is never pinned (seven levels fill a landscape body).
- Options not taken: tinting the level a prediction or proof picks, outlining the Request's level. Request stays rows.
- Units wear the unit colours (`RowSpec::tail_units`, `kit::unit_run`); placeholders are dim words, never `--`.
- A value too long beside its key wraps to a key-less row (`twin_rows::wrap`): nothing is cut in any rotation
  (`test_ui_no_truncation` walk `twin-details`).
- No USB rows (unreliable, user 2026-11-26): the shell keeps them.

### 9.11 AVS and EPR twins (2026-12-21)

- **Details grid:** the EPR sink words (positions 8..11) are one more line labelled `EPR` under the others, a 2 px rule above:
  fixed levels as `28V` over `5A`, the EPR AVS APDO as `15-36V` over `140W` (`twin_rows::grid_row`, `test_twin_rows`). SPR
  AVS APDOs stay on the `AVS` line.
- **List and detail notes** (the focused row, `entry_note`): the programmable word before "up to": `AVS up to 45W, full`, `EPR AVS up to
  100 of 140W`, a fixed EPR level `gets 140W, full`. The note box holds 29 characters: past that the limiter goes and the watts
  stay (`EPR AVS up to 140W` for `... 140W, device max`). The web mirrors it (`K2Kit.twinNote`).
- **Prove live asks** (`kAskNote`/`kAskFoot`, width-checked): `asks for AVS up to 20V2.25A`, `asks EPR AVS up to ...`, `asks for EPR 28V5A`.
- **Note row** (detail page, `kCaution` ink) when the charger lists SPR AVS after PPS and the twin wants AVS: key `Note`, value
  `AVS after PPS` (28-character form `AVS after PPS: may be unused` for a note box). Reported by users, not verified on a device; no device
  names appear in any text. The prediction itself is unchanged.
- **Charger card:** a NOTES row `Order` with the cell `AVS after PPS` (an amber cell; it was Noted until 2026-12-23), toast
  `AVS after PPS: may be unused` in Caution tone; only when the card's ranges carry positions (older cards make no claim).
- Compat Pick text: `AVS `, `EPR AVS `, `EPR `, `PD `, `PPS ` before the level.

## 10 Twin-rail walkthrough

1. Start in `Home`: the single 224 x 240 content body keeps the button strip on the physical button edge.
2. Open Link, pick Charger, Cable or Sink and press `OK`. The opposite rail shows the place name; `Back` returns
   to the overview, then to the ring. Short `Back` in the ring is Home; `Long Back` goes to the
   Settings target.
3. Check the four rotations. The button rail and opposite telemetry rail must frame one body rectangle:
   208 x 240 in portrait and 240 x 208 in landscape.
4. Move list focus. A focused row opens to 40 px, carries its explanation in the note, and never truncates
   fixed copy.
5. Trigger an action. Routine facts remain inline; only a transient result, confirmation or error uses a
   bottom toast, which expires and restores the underlying body.
6. For capture QA, compare every strip with the live panel (`test_ui_capture` / `test_ui_rotation`) before
   taking hardware screenshots. Then check all rotations on the connected K2 and verify the heartbeat
   `stack_free`.
