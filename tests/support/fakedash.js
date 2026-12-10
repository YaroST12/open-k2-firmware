// The report views' fake (tools/web/k2dash.js): one card with its payload, PDO list and steps, a PD Spec blob, a step capture.
// Evaluated in the page after tests/support/fakepages.js (tests/test_dashreport.mjs, tools/web/shoot_report.mjs dash).
(function () {
  var F = window.__fake, R = K2Proto.K2Remote.prototype, D = window.__dashFixture;
  function bytes(hex) { var o = new Uint8Array(hex.length / 2); for (var i = 0; i < o.length; i++) o[i] = parseInt(hex.substr(2 * i, 2), 16); return o; }
  F.cards = [{ no: 7, name: D.cardName, pass: 9, fail: 1, skip: 2, vid: 0x2B1D, pid: 0x1234, pdos: 7, runs: 2, state: "done" }];
  R.cardPayload = async function () { return bytes(D.payload); };
  R.cardTag = async function () { return { cls: "5A", n: D.pdos.length, fp: D.fp, sid: 3, w: 100, pdos: D.pdos }; };
  R.cardDeep = async function () { return null; };
  R.cardsSteps = async function () { return bytes(D.steps); };
  R.pdSpecBlob = async function () { return bytes(D.blob); };
  R.cardSpecBlob = async function (no) { return no === 7 ? bytes(D.blob) : new Uint8Array(0); };   // the run saved with card 7 (PD_SPEC op 4)
  R.pdSpecRead = async function () { return K2Proto.decodePdSpecBlob(bytes(D.blob)); };
  F.spec = Object.assign(F.spec, { state: "finished", blob_len: D.blob.length / 2 });
  F.tc = { seq: 0 };
  R.tcStatus = async function () { return { state: F.tc.seq ? "frozen" : "off", tag: Object.assign({ run_id: 77, step: 0, seq: F.tc.seq, pos: 1, mv: 5000, owner: "charger" }, F.tc.tag) }; };
  R.tcRead = async function () { return bytes(D.stream); };
  R.tcList = async function () { return []; };
  return 1;
})();
