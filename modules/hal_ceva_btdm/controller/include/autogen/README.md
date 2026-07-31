# CEVA register autogen headers

This directory contains the CEVA-generated register headers used by the
RivieraWaves BT5.2 controller source tree:

- `_reg_em_*.h`: generated size/base definitions.
- `reg_em_*.h`: generated register access helpers.
- `_reg_btcore*.h` / `reg_btcore*.h`: generated Classic BT core, eSCO, and
	audio register access helpers.
- `reg_blecore.h` and `reg_ipcore.h`: generated BLE/IP core register access
	helpers.

The files were generated from the local CEVA BT5.2 drop at:

```text
CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src
```

The source descriptions are the `.xls` files referenced by:

```text
CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/plf/refip/config/reglist_btdm.txt
```

The Classic BT core headers were generated from:

```text
CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/bt/import/reg/RW-BT-CORE-REG.xls
```

with the BTCORE, ESCO, and AUDIO register sheets. The checked-in outputs are
`reg_btcore.h`, `reg_btcore_esco.h`, `reg_btcore_audio.h`, and their matching
`_reg_*` size/base headers.

## Verify

Run the audit script from the Zephyr repository root:

```bash
python3 util/ceva_btdm/check_autogen_headers.py
```

Expected result after generation:

```text
referenced   : 33
present      : 40
missing      : 0
```

## Regenerate

CEVA's `tools/reg_xls2h` generator in this drop is Python 2 era code. On this
machine it was run by converting a temporary copy with `lib2to3`, using
`xlrd==1.2.0` installed into a temporary `/tmp` target, and applying small
Python 3 compatibility fixes to the temporary copy only. The generated headers
in this directory are the only checked-in result.

Do not replace these with guessed stubs. The `REG_EM_*_SIZE` values define the
runtime Exchange Memory layout; wrong values let the controller compile while
silently corrupting adjacent EM regions.
