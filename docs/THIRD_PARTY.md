# Third-party components

List everything not written by the team: libraries, models, datasets, sample code, fonts, images, music.

| Component | Version | Source | Licence | Used for |
|---|---|---|---|---|
| QNX SDP 8.0 | 8.0 | qnx.com (non-commercial licence) | QNX licence | Toolchain and OS |
| OpenEEW earthquake records | 2018–2021 events | OpenEEW public dataset on AWS (`s3://grillo-openeew`), © Grillo / OpenEEW | CC BY-SA 4.0 | **Testing only** the AI (never training). Downloaded by `tools/ai/fetch_openeew.py` into `tools/ai/data/` (git-ignored, not redistributed). Pinotepa 2018, Oaxaca 2020, Acapulco 2021. |
