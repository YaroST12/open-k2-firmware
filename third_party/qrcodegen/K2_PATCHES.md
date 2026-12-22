# K2 patches to Nayuki QR Code generator (`qrcodegen.c` / `qrcodegen.h`)

All size-trimming changes are guarded behind `-DK2_QR_SLIM` (set in `Makefile` for firmware `QR_CC_CMD` and host tests `HOST_QR_CMD`). Host tools such as `tools/qr_capacity.c` compile `qrcodegen.c` without `K2_QR_SLIM` and retain the full upstream v1..40 API.

## Existing K2 changes (always on)

1. `qrcodegen.h`: `qrcodegen_VERSION_MAX` lowered from 40 to 10 (informational; compiled with `-DNDEBUG`, callers size buffers explicitly).
2. `qrcodegen.c` / `qrcodegen.h`: `qrcodegen_setPoll()` hook called before each of the 8 mask candidates so USB/PD service keeps running during large symbol encodes.

## `K2_QR_SLIM` specialization

K2 only encodes QR codes via `src/ui/qr.cpp` with `qrcodegen_Ecc_LOW`, `qrcodegen_Mask_AUTO`, `boostEcl = false`, versions 1..25 (`kMaxShownVersion = 25` for the 240 px panel at `px >= 2, quiet >= 1`), and Byte or Alphanumeric segments.

1. **ECC tables (`ECC_CODEWORDS_PER_BLOCK`, `NUM_ERROR_CORRECTION_BLOCKS`)**: shrunk from `int8_t[4][41]` (328 B total) to `uint8_t[26]` (52 B total, `Ecc_LOW` versions 1..25 only); `maxVersion` clamped to 25.
2. **Fixed `Ecc_LOW`, `boostEcl = false`, `Mask_AUTO`**: drops the `boostEcl` loop, the `mask == AUTO` branch, and `drawFormatBits`'s 4-entry `table[]` (hardcoding `(1 << 3) | mask`).
3. **Byte & Alphanumeric modes only**: drops `Numeric`, `Kanji`, and `ECI` paths from `qrcodegen_encodeText`, `calcSegmentBitLength`, and `numCharCountBits`. Digits remain valid alphanumeric characters.
4. **`numCharCountBits` & `getAlignmentPatternPositions`**: for `v <= 25`, `numCharCountBits` reduces to `version < 10 ? 8 : 16` (Byte) / `9 : 11` (Alphanumeric), eliminating static lookup tables and `/ 17`; `getAlignmentPatternPositions` drops the `version == 32` special case.
5. **`getPenaltyScore`**: merges the identical row and column run/finder-pattern scans into one two-direction loop and counts dark modules during the row pass, eliminating both the duplicated column loop and the separate balance-counting pass.
6. **Single-segment & `drawFormatBits`**: `qrcodegen_encodeSegmentsAdvanced` and `getTotalBits` assume `len == 1` (`src/ui/qr.cpp` always encodes one segment), and `drawFormatBits` collapses both 15-bit format copies into a single 15-iteration loop.

## Verification

- `host-build/test_qr`, `host-build/test_ui_qrtest`, `host-build/test_ui_share`, `host-build/test_bootscreen`, `host-build/test_card_steps` (compiled with `-DK2_QR_SLIM`).
- `tools/qr_capacity.c` builds cleanly without `-DK2_QR_SLIM` for versions 1..40.
