# Charger test results

The data of the site's [chargers page](https://yarost12.github.io/open-k2-firmware/chargers/): one folder per charger, each
holding `charger.json`, the K2's exports of that charger, one entry per PDO list (the K2 keeps one card per list: plain cable,
5 A cable...): the charger-test card (steps, Deep block, list sidecars) and that list's PD Spec run. The page lists every folder
and draws each charger with the dashboard's report renderer, its lists stacked; nothing here is written by hand, but for imported lists
(below).

PD chargers, Deep runs only (user 2026-12-08): a list is published only when its charger offered USB PD (`card.pdos` > 0)
and its card's latest run is a Deep charger test (`card.level` `deep`). Every path refuses the rest and says why (the
dashboard's Publish, both export tools, the submission workflow, `validate`): "card N has no USB PD: the charger database
takes PD chargers only for now" (QC-only, legacy, Apple 2.4 A...), else "card N is a light run: the charger database takes Deep
runs only (run a Deep test); ...". A card keeps only its latest run, so a Light run after a Deep one needs a new Deep run. The
K2 itself keeps every run. `make site` (`tools/charger_index.py`) fails on such a list and names it, so a hand-committed
file cannot slip through (the rule: `tools/charger_rules.py`, `chargerfile.js` `publishErrors`).

Add or refresh a list right after its Deep charger test (and PD Spec run) on the K2. Two tools write these files, with the same rules:

- **Users (no Python):** on the dashboard (k2.html, WebUSB), open the card in the Charger library and press **Publish**. It saves
  `<slug>-card<no>.json` (with the list's test setup it asks: port as free text, other ports, cable, notes), copies its text
  (COPY FILE when the browser refuses) and opens a prefilled "Add charger" issue; paste the text into its Charger file box (or
  drop the .json file there) and give the brand, model and ports on the charger. The charger-submission workflow
  comments a preview (or the errors); a maintainer's `approved` label merges it into main and the site rebuilds.
  `node tools/charger_export.mjs <saved.json>` does the same merge locally. Both use `tools/web/chargerfile.js`.
- **Hosts and agents with a K2 on USB:** `python3 tools/charger_export.py <card no> --brand B --model M --ports 2C1A`
  reads the card directly (`k2_remote.py cards list` gives the number). `tests/fixtures/charger_export_golden.json` pins the JS to this tool's
  output; `tests/test_charger_export.py` fails when the two drift (`python3 tests/charger_golden.py` rewrites it on purpose).

The folder is the brand + model (needed by both tools, as on the form). The same brand + model number is the same charger:
another name for it goes into its published folder under the published name (the preview says both); a model number published
under another brand, or found in two folders, is refused. A list is its PDOs + identity + test setup: the same
setup replaces it, another setup (port, cable, notes, a variant) adds a list; two lists with one setup are refused. Lists with
equal results on two ports show once as "C1/C2". On the submission workflow (the CLI flags still replace charger facts), a
re-submission never clears a published fact: a Version no list has yet goes, with its model number and link, on its lists as a
variant; any other difference (a name spelled otherwise, model number, link, port count, label photo) is refused. A submission
with nothing new is labelled `duplicate` and its approval commits nothing. The K2 keeps only its last PD Spec run:
an export takes it when its fingerprint is the list's (Python: `--pdspec yes` keeps it anyway, `no` leaves it out); a
refresh without one keeps the stored run. Preview with `make site`, then serve `build/site`.

**Imported lists** (user 2026-12-08): a charger whose card is gone from the K2 and that cannot be tested again may get a list rebuilt
by hand from an old K2 backup and that run's logs: `tools/backup_cards.py` lists and dumps the cards of a backup from the ring-store
firmware (up to 1.0.3), `tools/charger_import.py` builds the entry (the card from the backup, steps from the run's stream log and, when a backup still
holds it, the run journal read with `host-build/lfs_extract <flash.bin> <dir>` and passed as `--journal <dir>`, the
list from the run's Source_Caps, a saved PD Spec blob). The entry carries `imported` (`from`, `fw`, `date`, `note`): `validate` and
`make site` take it only whole, the page shows "Imported from older firmware logs; older test plan" on that list, and every submission
path (Publish, the issue workflow, `charger_export.mjs`) refuses a file carrying one. A real export of the same list replaces it. The
PD and Deep rules still apply. Imported so far: `baseus-enerfill-fh22-1c-100w` (card 7 of the 2026-11-18 backup, the Deep run of
2026-11-16 on 1.0.2-128).
