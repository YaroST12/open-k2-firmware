# SPDX-License-Identifier: GPL-3.0-or-later
"""tests/fixtures/rig_balance.json -> balance.json: steps of real two-port chargers, cut from recordings.

  history       the second port gets less when the first one holds or lately held its best offer
  history-time  the same charger, the first port back at 5 V for 6 to 19 s before the second attaches
  splitter      a splitter that shares evenly, whatever came before
  levels        140 W with a 5 A cable: 5 V and 9 V on the first port leave the split even, 20 V does not; no fixed time after it
  highest       the same with 28 V as well: the highest level the first port asked for decides, also once it is lower

python3 tests/rig_fixture.py NAME prints one (the node tests read it that way)."""
import json
import os
import sys
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "tools"))
import k2_rig_balance as balance  # noqa: E402
import k2_rig_model as model  # noqa: E402

DATA = json.loads((Path(HERE) / "fixtures" / "rig_balance.json").read_text())
HEAD = ("n", "part", "settled", "failed", "left", "before", "after", "t", "t_trigger", "times", "action", "actor", "cause")


def load(name, steps=None):
    """balance.json's part the model reads, with the model. steps = only the first ones: a run that stopped there."""
    run = DATA["runs"][name]
    names, out = run["names"], []
    for row in run["steps"][:steps]:
        t = dict(zip(HEAD, row), units={})
        t.update(before=dict(zip(names, t["before"])), after=dict(zip(names, t["after"])))
        for u, values in zip(names, row[len(HEAD)]):
            e = dict(zip(DATA["fields"], values), dip=None)
            for k in ("contract_before", "contract_after"):
                e[k] = e[k] and dict(zip(("pos", "mv", "ma"), e[k]))
            for k in ("offers_before", "offers_after"):
                e[k] = None if e[k] is None else DATA["offers"][e[k]]
            t["units"][u] = e
        out.append(t)
    b = {"units": list(names), "names": names, "transitions": out}
    b["states"] = balance._states(balance._observations(out, names), names)
    return model.extend(b, {})


if __name__ == "__main__":
    print(json.dumps(load(sys.argv[1])))
