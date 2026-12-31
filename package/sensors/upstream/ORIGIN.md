Unmodified files of UniXNU/QcomQshSensors, commit 6fd6328 (BSD-2-Clause-Patent, as each file states). `QshPosition.h` has no licence line of
its own; it belongs to the same repository and is only included by `SensorsCore.c`.

`SensorsCompassStub.c` is not built; `SensorsCompass.c` is.

Changed here (marked "amethyst"): SSC_MAX_SUIDS 64, list mode 1 asks every listed SUID for its attributes (SensorsCore), kOpenLines 20000 (SensorsRpc).
