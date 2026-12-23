# Device twin

The question: **will this charger charge my device, and how fast?** The K2 learns a device once and keeps it as a *twin*. On any charger it then

1. **predicts**, per twin, the contract that device would get (volts, amps, watts, fixed, PPS, SPR AVS, EPR fixed or EPR AVS) and what limits it (the device, the charger or the cable). Nothing is transmitted.
2. **proves it live**, on request: answers the charger as the twin (its sink capabilities), sends the Request the prediction chose, checks Accept, PS_RDY and VBUS in band, holds about one second and releases to 5 V.

The output is one screen (Tools > Device twins), one shell block and one JSON.

Updated 2026-12-13: prose pass. 2026-12-21: SPR AVS, EPR fixed and EPR AVS levels, record v5, the AVS-after-PPS caution, the two-K2 rig; made-up twins (`twin import`, `tools/twin_make.py`) for the rig.

Status: built and host-tested (`tests/test_twin_*.cpp`, `tests/test_ui_twin.cpp`, `tests/test_twin_proto.py`). **Not yet run on hardware**; section 10 is the plan.

## 1. Where the code is

| Layer | Files | Notes |
| :--- | :--- | :--- |
| Profile and prediction (pure) | `include/k2/twin/twin.hpp`, `predict.hpp` | `predict(Twin, SourceCaps, Facts) -> Outcome` |
| Library record and learning (pure) | `library.hpp`, `learn.hpp`, `usbdata.hpp`, `present.hpp` | record codec, merge rules, USB-data decoders, the one-line texts |
| Live proof (pure state machine) | `live.hpp` | `Runner` over an `Env` seam, host-tested with a fake `Env` |
| Hardware glue | `include/k2/twin/twin_hw.hpp`, `src/twin/twin_hw.cpp` | flash library via `k2::storage`, Identify, sniff and inline-interrogation learning, the live proof over `fusb302` |
| Inline interrogation (pure sequencer) | `include/k2/pd/pd_interrogate.hpp`, `src/pd/pd_interrogate.cpp` | reset, sniff, ask, reset; driven by `fusb302::interrogate_*` (section 9) |
| Remote | `wire.hpp`, `Cmd::Twin = 0x63` | ops List 0, Get 1, Predict 2, Learn 3, Rename 4, Delete 5, Run 6, Status 7, Result 8, Usb 9, Cancel 10, Inline 11, Import 12 (`K2_TWIN_IMPORT=1` builds only) |
| Shell | `twin list \| status \| cancel \| predict \| run \| learn \| rename \| delete` | `src/core/shell.cpp`, `src/core/shell_hw.cpp` |
| Host tool | `tools/k2_remote.py twin ...`, `tools/twin_proto.py`, `tools/twin_make.py` | `show`, `usb`, `export` are host-side views of the same records; `twin_make.py` writes a made-up record (section 5, "Made-up twins") |
| Screen | `src/ui/ui_twin.cpp`, `include/k2/ui/ui_twin.hpp` | Tools > Device twins |

## 2. The prediction policy

The rules as built (`predict.hpp`, pinned by `tests/test_twin_predict.cpp`, one test per rule):

1. A fixed offer needs a sink fixed PDO **at the same voltage**, or a sink **Variable** or **Battery** PDO whose voltage range contains it.
   - A laptop that lists a 5 V level and a 5-20 V 3.25 A Variable entry takes a 20 V level.
   - A Battery entry gives the current as its power over the level's voltage.
   - A PPS range and the sniffed Request both count toward **what the device wants**. That laptop wants 65 W, not 15 W, and against a 20 V 3 A charger gets 60 W of 65 W.
   - Variable and Battery entries on the *charger's* side are not modelled.
