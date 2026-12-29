<!--
SPDX-FileCopyrightText: 2026 goverclock
SPDX-License-Identifier: LicenseRef-MITNC-1.0
-->

# NXMP player

HubVideo uses [NXMP v0.9.3](https://github.com/proconsule/nxmp/releases/tag/v0.9.3) by proconsule and darkxex. The builder changes the Homebrew Menu metadata and supplies a Hub-specific configuration. The embedded assets, source icon and codecs come from the upstream release.

The 1.0.4 NSP includes fixes for the pinned player's HTTP directory and fonts. The HTTP browser uses the configured network path. The directory uses the length reported by its download callback and checks whether a row still exists before writing its playback status. The font ranges cover the Chinese characters used by the bundled translation and the configured video library. The patch code and checks are in `nsp/nxmp_http.py` and `nsp/nxmp_fonts.py`.

[Source for NXMP v0.9.3](https://github.com/proconsule/nxmp/tree/v0.9.3) · [NXMP build instructions](https://github.com/proconsule/nxmp/blob/master/BUILD.md) · [NXMP license](https://github.com/proconsule/nxmp/blob/master/LICENSE)

The Switch player reads a private address on the local network. The accompanying Python server serves videos from the existing Hub library on the PC. The files are read in their original format.

This document is licensed under [MIT + NO CLAUDE 1.0](LICENSE-MITNC-1.0).
