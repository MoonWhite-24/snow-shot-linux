# Bundled OCR assets (Linux)

This directory is staged next to the executable as `assets/ocr` and used by the
native Linux `snow-ocr-process` worker.

- `asset-manifest.json` is a template. `linux-port/stage-ocr-assets.py` rewrites
  the runtime descriptor with the built worker's size and SHA-256, copies
  `models/`, and writes the `.complete.json` markers required by
  `ScreenshotOcrAssets`.
- `models/ppocrv6-small-463ea9f/` contains the default PP-OCRv6 "small"
  detector, recognizer and dictionary. These files are downloaded from
  ModelScope (`mgchao/SnowShotOCR`) and verified against the same SHA-256 values
  used by the Windows/macOS packaging manifest.
- `models/line2para-1-2-956253e/` contains the paragraph-grouping model used by
  document and table recognition.
- Other model sizes/languages (tiny, medium, Russian, Korean) remain listed in
  the manifest with their upstream URLs; they are downloaded into the user
  cache the first time they are selected.

The OCR engine (`snow-crates/crates/simd-paddle-ocr-rs`) is Apache-2.0. The
PaddleOCR model files are distributed by ModelScope under their upstream
license; see the ModelScope model card for details.
