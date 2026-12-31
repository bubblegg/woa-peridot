# Licences and credits

| Part | Licence |
| --- | --- |
| `drivers/f6pep` | MIT, see [drivers/f6pep/LICENSE](drivers/f6pep/LICENSE): [QualcommPEP](https://github.com/NikkaGames/QualcommPEP), branch `sm8845`, commit `164141a5`, with our port to the SM8635 |
| everything else written for this project | GPL-2.0-only, see [LICENSE](LICENSE). Several drivers follow the register sequences and message formats of the Linux kernel drivers for the same hardware |
| `vendor/patches/*.f3d` | differences to settings files of Qualcomm. They hold only our lines, are useless without the originals, and give no rights to those |

The scripts `make_pkg.py`, `make_sys.py` and `make_table.py` below `drivers/` change official files while your kit is built. They name places and values, and contain nothing of the files.

**Not included, and not covered by these licences:** drivers of Qualcomm, firmware of Xiaomi, files of Microsoft. Everybody gets those from the sources named
in [docs/BUILD.md](docs/BUILD.md) and from their own phone, under the terms given there. Finished kits must not be passed on.

## Built on
- [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) (Project Silicium): the UEFI firmware, with its support for peridot
- [QualcommPEP](https://github.com/NikkaGames/QualcommPEP) by Nika Okromtchedlishvili: the power management driver
- [WOA Project](https://github.com/WOA-Project): the collection of official Qualcomm driver packages
- the Linux kernel and its Qualcomm, Goodix and Awinic drivers: hardware documentation in the form of code
- OrangeFox recovery (used for the work on the phone)

If you own something in here and object to it, please open an issue.
