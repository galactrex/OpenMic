# Commissioner (subset for OpenMic)

- Font: Commissioner by The Commissioner Project Authors (Kostas Bartsokas), SIL Open Font License 1.1 (`OFL.txt`).
- Source: Google Fonts repository, `ofl/commissioner/Commissioner[FLAR,VOLM,slnt,wght].ttf`
  (https://github.com/google/fonts/tree/main/ofl/commissioner), font version 1.012 (`head.fontRevision` 1.012).
- Source file SHA-256: `866b403dd8ab4168858e1e8fca6485eea5c3ea7b99f7342039d083f28d561912` (728 952 bytes).
- Built with fontTools 4.63.0:

  ```
  python -I tools/fonts/prepare-font.py "Commissioner[FLAR,VOLM,slnt,wght].ttf"
  ```

  `-I` (isolated mode) ignores `PYTHON*` environment variables, the user site-packages folder and
  the current directory, so fontTools must be installed for that interpreter itself (here: 4.63.0
  in the main site-packages); with fontTools only in user site-packages, run without `-I`.

  `slnt` pinned to 0; `wght` (100–900), `FLAR` (0–100) and `VOLM` (0–100) stay variable.
  Subset: U+0020–007E, U+00A0–00FF, U+2212, U+00B7, U+2013, U+2018, U+2019, U+201C, U+201D, U+2026; layout features are pyftsubset's defaults plus `tnum`
  and `lnum` (the source has no `lnum`; its default figures are already lining).
- Output: `Commissioner-OM.ttf`, 116 556 bytes. The app embeds it and loads it from memory; nothing is installed.
- The Reserved Font Name rules of the OFL do not apply to this subset's name: it keeps the original
  family name "Commissioner", which the OFL allows because Commissioner declares no Reserved Font Name.
