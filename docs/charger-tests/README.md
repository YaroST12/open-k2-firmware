# Charger test results

The data of the site's [chargers page](https://yarost12.github.io/open-k2-firmware/chargers/): one folder per charger, each
holding `card.json`, the K2's export of its charger-test card (steps, Deep block, list sidecars) and its PD Spec run. The page
lists every folder and draws each charger with the dashboard's report renderer; nothing here is written by hand.

Add or refresh a charger right after its charger test (and PD Spec run) on the K2:

    python3 tools/charger_export.py <card no> [--slug baseus-140w]

`k2_remote.py cards list` gives the card number. The K2 keeps only its last PD Spec run: the export takes it when its fingerprint
is the card's (`--pdspec yes` keeps it anyway, `no` leaves it out). Preview with `make site`, then serve `build/site`.
