# mfsr.exe (reference notes)

Third-party Windows GUI tool (PE32 x86, built 2015, "DvrBUFR" project, MFS restore).
Static strings show it parses an Apple partition map and locates the
"MFS application region" and "MFS media region" partitions, using SETUPAPI to
enumerate raw disks. Kept locally under reference/ (gitignored); not redistributed.
Never executed. TiVoTool reimplements the same partition handling natively.
