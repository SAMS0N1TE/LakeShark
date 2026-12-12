# FCC ULS licensee packs (kind LIC)

Copies of the generator, its test and the label audit. They run from
the pack pipeline folder, next to `box_check.py` and `region_ref.json`, which they import.

- `uls_lic.py`: FCC ULS l_LMpriv, l_LMcomm, l_paging to `uls-us-<st>[-n].bin` packs; `--check` re-reads packs; `--merge` puts them into the pack index.
- `test_uls_lic.py`: synthetic ULS round trip; writes `bench/fixtures/uls_fixture.lsul`.
- `uls_audit.py`: label rate before and after on six cities; the script prints the label rates.
- Format and contract: `components/lakeshark/core/LS_ULS.md`.
