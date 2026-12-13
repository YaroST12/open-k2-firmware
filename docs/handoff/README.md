# Handoffs and working notes

The one place in `docs/` where file names may carry a date (`<topic>-2026-12-13.md`): handoffs between sessions and
working notes for work in progress. Fold what stays true into its reference doc (see [the index](../README.md)) and
delete the note once the work is merged. Everywhere else a doc is named by its theme and holds facts; a date goes inside
it (a status line, "measured on"). `tools/check_doc_links.py` fails a dated name outside this folder and the data
folders (`captures/`, `charger-tests/`).