2. The current is `min(what the source offers after the cable, what the sink PDO says)`.
3. A PPS offer needs a sink PPS range that overlaps; the voltage is the top of the overlap.
   - **3b.** An AVS offer (SPR AVS 9-15/20 V, EPR AVS 15-48 V) is usable against a sink AVS PDO of the **same class** (SPR with SPR, EPR with EPR) whose range overlaps. The voltage is the top of the overlap; the current is the smaller of the source's and the twin's at that voltage (SPR: the APDO's 15 V or 20 V field; EPR: PDP over the voltage, at most 5 A). A fixed level above 20 V (EPR fixed) takes the twin's EPR fixed word of the same voltage.
   - **3c.** An EPR level needs all of: the charger lists it (its EPR source list), the twin has the matching EPR sink word, and a cable known to carry it (cable rating above 20 V). An unknown cable never gets EPR; a 20 V cable refuses it. A PPS range above 20 V (21 V) is still SPR. A sniffed EPR Request (rule 7) obeys the same cable rule.
4. **Kind first, then power.**
   - A programmable level above 5 V (PPS, SPR AVS or EPR AVS) beats every fixed level whatever the power. A device that lists a PPS or AVS range takes it (direct charge). So an offer that overlaps the twin's range wins even against a fixed level of more watts (the OnePlus 15 on a 3 A charger with PPS 5-11 V is PPS, not 12 V 3 A). Fixed and EPR fixed levels rank together.
   - Inside a group, the highest power wins, then the higher voltage, then the lower position. PPS against AVS is settled by power alone, never by a kind order: the twin declared both, the charger can only serve what it lists, and an AVS range runs higher, so it carries more watts. The learned preference (rule 11) overrides this.
   - A PPS range that tops out at 5 V is no step up and ranks with the 5 V level.
   - A PPS answer is a **range**, not an operating point. It reads "PPS up to 33W" (the top of the overlap), because the device picks its own voltage inside it (a direct-charge phone runs near 8-9 V).
   - The live proof asks for that top, which is always inside the charger's APDO and the twin's range.
5. A sink whose PDO1 carries the **Higher Capability** bit and whose own PDO1 is 5 V gets `FiveV` with *mismatch*: the K2 never claims more than the device announced it can take.
6. **None** when the source caps are invalid, the twin has no sink PDOs (and no sniffed Request), or PDO1 is not 5 V.
7. A **sniffed Request** (what the device itself asked for on a real charger) wins over rules 4, 5 and 11 when the same shape (same kind and voltage) exists on this charger.
8. Never above what the charger advertises. A cable that clips the current gives `Limiter::Cable`. The monitor ceiling (INA226 reads up to 36 V) is the live runner's business, not the prediction's: it is a `Skipped` verdict, never a changed prediction.
9. **Mismatch** is set when the source current after the cable is below the twin's need, or by rule 5.
10. **Limiter**:
    - The device gets what it needs: `Device` when the charger offers more (the device is the limit), else `None` ("full").
    - The device falls short: `Cable` when the cable clipped the offer, or the offer looks held down by the cable (the source's power claim, else the 20 V / 3.00 A signature) **and a better cable could remove the shortfall** (`detail::cable_may_help`): the twin runs on a listed level at more current than it gives, or gets more power on a cable that carries everything (a known cable's own limit; an EPR level of the twin that the charger lists, or PDO 1's EPR bit while its EPR list is unread, held back by a cable not known to carry it). A listed level counts only when, raised to the current the twin needs there, it beats the contract (a 2.75 A PPS beside a 3 A one at the same 11 V ceiling is no shortfall). Else `Charger`. A level the charger does not list at all (an SPR AVS APDO, a 12 V level) is the charger's: no cable adds it. 2026-12-21: on a 100 W charger with fixed 5/9/15/20 V 3 A and PPS 5-11 / 5-21 V 3 A, no cable read, an AVS phone's PPS 33 W said "limited by the cable"; it now says the charger. EPR twins on an unread cable stay `Cable`. Host-tested (`test_rule10_cable_needs_a_shortfall_it_can_remove`).
11. A **learned kind preference** replaces rule 4's default order.
    - When a sniff sees the device choose while a charger offers both a fixed level above 5 V and a PPS range above 5 V, the twin stores which kind it took (`Twin::pref`, `KindPref`).
    - A twin that took a fixed level ranks fixed above 5 V before PPS. It still falls back to the other kind when its own has no usable level.
    - A twin that took PPS, and a twin never seen choosing, rank PPS first.
    - The preference applies to any charger, not only one with an exact-shape match. Rule 7 still wins when it applies.
    - Taking the 5 V level, or a charger that offers one kind only, teaches nothing and leaves the stored preference alone.
    - The preference lives in two flag bits of the record (section 5), so it adds no bytes. **AVS** is both bits at once (a v5 record; in v1-v4 both bits is damage).
    - A twin that took AVS (SPR or EPR) while fixed or PPS levels were on offer ranks its AVS levels above PPS and fixed; a preference for fixed moves EPR fixed with the fixed levels.
    - The interrogation path does not learn it, because it has no source list to compare against.
12. **AVS ordering caution** (`Outcome::avs_late`). The charger lists an SPR AVS APDO after a PPS APDO (R3.2 6.4.1.1 order: fixed, battery, variable, SPR AVS, then PPS; the PD Spec check `pdo_order`, bit `kOrdAvsPps`, is the one implementation) **and** the twin wants AVS (a preference for AVS, an SPR AVS sink word, or a sniffed AVS Request).
    - The prediction still states its AVS result: the contract does not change. The flag says the device may not use that level at this charger.
    - Texts: "AVS listed after PPS: the device may not use it" (shell, web, charger-card note toast) and "AVS after PPS: may be unused" (the K2's Note row). No device names in any of them.
    - **Reported by users for new iPhones, not verified on a device.**
    - A saved charger card has the same finding as a NOTES row "Order: AVS after PPS" (an SPR AVS range at a position after the first PPS range); an older card keeps no positions and makes no claim.

`Facts` carries what the K2 knows about this link:
- the charger's claimed power (`claim_w`, from Get_Source_Cap_Extended);
- the physical cable's current and voltage rating from its e-marker (`cable_ma`, `cable_mv`). Zero means "not read" and is never the 3 A / 20 V default.

The "held by the cable" test of rule 10 is `rdintent::offer_held_by_cable(caps, claim_w)` (`include/k2/core/rd_intent.hpp`, which wraps `cable_limited(caps, claim_w)`). It uses the charger's own claim when there is one, else the 20 V / 3.00 A signature.

### Prediction table, real data

Three stored devices against five bench chargers (`test_real_matrix` in `tests/test_twin_predict.cpp`; every cell is asserted). The twin wants: Pixel 33 W, OP15 55 W, Laptop 15 W.

| Device | CUKTECH C1, 3 A cable | C1, 5 A cable | ASUS 30 W | NOVOO RG100, 3 A | NOVOO, 5 A |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Pixel | PPS pos 6, 11 V 3 A (33 W), device | same | PPS pos 6, 11 V 3 A, full | PPS pos 5, 11 V 3 A, device | same |
| OP15 | PPS up to 11 V 3 A (33 W) pos 6, cable, mismatch | PPS pos 6, 11 V 5 A (55 W), device | PPS pos 6, 11 V 3 A, charger, mismatch | PPS pos 5, 11 V 3 A, cable, mismatch | PPS pos 5, 11 V 5 A, device |
| Laptop | 5 V 3 A pos 1, device, mismatch | same | same | same | same |

Reading it: the Pixel is happy everywhere a PPS reaches 11 V. Every PPS cell is a range ("PPS up to 33 W"): the position and 11 V are the top of the overlap the live proof asks for, not the voltage the phone will run. The OP15 lists a 12 V level too, but rule 4 puts its PPS range first, so on the 3 A C1 it is PPS (33 W of the 55 W it wants), not 12 V 3 A. The OP15 needs a 5 A path: the 3 A cable holds both bricks down; the 5 A identity lifts them to the full 55 W; the ASUS 30 W brick is the limit. The Laptop's single sink PDO is 5 V 3 A with the Higher Capability bit, so it gets 5 V with a capability mismatch on every charger.

## 3. What a twin cannot predict

The prediction is a PD contract. It cannot say anything about:

- **Proprietary fast-charge.** A phone that charges faster over a vendor protocol (a proprietary Xiaomi 6 A mode, OPPO SVOOC, Apple's own charging steps) may get more than the PD contract says. The twin predicts the *standard* PD result only.
- **Battery-state-dependent PPS.** A phone's PPS current follows its battery temperature and state of charge; the twin predicts the contract at its best, not what the phone will pull at 80 %.
- **Any charger quirk** that depends on timing or history. That belongs to the charger test (`docs/features/CHARGER_QUIRKS.md`), not to a profile.

## 4. Learning a twin

A twin is learned from one of three observations. The record keeps only what is needed to predict (compact: a typical phone is **52 bytes**).

| Source | Command | When |
| :--- | :--- | :--- |
| Identify, device **alone** on the K2 | screen: Tools > Device twins > Learn row; shell `twin learn identify [dry] [name]`; host `k2_remote.py twin learn identify` | the device is attached to the K2 with no charger. Identify (`identify-device`, `pd::IdState`, `include/k2/pd/pd_identify.hpp`) asks it for identity, SVIDs, modes, its Sink_Capabilities and (PD 3.x) its Sink_Capabilities_Extended, kept raw in the twin (record flag b4). |
| A Request the K2 **sniffed** inline | shell `twin learn sniff [dry] [name]`; host `twin learn sniff` | a real charger and the real device, the K2 between them sending nothing. The sniffed Request (the contract the device really asked for) is stored next to the sink PDOs. |
| The device **interrogated** inline | screen: the Learn row with a device inline (confirm first); shell `twin learn inline confirm [dry] [name]`; host `twin learn inline --confirm [--spoof TARGET] [--dry] [--name N]`, lab `pd interrogate --inline --confirm [--save]` | a real charger and the real device, the K2 between them. The K2 resets the link, asks the device as its source and resets it again (section 9). The twin gets the identity, SVIDs, modes, sink PDOs, the sniffed Request, the Revision and Sink_Capabilities_Extended. |

**EPR and AVS.** A twin keeps its EPR sink words (positions 8 to 11), the sink PDOs including SPR AVS APDOs, the last Request (an AVS or EPR one too, with the source PDO it pointed at) and the kind it chose (fixed, PPS or AVS).
- *Identify alone:* after Get_Sink_Cap (and Get_Sink_Cap_Extended on PD 3.x) the K2 asks **EPR_Get_Sink_Cap** (Extended_Control, ECDB 2, chunked in 26-byte pieces) when a sink PDO reaches 20 V or more (`epr_plausible`). The Chunk Request for chunk 1 goes out in the same driver pass, without the 50 ms idle gap of the other questions: the device waits only tChunkSenderResponse (24-30 ms) for it. The answer's EPR words are kept; an answer that never comes means "not read", never an error.
- *Inline sniff:* EPR mode entry, the EPR Source_Capabilities and an EPR or AVS Request are taken from the traffic; the Request pair and the kind choice are stored. The sink's own EPR_Sink_Capabilities is not sniffed passively (the K2 would have to ask), so a sniff-only twin has no EPR words until it is identified or interrogated.
- *Inline interrogation:* asks EPR_Get_Sink_Cap wherever it asks Get_Sink_Cap (section 9); no answer means "not read".

`dry` shows what would be learned and saves nothing. Learning the same device again merges into its twin: the library says `updated` or `unchanged`.

### Same device (the merge key)

`twin::same_device` (`include/k2/twin/learn.hpp`) decides whether a new observation belongs to a saved twin:

1. Both carry an identity (VID not 0): the same VID and PID, nothing else.
2. One carries an identity and the other does not: never the same. A sink PDO list or a Request does not prove which identified device it was (two phones of one vendor list the same PDOs).
3. Neither carries one: the same sink PDO list when both have one, otherwise the same sniffed Request (the RDO and the source PDO it pointed at). With nothing to compare the two are different devices: two devices that never answered Discover Identity do not merge just because both read 0000:0000.

What the new observation knows replaces the saved value, what it does not know leaves the saved value alone, and the saved name stays.

The library holds 12 twins, in flash files `/twin/NN.twn`.
- Names are 1 to 24 characters.
- An auto name is the vendor plus the most the device asks for in whole watts ("Google 33W", "VID 1234 33W", "Device 33W"), with " 2", " 3" on repeats. The figure is `want_mw`, so Variable and Battery sink PDOs and the sniffed Request count.
- A saved name still in the old auto form (the watts before those counted, e.g. "Lenovo 15W" for a 65 W laptop) is corrected the next time that device is saved (any learn of it). A name the user typed never changes.
- A twin file written by a newer firmware is refused and never overwritten. A damaged file is never replaced automatically.

### Record format

Magic "K2T", CRC16 CCITT, five versions (v4 stores how the twin was learned, in bits 5:4 of the pd_rev byte, and costs no bytes):

- **v1**: 40 to 76 bytes: identity, sink PDOs, optionally the sniffed Request pair (flag bit 0).
- **v2**: v1 plus a **declared block** of 3 to 35 bytes (flag bit 1) and an **observed block** of 18 bytes (flag bit 2). A record without USB data is written as v1, byte-identical to what a firmware without the USB properties wrote, and old records stay readable. Any other flag bit, or flag bit 1 or 2 in a v1 record, is damage.
- **v3**: v2 plus the PD 3 answers of an inline interrogation: the **Revision** data object, 4 bytes (flag bit 3), and the **Sink_Capabilities_Extended** block, a length byte (1 to 24) and that many bytes (flag bit 4). Written only when one of them is present, so every older record stays byte-identical; flag bit 3 or 4 in a v1 or v2 record is damage.
- **v5**: v3/v4 plus the **EPR block**, written last (flag bit 7): a count byte (1 to 4) and that many u32 words, each an EPR fixed level above 20 V or an EPR AVS APDO (positions 8 to 11 of the device's EPR_Sink_Capabilities). A record without EPR words or an AVS preference is still written as v1 to v4, byte-identical, so every existing twin loads and re-saves unchanged (golden vectors in `tests/test_twin_lib.cpp`; the migration is that test). Flag bit 7 in a v1-v4 record, a count of 0 or above 4, or a word that is no EPR level is damage.
  - Why 4: positions 8 to 11 are the whole EPR part of a source list (28, 36, 48 V fixed and one EPR AVS), and a sink needs no more.
  - Size: the block is 5 to 17 bytes. The EPR block outranks the observed USB block, the Revision and the extended block when the 129-byte cap would pass; then the writer drops the observed block first, the extended block next, then the Revision. The cap and the volume budget are unchanged.
  - The AVS preference is both preference bits at once and costs no bytes (written as v5).
- **v3, kind preference**: flag bit 5 = the device took PPS, flag bit 6 = it took a fixed level, when both kinds were offered (rule 11). The bits carry the whole fact, no bytes follow, so a record never grows. A twin with a preference is written as v3; a record without either bit loads as "no preference". Both bits at once, or either in a v1 or v2 record, is damage; flag bit 7 stays unused.
- Largest record 76 + 35 + 18 = 129 bytes, for every version: twelve of them are what the volume budget holds for `/twin` (one byte more each spills the directory into another metadata pair). The v3 blocks go in only while the record stays within 129 bytes, the extended block left out first, then the Revision; only a twin that also carries full USB blocks loses them. The typical phone (three sink PDOs) is 52 bytes, 89 with a Request and both v3 blocks.

Cross-check vectors (also in `tests/test_twin_lib.cpp` and `tests/test_twin_proto.py`):

```
PIXEL     (52 B) 4b3254010300d118e14ea0010203506978656c203900000000000000000000000000000000002c9101002cd102002c21dcc8e465
PIXEL_REQ (60 B) 4b3254010501d118e14ea0010203506978656c203900000000000000000000000000000000002c9101002cd102002c21dcc82cb104102cb10400a8b5
CANON_V3  (65 B) 4b3254030619000000000000020243616e6f6e000000000000000000000000000000000000002c9101002cb104002cb144432cb10400000010320401020304b427
EPR_V5    (61 B) 4b3254050780ef170160a00112034c6170746f702031343000000000000000000000000000002c91012a2cd10200f441060002f4c108008c96d0d22816
AVS_V5    (48 B) 4b3254050260000000000000020241767350686f6e65000000000000000000000000000000002c91010ae12003e041fa
```

## 5. Running it: predict, prove, read

### On the screen

Tools > Device twins (layout and wording: `docs/ui/UI_SYSTEM.md` section 9). Two views on one page.

**List.** One row per twin, its full name, with a 12 px shape marker for the prediction against this charger: solid = full power, half = limited, hollow = 5 V only (half and hollow in caution ink). Once a live proof ran on this charger the marker is a verdict cell. The focused row opens a note: "gets 33W, full", "gets 36 of 55W, cable", "5V only, device", or the proof result ("proved 33W", "charger refused 11V"). The last row is "Learn from device". Footer: the charger's top offer and the count ("PD 20V3A: 2 of 5 full"), after proofs "1 of 2 proved", or "No twin yet. Learn one", "No charger. No predictions".

**Detail** (OK on a twin). TopBar "Twin"; the name; "gets" against "wants" in watts with a bar, the contract and what limits it ("limit: cable (3A)"); InfoBlock Wants / Offer / USB; then the actions Prove live, Re-learn from device, Delete twin. The page scrolls by whole lines so the focused action stays on screen.

| Action | Effect |
| :--- | :--- |
| +/- | move (list cursor, or the detail's action) |
| OK on a twin | opens its detail |
| OK on Prove live | arms the kit ActionCell (CONFIRM, 5 s drain, footer "Asks the charger for 12V"); a second OK starts the proof, which shows Asked / VBUS in the same box. A move or the window expiring disarms. |
| OK on Compat | opens the offline **Compat** checker (`Menu::Compat`) pre-filled with this sink twin and any live charger/cable |
| OK on Delete twin | arms ("Deletes this twin for good"); a second OK deletes it and returns to the list ("Twin deleted") |
| OK on Re-learn | as the Learn row; a different device is saved as another twin ("Saved as another twin") |
| OK on "Ask charger again" (the list's last row, shown only while a device is inline and the charger listed nothing: the K2 joined after the contract, so no Source_Capabilities were sniffed and every twin reads "No charger. No predictions") | forces the renegotiation: the first OK arms ("Resets the link. Confirm"), the second sends the one inline Hard Reset, the same lab override as `pd reset --inline --confirm` (refused while a test or tool runs: "Tool or test running"; "Reset not sent" when the driver has no CC). The charger restarts and lists again, the K2 sniffs the list. Footer: "Asking the charger again", then "Charger offered again" and the predictions fill in, or "Charger did not offer" after 10 s. It is not an interrogation: nothing is asked of the device and nothing is learned. The device's charging stops for the reset |
| BACK | stops a read or a proof (5 V back), disarms, closes the detail, then leaves the page |
| OK on the Learn row ("Learn from device") | a device alone on the K2 (a dual-role phone: VBUS dark, no source caps, its Rp toggling) is read first: the page starts the Sink-tab Identify, shows "Reading the device" (Back stops it), and learns when it ends ("Device did not answer" when it never did). A device **inline** behind its charger is interrogated: the first OK arms ("Resets the link. Confirm", or the refusal: "Tool or test running", "K2 holds the contract", "K2 runs on this VBUS"), the second starts it; the footer follows it ("Resetting the link", "Asking the device"), Back stops it ("Stopped. Link reset", the final reset still goes out), the end learns ("Twin learned", "Learned. Contract changed" in amber when the device asked differently after the reset, "Device did not answer"). VBUS dark with no charger listing and nothing of the above: "No power. Add a charger". Anything else learns from the last Identify. Footers: "Twin learned", "Twin updated", "Already known", "Plug a device in alone", "Nothing to learn from", "Library full" |

The proof refuses up front, with a footer, when the live proof cannot be run: a tool or test is running, a device is inline, the power monitor is not ready, there is no charger to run against. Renaming stays off the device (shell or host tool).

### From the shell

```
twin list                          the library
twin predict [n|all]               what this charger gives each twin, no transmission
twin run [n|all] confirm           the live proof (wakes a charger that has not offered)
twin status | twin cancel
twin learn identify|sniff [dry] [name]
twin learn inline confirm [dry] [name]   interrogate the device inline (two Hard Resets); `twin status` follows it
twin learn inline confirm spoof lib|builtin <n> [dry] [name]   the same with a cable spoof armed for this run only (section 9.1)
twin rename n name | twin delete n confirm
```

### From the host

```
python3 tools/k2_remote.py twin list
python3 tools/k2_remote.py twin show 1
python3 tools/k2_remote.py twin predict [ids]
python3 tools/k2_remote.py twin run [ids] --confirm [--wait S]
python3 tools/k2_remote.py twin status | result N | cancel
python3 tools/k2_remote.py twin learn identify|sniff [--name N] [--dry]
python3 tools/k2_remote.py twin learn inline --confirm [--name N] [--dry] [--wait S]
python3 tools/k2_remote.py pd interrogate --inline --confirm [--save] [--name N]   (lab face: dry unless --save)
python3 tools/k2_remote.py twin rename N NAME | delete N --confirm
python3 tools/k2_remote.py twin usb N [declared|observed]
python3 tools/k2_remote.py twin export --out twins.json
python3 tools/k2_remote.py twin import HEX|FILE [--name N] [--slot N --confirm] [--from SEQ]   (K2_TWIN_IMPORT=1 build; made-up twins)
```

Print format of `twin predict` (identical text on the screen, the shell and the table of the host tool):

```
#1 Pixel 9  PPS up to 33W  the device takes no more  pos 6 11000mV 3000mA
#2 OP15  PPS up to 33W  limited by the cable  pos 6 11000mV 3000mA mismatch
```

`present::summary` writes one of these:
- `PPS up to NNW`: a predicted PPS range (the ceiling, never an operating point).
- `NNW PPS`: the Request the K2 saw, repeated (a fact).
- `NNW NV`: fixed; `NNW EPR NV`: an EPR fixed level.
- `AVS up to NNW`, `EPR AVS up to NNW`: a predicted AVS range; `NNW AVS`, `NNW EPR AVS`: the Request the K2 saw.
- `NNW of MMW`: it gets less than it wants.
- `5V only`, or `no contract`.

### The live proof

A twin with AVS or EPR levels is proven the same way (the steps below). What changes:
- The Get_Sink_Cap answer carries the twin's SPR words, including SPR AVS APDOs. The **EPR_Get_Sink_Cap** answer (EPR_Sink_Capabilities) is the 7 SPR slots (zero padded) plus the twin's EPR words, in 26-byte chunks (chunk 1 on request), so a charger that asks gets a list it can match.
- Every attach drops the charger's EPR list, so after the twin's attach a twin with EPR words asks it again (EPR_Get_Source_Cap in SPR mode, informational) when the charger's PDO 1 is EPR capable and the cable carries more than 20 V, and waits up to 1.5 s for it before the plan. No answer, a refusal or a timeout: the plan has the SPR levels only.
- When the prediction is an EPR level (position 8 or up) the K2 enters EPR itself (the sink engine's EPR entry, with the force path), then requests the level. An AVS level is requested like a PPS one (25 mV steps), at the top of the overlap.
- The monitor ceiling is unchanged: the request ceiling is 36 V on an INA226 K2 and 48 V on an INA237 K2. An EPR level above it ends the twin as Skipped before anything is requested (an EPR 36 V on a 36 V K2 is requested; 48 V is skipped).
- With no cable read or a cable at 20 V the prediction never picks EPR (rule 3c), so the proof stays SPR. A sniffed EPR Request (rule 7) obeys the same rule.

#### Proving a twin with two K2s

One K2 can learn a device by sniff while a second K2 stands in for that device:

```
charger -> K2-A (inline, sniffing) -> K2-B (proves a twin; answers as the device)
```

- K2-B runs `twin run N --confirm` (or Prove live): it presents the twin's sink capabilities, asks the predicted level and holds it a second.
- K2-A sits between the charger and K2-B, sends nothing, and learns what it sees: the source list, the Request (an EPR or AVS one included), the EPR mode entry. `twin learn sniff` on K2-A saves a twin made from that Request, with the kind chosen.
- Compare K2-A's twin (`twin show`) with the twin K2-B proved: the Request pair and the kind pref should match what K2-B was asked to send.
- EPR needs a 5 A / 50 V cable between charger and K2-B (K2-A's cable read; an unknown cable never gets EPR).
- Each K2 is selected with `--k2 <port path>`; start `k2_stream record --k2 <id>` for both before the run. Never request above the 36 V (INA226) or 48 V (INA237) ceiling.
- Not verified on hardware (section 10 C).

`Runner` (`include/k2/twin/live.hpp`) refuses in this order: already running (Busy), no twin saved, a tool/test busy, a device inline, no power monitor, no source (`NoSource`: VBUS under 1 V or no valid source capabilities), and a missing confirmation (`NeedConfirm`).

With no list yet, the runner **wakes the charger itself** (UI_SYSTEM.md 9.9).
- The wake runs when a charger waits on the plug (`WaitKind::ChargerWaiting`) or VBUS is up without caps. A confirmed `twin run` (or the page's Prove live) presents Rd through `fusb302::rd_for_run(true)`.
- It waits up to 8 s for the list. That same Rd path takes the 5 V contract, and it asks for nothing more before the proof. The runner predicts on the list and goes on.
- No offer ends the run with reason `no offer`, and Rd goes back at once.
- A device inline or a dual-role port (a phone toggling its Rp) is never woken and still gets `NoSource`/`Inline`.
- `twin status` shows `waking` during the wake.
- The explicit route still works: `k2_remote.py pd attach` presents Rd and returns (no request), the capabilities arrive, and a second `pd attach` requests 5 V. The twin runner does not call `pd attach` itself. It re-attaches afresh with the twin's sink capabilities.
- A started run arms the host lease (it holds the output above 5 V). The lease settles by itself once the run has released and VBUS is back at 5 V.

Then per twin, in six steps (`live.hpp` header):
1. Plan: predict on the list the charger offers the twin. Nothing usable, or a level above the monitor ceiling, ends the twin as Skipped before anything is touched. On a source where the K2's own 0x2717 chain got another list (authenticated or not, `XiaomiTrace::replaced`), a twin that does not declare that SVID is predicted on the list from before the chain (`live::offered_caps`), on the Device twins pages and in the shell and remote too: the proof holds the chain off, so that is the list it sees.
2. **Attach afresh** with the Get_Sink_Cap answer pointed at the twin's PDOs. Rd goes off until VBUS is dark, then on. A self-powered K2 does a Soft_Reset instead and keeps its Rd.
3. Wait for the charger's list and predict again on **that** list. A charger may list other levels for another sink, so the second prediction is the one requested. A charger may also list in two steps (`two-step-list`): the list the run already knows is planned on at once, any other gets 0.5 s to grow.
4. Send the Request (built by `pd::plan_request`, never more current than advertised).
5. Hold. A source that re-announces its list mid-hold while the sink re-requests the same position and gets its PS_RDY is a renegotiation, not a reset: the hold goes on and the band is judged afresh after that PS_RDY (an honest "granted" says the twin's level held; a changed list that moved the level shows as OutOfBand). No PS_RDY within 5 s of the re-request is NoPsRdy. A Hard Reset or Soft Reset (sink Idle at position 0) stays Reset.
6. Release to 5 V.

While a twin is impersonated the K2 starts **no vendor chain of its own**: the sink's proactive Discover SVIDs (which opens the Xiaomi 0x2717 chain on a source that lists it) is held off, unless the twin's record declares SVID 0x2717. A real phone never starts that chain, and on a charger that re-announces after it (CHARGER_QUIRKS `chain-reannounce-after-reattach`) the chain changed the list under the proof: the 2026-12-21 run (36 V K2, a charger listing 0x2717) ended all three made-up twins "link reset" although each got its level (Accept and PS_RDY, then the chain, the re-announce and the sink's re-request). The charger's own requests (Identity, Discover SVIDs) are answered as always. `Env::vendor_chain(false)` is set once per twin before its attach and `true` again on every way out (the K2's own words restored, cancel, ports taken); outside a twin proof nothing changes.

After the last twin, the K2's own sink capabilities come back and it attaches once more, so the charger's picture of the sink is the K2's again. An attach drops the EPR list read beside the SPR one, so when one was held at the start the run asks for it again after that last attach (1.5 s at most; a refusal or silence just ends the run) and finishes only then: a prediction shown after the proof is the one shown before it (2026-12-21: EPR twins read "100W of 140W, limited by this charger" after a proof). The source's power claim (Source_Capabilities_Extended, the limiter's input) is dropped by an attach too: one known at the start is asked again with one Get_Source_Cap_Extended after that last attach, no earlier than 0.4 s after the list and never while the K2's own vendor chain is active or just ended (`Input::chain_busy`; a message of ours in the source's re-announce slot draws a Hard Reset, CHARGER_QUIRKS `chain-reannounce-after-reattach`), 4 s at most, 1 s after the ask; a silent source just ends the run. A cancel skips that last attach. It asks for 5 V and clears the override, and the charger keeps the twin's words until the next attach of any kind. The checks:

| Verdict | Meaning |
| :--- | :--- |
| Granted | Accept, PS_RDY, VBUS inside the band for the held second |
| Refused | the charger rejected or never accepted the Request |
| NoPsRdy | Accept came, no PS_RDY |
| OutOfBand | VBUS settled outside the band (the measured volts are shown) |
| NoCaps | the charger sent no usable source capabilities |
| Reset | the charger hard-reset |
| Unsafe | the monitor read over the safe cap (`pd::overcap_abort_mv`) |
| Skipped | the prediction is above the monitor ceiling (`pd::fits_monitor`): 48 V on a 36 V K2 is skipped with its reason, never requested |
| Cancelled | the user stopped it |

After every twin the K2 releases to 5 V, and after the whole run it restores its own sink capabilities. A self-powered K2 cannot drop its own supply, so it holds with a Soft_Reset and keeps its Rd. The run counts as a test for the stop report (`stop`), and a run started from the shell is cancelled when the shell session closes; a run started from the HID tool is left to its own lease. Judge VBUS with `power::vbus_fast_mv()` (the latest sample), never the display filter.

The verdicts stay in the runner until the next run; the page hides them when the charger's list changes.

### Made-up twins (the lab rig)

The two-K2 rig above needs a device to stand in for: charger -> K2-A inline -> K2-B proving a twin. When no real sink here takes the level under test (28 V is the case), the twin is made up. `tools/twin_make.py` writes a v5 record from a readable spec, `twin import` hands it to a K2, and the K2 saves it like a learned twin (it shows in the list, predicts and proves like one). A made-up twin has no learned method (`not recorded`), no USB data and the VID and PID you give (0000 by default).

The firmware part is a lab feature: `make docker-build K2_TWIN_IMPORT=1` (about 570 B of flash; the shipping image answers the op BadArg and `twin import` says so). The gate builds the variant on `make hard-gate` and `make gate K2_TWIN_IMPORT=1`.

```
python3 tools/twin_make.py SPEC [-o FILE] [--json]     # record hex on stdout, or an export-style JSON file
python3 tools/k2_remote.py --k2 <port> twin import "$(python3 tools/twin_make.py SPEC)"
```

The spec, every level as VOLTS:AMPS (a range as MIN-MAX:AMPS):
- `--fixed V:A` (5-20 V, the first must be 5 V; the 5 V level gets the "needs more than 5 V" flag when any other level exists, `--no-higher-cap` clears it), `--pps MIN-MAX:A`, `--avs 9-15:A` or `9-20:A` (SPR AVS), at most seven in all; the list is written in PD order (fixed by voltage, PPS, AVS).
- `--epr-fixed V:A` (above 20 V, up to 48 V) and `--epr-avs MIN-MAX:A` (15-48 V; A at the top voltage sets the watts), up to four.
- `--rdo KIND:V:A[:POS]`, the Request it last made (KIND fixed, pps, avs, epr-fixed, epr-avs; the source PDO it points at is a generic one of that kind), `--pref none|pps|fixed|avs`, `--name`, `--vid`, `--pid`, `--pd-rev`.
- A level the format cannot hold is refused by the tool; the K2 decodes the record again (record v5 rules, a first sink PDO of 5 V fixed, the name rule, the CRC) and answers why when it refuses.

`twin import` sends the record in parts of 48 bytes; the last part decodes and saves it. `--name` re-names the record before it is sent. A new twin takes the lowest free number and a free name (`name in use` otherwise; a made-up twin never merges with another of the same VID:PID); `--slot N --confirm` replaces twin N. The K2 refuses while a live proof, an inline interrogation or a charger test runs (Busy) and while the Share view is open (the staging bytes are the share record's buffer: nothing is allocated for the import). The log line is `[STORE] twin-import`.

Three examples for the rig:

```
# an SPR AVS phone, 9-20 V, asked 15 V 2 A
python3 tools/twin_make.py --fixed 5:3 --fixed 9:3 --fixed 15:3 --fixed 20:3 --pps 3.3-11:3 --avs 9-20:3 \
    --rdo avs:15:2 --pref avs --name "LAB AVS PHONE"
# an EPR 28 V 5 A laptop (140 W): wants a 5 A / 50 V cable between charger and K2-B
python3 tools/twin_make.py --fixed 5:3 --fixed 9:3 --fixed 15:3 --fixed 20:5 --epr-fixed 28:5 \
    --rdo epr-fixed:28:5 --pref fixed --name "LAB EPR 140W"
# an EPR AVS device, 15-28 V, asked 20 V 5 A
python3 tools/twin_make.py --fixed 5:3 --fixed 9:3 --fixed 20:5 --epr-avs 15-28:5 \
    --rdo epr-avs:20:5 --pref avs --name "LAB EPR AVS"
```

Their records are pinned: `tests/test_twin_make.py` builds them and `tests/test_twin_lib.cpp` (`test_crafted_goldens`) decodes the same hex with the firmware decoder. Not verified on hardware: a made-up twin proves what the K2 would send, not what a real device does.

## 6. USB data properties (item 7)

Besides the PD contract, a twin keeps what a device says about its USB data lines. Two blocks, with different trust:

- **Declared** (from Identify): product-type VDOs (Discover Identity words 4 and 5), up to six SVIDs, and the first mode VDO of the first two Discover Modes answers (DisplayPort capabilities, the Thunderbolt mode).
- **Observed** (from messages seen on the wire while learning or sniffing):
  - the partner VID;
  - the family the classifier assigned (`Family`, `Tbt{None,Tbt3,Tbt4,Tbt5}`);
  - flags, and the DisplayPort pin assignment seen;
  - the data rate the partner declared or configured (`mbps`);
  - the Enter_USB data object and the Thunderbolt Enter mode object.

Decoders are in `include/k2/twin/usbdata.hpp`; the class labels are the ones `include/k2/pd/usb_link.hpp` already uses on the Connection and Black Box link views. `twin usb N [declared|observed]` and the `show` view print them; `twin export` writes the raw record hex plus the same text.

### 6.1 The honesty text (what these numbers are not)

The host tool prints a short form of this with every USB view (`USB_HONESTY` in `tools/twin_proto.py`); it is the reason for the labels "declared" and "observed":

- The K2 sits on the CC wire. **SuperSpeed lanes cannot be measured**: there is no eye, no link training, no throughput.
- A **link speed is what PD messages declare or configure**, for example the USB highest-speed code in a UFP/DFP VDO or the data rate in Enter_USB. It says what the device asked for, not what a cable and a port actually reach.
- **USB 2.0 on D+/D-** is seen only as **activity** (a pull-up, a line state change). It is not a speed test.

### 6.2 Thunderbolt 4 / 5 is an inference

"Thunderbolt 4" and "Thunderbolt 5" are **certification levels**, not wire facts. They are not alternate modes: USB4 is entered with **Enter_USB**, while Thunderbolt 3 is an alternate mode (the 0x8087 SVID, entered with Enter_Mode). The K2 therefore never says "Thunderbolt 4 certified". It infers, and labels the result as inferred:

| Label | What the K2 saw |
| :--- | :--- |
| `USB4 40G TBT4` ("TB4 class") | the device declares USB4 at 40 Gbit/s **and** lists the 0x8087 mode |
| `USB4 80G` ("TB5 class") | the highest-speed code `100b` (USB4 Gen4, 80 Gbit/s), through the Usb4v2 class |

The provenance tag on these decodes is "inferred". A "TB4 class" device may still fail the certification; the K2 has no way to know.

## 7. Impersonating a device (out of scope)

Answering the charger with the twin's **sink capabilities** is built, and the live proof does it. A charger decides its offer from them. On a PD 3.2 charger, the extended sink capabilities with Sink Modes 0x23 unlock SPR AVS.

Claiming the device's **identity** (Discover Identity, SVIDs, Modes, as a host or a dock would) is **not built and not planned**. It would need all of the following, each a separate piece of work:

1. A role: the K2 would have to answer as a UFP or DFP with a product type. It would also keep answering every structured VDM, every message ID and every retry. A wrong or silent answer makes a host drop the link.
2. The twin's full Discover Identity words (`Identity.vdos` keeps six words today, so a third product-type VDO is lost) and its Modes beyond the first two SVIDs.
3. Enter_Mode / Enter_USB handling and a data role swap, which means the K2 acts as a data partner, not a power sink.
4. Safety: never with a laptop inline, never together with an active PD request on the same CC line.

The live proof therefore never changes who the K2 claims to be, only what it claims to need. What it also cannot reproduce of the twin (reverse-engineered limits):

- the **PD revision** of every message: the K2 answers in the revision the charger announced; the twin's own revision is stored but not spoken;
- the **Sink_Capabilities_Extended** block: the K2 sends its own, the twin keeps none;
- the **RDO** flags: `plan_request` builds the Request without Capability Mismatch, whatever the real device would set;
- anything a charger decides from D+/D-, or from a vendor protocol the device speaks. The K2's own vendor chain is held off during a proof (section 5), so a source that unlocks levels only after that chain (Xiaomi) is proven on its plain list.

## 8. Design only: "data and display match" (item 7d)

This section is design. Nothing in it is built.

**Question:** "Will this laptop show this monitor, and at what speed will this dock link?" With a twin of the laptop and a twin of the dock or monitor, the K2 can predict without either device present:

- **DisplayPort pin assignment and lane count.** The laptop's DFP capability VDO (the DP capabilities word of the DP mode) lists which pin assignments it can drive, and the dock's UFP word lists which it accepts. The intersection picks the assignment; a 4-lane assignment (C/E) gives full DP bandwidth, a 2-lane one (D/F) shares lanes with USB 3.
- **USB4 / Thunderbolt 3 from both sides plus the cable.** Both twins' USB4 or 0x8087 declarations and the cable's e-marker (speed and active/passive) decide whether the link can reach 40G or 80G. It falls back to USB 3.x, then USB 2.0.
- The output would be one line per pair: `4-lane DP, USB4 40G` or `2-lane DP + USB 3.2 10G`, plus the limiter (laptop, dock or cable) as for power.

What this needs and already exists: the declared block (the DP capabilities and Thunderbolt mode VDOs) and the cable e-marker facts.

What it needs and does not exist yet:
- A **pair view** on the screen (two twin pickers).
- A pure `predict_link(Twin host, Twin dock, CableFacts)` next to `predict.hpp`, with its own tests.
- Real capture data of laptop and dock pairs, to check the pin-assignment rules against.

**Replaying a twin's Discover Identity / SVIDs / Modes to a host** (making the K2 look like the dock): see section 7. It would reuse the e-marker spoof's responder shape (`k2::emk_spoof::respond()` with quirk rows) but on SOP, not SOP', and with the structured-VDM state the K2 does not keep today. It stays out until a host-side use case justifies the risk of a stuck link.

## 9. What the Identify interrogation does to the device's contract

Identify (Tools > Who's attached, `identify-device`, and the Learn row) is a conversation: the K2 sends Discover Identity and the later steps to the device, which means the K2 holds a port role and a contract during it.

- **Device alone on the K2** (no charger): the existing Identify-alone path waits for a Ready contract with the device and presents Rd, and the Rd gate keeps the link.
  - At the end of the run the release drops the contract, and the K2 hands back to 5 V where that hand-back already works.
  - **Dropping the device's contract for the interrogation is acceptable** (operator decision), because the device is alone and nothing is being charged.
- **Inline** (a charger and a device with the K2 between them): by default the K2 **sends nothing**; `twin learn sniff` only reads the device's Request and the Identify command is refused inline by the existing guard. The one exception is the **inline interrogation** below (user decision 2026-11-13: "for the device ID we have to be able to interrogate things"); it runs only on an explicit confirm.
- **Physically impossible**: anything that would need VCONN is not attempted ("stop that part").

This is documented from the code paths and their tests. **Not hardware-verified**: what the device's contract does after the end-of-run release (whether it returns to 5 V, stays or resets) is the first thing the hardware plan below measures.

### 9.1 The inline interrogation

The pure sequencer is `pd::Interrogate` (`include/k2/pd/pd_interrogate.hpp`, host-tested in `tests/test_pd_interrogate.cpp`); the driver (`fusb302::interrogate_start/abort/running/status`) owns the wire, `twin_hw::inline_*` learns from it, and the Device twins page, the shell and the remote start it.

| Phase | What happens |
| :--- | :--- |
| Reset1 | a Hard Reset from the K2; skipped when a fresh contract was sniffed (caps, Request, Accept, PS_RDY with no reset since) |
| Sniff1 | the renegotiation, sniffed: Source_Capabilities, the device's Request, Accept, PS_RDY (5 s at most) |
| Settle | 250 ms after PS_RDY and 150 ms of a quiet line (3 s at most): the charger's own post-contract questions go first, and what the device answers them is kept like an answer to the K2 |
| Ask | Get_Sink_Cap, Get_Sink_Cap_Extended, Get_Revision and EPR_Get_Sink_Cap (PD 3.x only) first, then the vendor messages last: Discover Identity, Discover SVIDs and Discover Modes (the last two only when the Identity ACK says modal operation); a step already answered is not asked again |
| Reset2 | a second Hard Reset: the charger's MessageID bookkeeping and what it overheard are left behind |
| Sniff2 | the renegotiated contract, compared with the first (`same contract`, `contract changed`, `no contract after the reset`) |

Rules (all in the sequencer, each pinned by a host test):

- **Roles and revision.** The K2 speaks as the source: power role source, data role DFP (or what the source's header says), the contract's revision (the lower of the device's Request and the source's header). A PD 2.0 device is asked with SVDM version 1.0 and is never asked Get_Sink_Cap_Extended or Get_Revision.
- **MessageID.** The next ID after the newest non-GoodCRC SOP message with the source power role on the wire (the charger's or the K2's own). Each attempt gets a fresh ID, so the device's duplicate filter never drops a question as a retransmission.
  - Risk: the charger's own next message reuses that ID, and a device that filters strictly by ID may drop it once. The final reset makes that harmless.
- **Answers.** Only a message with the sink power role answers, and only one that matches the question: Sink_Capabilities or Not_Supported for Get_Sink_Cap, Sink_Capabilities_Extended for Get_Sink_Cap_Extended, Revision for Get_Revision, a structured VDM response whose command and SVID match ours. A response to a VDM request the source sent itself just before (its own Discover Identity, answered by the device) is not ours and the step is asked again. Nothing counts after the source started a renegotiation. A step gets two attempts 200 ms apart; NAK, Not_Supported and Reject end it.
- **Transmit.**
  - Auto-CRC stays off (the K2 never GoodCRCs inline: the charger already does).
  - The frame goes out once with no hardware retry (CONTROL3 retries 0 for that frame, restored after).
  - The transmit result does not count: the device's and the charger's GoodCRCs collide on the wire, and the device answers anyway.
  - The wait after the frame is 4 ms on the microsecond clock. It was four `delay_ms(1)` calls, each of which lasts about 2.7 ms on the chip (the delay loop is deliberately long). So the main loop was blocked about 11.8 ms while the log said 4 ms (laptop recording 2026-11-13). The `(<n> us)` of the transmit line is now the time that really passed.
- **Bounded.** 20 s of asking from the start, at most 2 Hard Resets from the charger or the device mid-run; the final reset always goes out once a question was sent, also after BACK / `twin cancel`. While a reset or its renegotiation is in flight the driver's VBUS detach rule is held off (VBUS is expected to drop); the CC rule still ends the run on a real unplug.
- **A source that resets when asked.** A Hard Reset from the far end within 150 ms of a question we transmitted is blamed on that question. A dual-role source, such as a laptop, takes a message of the downstream-facing role as a role clash (hardware 2026-11-13: the reset came within 3 ms of our Discover Identity).
  - The run ends at once with `charger resets when asked`. No final reset of ours, no resync, no further question, and later Hard Resets are ignored. One budget, never a loop.
  - Exception: if the device itself sent a control message after our question that is not a refusal of ours (a VCONN_Swap, a Soft_Reset; hardware 2026-11-13, a laptop's VCONN_Swap 125 ms after Get_Sink_Cap), the reset belongs to the device and the charger talking to each other. It takes the ordinary path: back to the sniff, ask again, `too many resets` after more than two.
  - Inline, the K2 never answers the device's own conversation with the charger. Its VCONN handler is not fed SOP control messages, and a queued VCONN frame is dropped. That duplicate Not_Supported was what made the charger reset.
  - That is the likeliest cause of a first-question reset, so the vendor messages go last. Get_Sink_Cap and its siblings are asked before a source can react to them.
  - The twin page says "Charger resets when asked", and the shell prints the same sentence.
  - Asking through that charger is not possible. Ask the device on a charger that tolerates it, or alone, with Learn from a device alone.
- **A source that renegotiates when asked.** A Source_Capabilities from the far end within 400 ms of a question we transmitted counts as the same disruption as a reset. This holds when no Soft_Reset from it came in between that it would have sent on its own (laptop recording 2026-11-13: it re-sent its capabilities 130 ms after Get_Sink_Cap, and the device's later NAK answered nothing of ours).
  - The run ends at once with `charger restarts when asked` (IqWhy 8, IqResult `charger restarted`). No further question, no resync.
  - The twin page footer says "Charger restarts when asked". `tools/twin_proto.py` has the same text.
- **Each question is logged with what came back.** `[IQ] t=<ms> Q <step> id <n> try <k>: <result> (device msgs <a>, GoodCRC <0|1>, charger msgs <b>)`.
  - The result is one of `device answered`, `device refused`, `only the charger spoke`, `device GoodCRC only`, `nothing`, `charger Hard Reset`, `charger restarted`.
  - The log carries whole words and numbers (a binary log entry holds 63 bytes and a string 28 characters). The end of a run is three lines: `end`, `contract` with the masks, `counts`.
  - The transmit line carries the time the frame took in microseconds.
  - The first Canon recording (a dual-battery charger behind a PD charger) showed the device never answering Get_Sink_Cap, Get_Sink_Cap_Extended or Get_Revision, while the charger's own replies reached the FIFO. These lines say per question which side spoke.
  - The cause of that silence is not proven. A CRC-failed reply would be visible only with a further INTERRUPT read, which the driver does not do.
- **EPR_Get_Sink_Cap.** Asked only of a PD 3.x device, after Get_Revision. It is an Extended_Control message (ext type 16, ECDB type 2) and the answer is EPR_Sink_Capabilities (ext type 18), chunked: the K2 requests chunk 1 after chunk 0 and says how many chunks came. Only a matching answer counts; Not_Supported means the device refuses EPR (`refused`, not silent). At most two chunks are kept (52 bytes, 13 objects: the SPR PDOs first, the EPR ones after). A device that sends only the first chunk is reported `partial`. The EPR sink PDOs (positions 8..11) go into the twin record (version 5); the run summary and the host output (`twin learn inline`, `pd interrogate --inline`) show the whole list. `pd_trace.py` decodes the same exchange (Extended_Control `EPR_Get_Sink_Cap`, `EPR_Sink_Capabilities` PDOs).
- **A late answer counts.** A matching answer that arrives after the step was given up as silent (after both attempts, before the end of the run) counts as answered and is marked late (`late` mask in the summary, `late:` line on the host). The match is by message type as before, so a late answer to one question is never taken for the answer to a later one.
- **The cable spoof, for the interrogation only.** `twin learn inline --confirm --spoof TARGET` arms the e-marker spoof for this run and nothing else. `emarker spoof` itself stays refused inline.
  - TARGET is as `emarker spoof` takes it on the host: `builtin:<id|name>` or `saved:<id>`.
  - The shell form is `twin learn inline confirm spoof lib|builtin <n>`. The lab form is `pd interrogate --inline --confirm --spoof TARGET`. On the wire: twin op 11 START flags bit 2 plus the target.
  - The reason: a charger that re-reads the cable (SOP' Discover Identity) after the reset and finds no answer may limit the contract to 3 A. The second contract would then differ for a reason that has nothing to do with the device.
  - The first Hard Reset is **not** skipped with a spoof (the point is the charger's fresh cable read after it).
  - The spoof is disarmed when the run ends, by any route: done, abort, `twin cancel`, BACK, detach, charger reset.
  - The window is pure sequencer logic.
    - A passively seen SOP' Discover Identity request counts as a query. With a SOP' Soft_Reset (the cable query's first message, which a real cable Accepts; it is no query), it opens a 300 ms window in which Auto-CRC is on and the spoof answers.
    - Our reply shortens the window to 60 ms (the charger's next frame is its acknowledgement). A charger that keeps asking cannot hold it past 1500 ms from the first query.
    - The window is allowed in Sniff1, Settle (which holds while it is open) and Sniff2. It never opens while the K2 asks as source, and never in a run without a spoof.
    - Whoever asks opens it. The CC wire is shared, so the device as VCONN source is answered like the charger, with the spoofed identity (hardware 2026-11-13: the laptop sent three SOP' Soft_Resets and then Discover Identity id 1..6, each frame three times, after its own VCONN_Swap).
    - The first query frame of a burst arrives unacknowledged (Auto-CRC was off) and only opens the window. The charger's retry gets the K2's GoodCRC and the spoof's reply.
  - Summary: whether the charger queried SOP' (`sopp_queries`), how many replies the spoof gave (`sopp_replies`), and the contract before and after.
  - A **real e-marked cable** on the charger side answers the query itself (hardware 2026-11-13: the charger-to-K2 cable had its own chip). The spoof then stays silent (no collision) and `sopp_real` is set (wire: ID STATUS byte 51 bit 2). The summary says "a real e-marked cable answered the charger; the spoof cannot reach it, use a cable without a chip" instead of a bare "0 replies".
  - Nobody querying is a result in itself. The K2 cannot make the charger ask inline: its only Ra is PC13 on the CC1 net, and both ports share the CC nets.
    - With the through CC wire on CC1, the Ra would sit across the live CC. An Ra beside the device's Rd reads as a detach to the charger and cuts the contract.
    - With the through wire on CC2, the Ra sits on the VCONN-pin net. A chipless cable does not carry that net to the charger, and a cable that does carry it has a chip that answers itself.
    - So only a real cable's Ra provokes the charger's cable look. `ra_set` stays refused inline.
  - Not tried: a charger straight in the bottom receptacle with the device on the top plug (H21).
- **Refused**:
  - while another PD tool runs (Identify, probe, re-read, trigger prepare, VCONN, an armed Get_Source_Cap, an SOP' responder such as the e-marker spoof armed before the run);
  - without a CC line, or without a device inline;
  - while a charger test, PD Stress, the SuperVOOC trigger, the FC scan, an FC release, a loop probe or a twin proof owns the ports;
  - while the K2 holds or makes its own contract;
  - when the K2 is powered from this VBUS (the reset would cut its own supply).
- **Evidence.** `[IQ]` log lines (start, each phase, each transmitted question, the end with the asked / answered / refused / silent masks, both contracts, the answers) and a Black Box mark `interrogate` per phase change; `[TWIN] learn inline ...` for the learn.

The learned twin (`twin::from_interrogated`): the identity, product-type VDOs, SVIDs and modes, the sink PDOs, the device's revision, the Request of the first contract (else the second), the Revision data object and the Sink_Capabilities_Extended block (record v3). A run that read no contract and no sink PDOs teaches nothing ("Device did not answer").

On the page, a twin made from a sniffed Request alone (no sink PDOs) shows `asked 45W` (the contract's power: what the device requested, not what it draws) against a live `draws 0.3W` from the power monitor. "Wants" shows only when sink PDOs were read, and never as `0W`.

Inline, Connection > Read again only re-reads what the sniff holds and says `Inline. Listens only`. Ask device is what transmits.

**Not hardware-verified.** Hardware, 2026-11-13: behind a PD charger the Canon dual-battery charger answered none of the questions (root cause not proven, see Evidence). Behind a laptop the source Hard Reset at once (handled, above).
- First hardware check: a phone behind a bench charger, `pd interrogate --inline --confirm` (dry), then `twin learn inline --confirm`. Record `ping` uptime, VBUS and both contracts, and whether the phone charges again after the final reset.
- Second check (EPR question and spoof, both unverified): the same with `--spoof <target>` on a charger that limits an unmarked cable. The Black Box must show:
  - two K2 Hard Resets;
  - whether SOP' Discover Identity arrived from the charger, the K2's GoodCRC and the spoof's reply after it;
  - the EPR_Get_Sink_Cap and its chunks;
  - the contract before and after (5 A on the second?).
- The Auto-CRC window must not have broken the contract (the risk is a GoodCRC colliding with the device's own on a shared wire).

## 10. Hardware plan

For the main session; the K2 is on PC power, USB HID enabled, left port with a C-to-A cable. One device tool at a time, every call with a timeout, no load on the output, no `fault`.

**A. Learn a twin from a phone alone** (no charger)

1. `python3 tools/k2_remote.py ping` (hash without `-dirty`).
2. Attach the phone alone to the K2 top port. `python3 tools/k2_remote.py identify-device --wait 20` and confirm the sequence finished (Identity, SVIDs, Modes, Sink caps).
3. `python3 tools/k2_remote.py twin learn identify --dry --name "Phone"`. Expect `twin learned (dry, not saved) #N Phone vid=... pdos=3`.
4. Drop `--dry`: `twin learn identify --name Phone`. Expect `twin saved #1 Phone ...`; again: `... unchanged`.
5. `twin show 1`, `twin usb 1`, `twin export --out runs/<name>.json`. Check record size 52 B for three sink PDOs, and the USB text prints the honesty lines.
6. Record: `ping` before and after, VBUS and the contract at each step (`state`), and whether the phone's contract is back at 5 V or reset after the run (section 9).

**B. Predict, then prove, on NOVOO RG100 and CUKTECH C1** (K2 on PC power, charger on the bottom port, no load)

1. Attach the charger in two calls. The first `python3 tools/k2_remote.py pd attach` (5 V default) only presents Rd when there is no capability list yet and returns without a request (no lease armed); wait until `pd status` shows the source capabilities. A second `pd attach` then selects the 5 V PDO and requests it (a 5 V attach never arms the lease either). Wait for the 5 V contract (`pd status`).
2. `python3 tools/k2_remote.py twin predict`. Expected on the C1 with a 3 A cable for a Pixel-class twin: `#N Pixel  PPS up to 33W  the device takes no more  pos 6 11000mV 3000mA`; for an OP15-class twin: `PPS up to 33W  limited by the cable  pos 6 11000mV 3000mA`. On the NOVOO: PPS pos 5.
3. `python3 tools/k2_remote.py twin run --confirm --wait 60`. Expect each twin `Granted` with `ok 11.0V` (within the band), the contract back at 5 V after, and `twin status` listing `#N <name>  PPS ok 11.0V`.
4. Check mid-run: `ping` uptime against wall-clock (a reboot means stop and investigate).
5. `twin run 1 --confirm` with a charger alone on the plug (passive boot, VBUS 0 V, Rp steady) wakes it: `twin status` shows `waking`, then the proof runs. With nothing on the plug or a dual-role phone it must return `NoSource`; with a device inline it must return `Inline`.
6. Screen: `k2_remote.py page twin`, `screenshot --scale 2`; compare with the mock set of the Twin page.
7. Never request above 36 V; a 48 V prediction must show `Skipped` with its reason.

Pass: every verdict matches the prediction table above for the chargers and cable on the desk, no reboot, 5 V restored, no hard reset except the one a refused request causes.

**C. AVS and EPR twins on two K2s** (not verified; K2-A inline between a charger with PPS, SPR AVS and EPR and K2-B; section 5 "Proving a twin with two K2s")

1. Both K2s on PC power, ports selected with `--k2`, `k2_stream record` on each into `runs/`. `ping` on both (hash without `-dirty`).
2. On K2-B load a twin with SPR AVS and EPR words (learn one from a device alone, or a saved twin of an AVS/EPR laptop). `twin show N` must list the EPR sink PDOs 8..11 and, with an AVS pref, `kind preference: avs`.
3. K2-A inline on the charger: `twin predict` for that twin. Expect `AVS up to NNW` or `EPR AVS up to NNW` / `NNW EPR 28V` as the charger and the cable allow; with an AVS APDO listed after a PPS one and an AVS twin the row ends with "AVS listed after PPS: the device may not use it" and the Twins page detail shows the Note row.
4. K2-B: `twin run N --confirm`. Expect `Granted`; for EPR the K2 enters EPR first, VBUS reads the level (28 V, or inside the AVS range), the contract returns to 5 V after.
5. K2-A: `twin learn sniff --name T`. `twin show` must carry the Request K2-B sent (RDO and source PDO) and the kind it took. A second sniff of the same device merges.
6. A level above the K2-B monitor ceiling must show `Skipped`; with a 3 A or 20 V cable no EPR level is predicted.
7. EPR_Get_Sink_Cap: a charger that asks it receives two chunks (check the log for the chunk request on K2-B).
8. Pass: no reboot of either K2, 5 V restored, every verdict equal to the prediction, no hard reset except one a refused request causes.

## 11. Related

- `docs/architecture/ARCHITECTURE.md`: module map (Device twin row).
- `docs/USER_GUIDE.md`: the Tools reference.
- `docs/features/CHARGER_QUIRKS.md` and `docs/features/CHARGER_TEST_FLOW.md`: charger behaviour is detected by signature, never by VID:PID; a twin's VID labels a device, it never drives behaviour.
- Reused building blocks: Identify (`include/k2/pd/pd_identify.hpp`), `fusb302::sink_request`, `pd_sink`, `pd::plan_request`, the e-marker library's storage and UI pattern, the Who's attached match view.
