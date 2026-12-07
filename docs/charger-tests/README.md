# Charger test results

The data of the site's [chargers page](https://yarost12.github.io/open-k2-firmware/chargers/): one folder per charger, each
holding `charger.json`, the K2's exports of that charger, one entry per PDO list (the K2 keeps one card per list: plain cable,
5 A cable...): the charger-test card (steps, Deep block, list sidecars) and that list's PD Spec run. The page lists every folder
and draws each charger with the dashboard's report renderer, its lists stacked; nothing here is written by hand.

Add or refresh a list right after its charger test (and PD Spec run) on the K2:

    python3 tools/charger_export.py <card no> [--slug baseus-140w]

`k2_remote.py cards list` gives the card number. An export replaces the entry of the same list or adds a new one; a folder of
another charger is refused (`--force` starts it over). The K2 keeps only its last PD Spec run: the export takes it when its
fingerprint is the list's (`--pdspec yes` keeps it anyway, `no` leaves it out); a refresh without one keeps the stored run.
Preview with `make site`, then serve `build/site`.
