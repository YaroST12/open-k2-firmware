# Charger test results

The data of the site's [chargers page](https://yarost12.github.io/open-k2-firmware/chargers/): one folder per charger, each
holding `charger.json`, the K2's exports of that charger, one entry per PDO list (the K2 keeps one card per list: plain cable,
5 A cable...): the charger-test card (steps, Deep block, list sidecars) and that list's PD Spec run. The page lists every folder
and draws each charger with the dashboard's report renderer, its lists stacked; nothing here is written by hand.

Add or refresh a list right after its charger test (and PD Spec run) on the K2. Two tools write these files, with the same rules:

- **Users (no Python):** on the dashboard (k2.html, WebUSB), open the card in the Charger library and press **Publish**. It saves
  `<slug>-card<no>.json` and opens a prefilled "Add charger" issue; drop the file into it. The charger-submission workflow
  comments a preview (or the errors); a maintainer's `approved` label merges it into main and the site rebuilds.
  `node tools/charger_export.mjs <saved.json>` does the same merge locally. Both use `tools/web/chargerfile.js`.
- **Hosts and agents with a K2 on USB:** `python3 tools/charger_export.py <card no> [--slug baseus-140w]` reads the card
  directly (`k2_remote.py cards list` gives the number). `tests/fixtures/charger_export_golden.json` pins the JS to this tool's
  output; `tests/test_charger_export.py` fails when the two drift (`python3 tests/charger_golden.py` rewrites it on purpose).

An export replaces the entry of the same list or adds a sibling list of the same charger. Another charger with the same title
goes to the next free `<slug>-2`, `-3`... folder (Publish and the node CLI; a later list of that charger finds its folder);
the Python tool refuses instead: give `--slug`, or `--force` to start the folder over. The K2 keeps only its last PD Spec run:
an export takes it when its fingerprint is the list's (Python: `--pdspec yes` keeps it anyway, `no` leaves it out); a
refresh without one keeps the stored run. Preview with `make site`, then serve `build/site`.
