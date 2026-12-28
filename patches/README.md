PostgreSQL patches behind mgist and mspgist
===========================================

The files in `src/mgist`, `src/mspgist` and `src/common` are generated: they are the GiST and SP-GiST code of PostgreSQL, with these patches applied and the names changed by `tools/sync-from-postgres.py`. To change them, change the patches and generate them again.

The patches apply to this commit of PostgreSQL:

    bc7df01137ecda59bcef165afea5629cc737909c
    (REL_18_STABLE on 2026-12-24, between 18.7 and 18.8)

It is not the release 18.7 because SP-GiST has been fixed since. One of the fixes, ac42b245f22, is about index-only scans on keys that can't be returned, as is the case of the keys of a multi-entry index.

The patches
-----------

| Patch | Contents |
|-------|----------|
| 0001  | `TidSet`, the set of heap tuples that a scan has already returned |
| 0002  | multi-entry support in GiST |
| 0003  | multi-entry support in SP-GiST |
| 0004  | changes that let the code run in an extension instead of in PostgreSQL |
| 0005  | `PG_FUNCTION_INFO_V1` declarations, which only extensions need |

The first three come from the patch series proposed to PostgreSQL. The rest of the series is left out, since the extension doesn't use it: the operator classes for multiranges (`src/multirangetypes_mest.c` has its own version of them), a function added to tuplesort (0004 has a replacement), the documentation and the tests.

Generating the code
-------------------

In a clone of PostgreSQL, with `$MEST` the directory of this repository:

```sh
git switch -c mest-sync bc7df01137ecda59bcef165afea5629cc737909c
git am $MEST/patches/*.patch
$MEST/tools/sync-from-postgres.py .
```

This branch only serves as input for the script. It does not build as a PostgreSQL server, because the patches leave out what the script doesn't copy, such as the makefile entry of `tidset.c`. To test the code, build the extension against a normal PostgreSQL 18 installation.

Changing the patches, or moving to a newer PostgreSQL
-----------------------------------------------------

Commit the change on that branch, or rebase the branch on the newer version. Then run the script again, build the extension against a normal PostgreSQL installation and run its tests, and export the patches again:

```sh
rm $MEST/patches/*.patch
git format-patch --no-signature --zero-commit -o $MEST/patches <base commit>
```

If the base commit changed, update it in this file.
