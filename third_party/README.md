# Third-party code

Copied unchanged (no local edits) so SigDigger builds without network access or submodules.

| Folder | Source | Revision | Used for |
|---|---|---|---|
| `dvbs2rx/` | [mohamadmovahed/Kilid](https://github.com/mohamadmovahed/Kilid), `receivers/dvbs2x/dvbs2rx/` on `main` | `fd0b772` | DVB-S2 / DVB-S2X receiver (IQ to BBFRAMEs and MPEG-TS) behind the *DVB-S2 / S2X Receiver* tool |
| `ldpc/` | [mohamadmovahed/Ldpc](https://github.com/mohamadmovahed/Ldpc) | `af1cbf1` (the revision Kilid pins) | LDPC decoder, DVB BCH and bit interleaver used by `dvbs2rx` |

Neither upstream repository carries a license file. To update, copy the folders again from
the upstream revisions and record them here. `dvbs2rx/tests/` and the `ldpc` tests, apps and
examples are kept as upstream has them but are not built by SigDigger (they use GoogleTest);
SigDigger's own tests of the receiver are in `tests/test_dvbs2.cpp`.
