Unmodified files from the sdx70 port's `ipa/` directory (commit 44c105b).

- `ArmSmmu4K*`: MIT, as each file states.
- `coachz_ipa_qmi.h`: BSD-2-Clause, as the file states.
- `QcomIpaRule.h`, `QcomIpaConfig.h`, `QcomIpaNotify.h`: BSD-2-Clause-Patent, as each file states. They began as the marble port's `MarbleIpa*.h`.
- `QcomIpaFilter.h`, `QcomIpaStats.h`: no licence line in the file. The marble repository they come from is BSD-2-Clause-Patent.

`../AmethystIpaV52.h`, `../AmethystIpaTables.h`, `../AmethystIpaSmmu.*`, `../IpaCore.*` and `../AmethystIpaFirmware.*` are
modified versions of the same ports' QcomIpaV55.h, QcomIpaTables.h/QcomIpaPublish.h/QcomIpaQmi.h, QcomIpaSmmu.*, QcomSdx70Mpss.cpp/
QcomIpaWan.inc and MarbleIpaFirmware.* (BSD-2-Clause-Patent). Linux (GPL) and dataipa were read for register facts only.
