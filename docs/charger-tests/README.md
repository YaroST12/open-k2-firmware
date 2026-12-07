# Charger test results

The data of the site's [chargers page](https://yarost12.github.io/open-k2-firmware/chargers/): one folder per charger, each
holding `charger.json`, the K2's exports of that charger, one entry per PDO list (the K2 keeps one card per list: plain cable,
5 A cable...): the charger-test card (steps, Deep block, list sidecars) and that list's PD Spec run. The page lists every folder
and draws each charger with the dashboard's report renderer, its lists stacked; nothing here is written by hand.

Add or refresh a list right after its charger test (and PD Spec run) on the K2: on the dashboard (k2.html, WebUSB), open the
card in the Charger library and press **Publish**. It saves `<slug>-card<no>.json` and opens a prefilled "Add charger" issue;
drop the file into it. The charger-submission workflow comments a preview (or the errors); a maintainer's `approved` label
merges it into `<slug>/charger.json` on main and the site rebuilds. Locally: `node tools/charger_export.mjs <saved.json>`.

An export replaces the entry of the same list or adds a new one; a folder of another charger is refused (the CLI's `--slug`
picks another folder, `--force` starts it over). The K2 keeps only its last PD Spec run: Publish takes it when its fingerprint
is the list's; a refresh without one keeps the stored run. Preview with `make site`, then serve `build/site`.
