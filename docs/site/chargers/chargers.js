// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The chargers page (/chargers/): index.json lists the slugs (tools/charger_index.py, make site), each <slug>/charger.json is one
// charger as tools/web/chargerfile.js wrote it. Without ?c= the page lists every charger; with ?c=<slug> it draws that charger
// with the dashboard's renderer (K2Report.chargersHtml / chargerHtml). Every value is escaped by the renderer.
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var R = K2Report, SLUG = /^[a-z0-9]+(-[a-z0-9]+)*$/;
  var S = { slug: null, list: null, file: null, narrow: null };

  function narrow() { return $("c-page").clientWidth < 700; }
  function getJson(url) {
    return fetch(url, { cache: "no-cache" }).then(function (r) {
      if (!r.ok) throw new Error(url + ": " + r.status);
      return r.json();
    });
  }
  function problem(t) { var p = $("c-problem"); p.textContent = t; p.hidden = !t; }
  function draw() {
    var n = narrow();
    S.narrow = n;
    if (S.slug && S.file) $("c-report").innerHTML = R.chargerHtml(S.file, { narrow: n, raw: S.slug + "/charger.json", base: S.slug + "/" });
    else if (!S.slug && S.list) $("c-report").innerHTML = R.chargersHtml(S.list, { narrow: n });
  }
  function title(t) { $("c-name").textContent = t; document.title = t + " - Open-K2 chargers"; }

  var q = new URLSearchParams(location.search).get("c");
  if (q !== null && !SLUG.test(q)) { problem("No charger is called that."); return; }
  S.slug = q;
  $("c-back").hidden = !q;
  if (q) {
    getJson(q + "/charger.json").then(function (f) {
      S.file = f;
      title(R.chargerRow(f).name);
      draw();
    }, function () { problem("No charger is called that."); });
  } else {
    getJson("index.json").then(function (ix) {
      var slugs = (ix.chargers || []).filter(function (s) { return SLUG.test(s); });
      return Promise.all(slugs.map(function (s) {
        return getJson(s + "/charger.json").then(function (f) { return { slug: s, file: f }; }, function () { return { slug: s, file: null }; });
      }));
    }).then(function (list) { S.list = list; draw(); }, function () { problem("The list of chargers did not load. Reload the page."); });
  }
  window.addEventListener("resize", function () { if (narrow() !== S.narrow) draw(); });
})();
