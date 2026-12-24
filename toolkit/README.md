# Changes to xboxrecomp

The game builds against [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) at commit
`e71693bb389e604cefd2f39dc35cc18b1a8ff5c2` (v0.19.0) with `xboxrecomp.patch` on top. What the patch
changes is listed in the main README, "Toolkit changes made for this title".

The toolkit's licences (`LICENSE.xboxrecomp`, `NOTICE.xboxrecomp`, `LICENSES/`) cover the patch.
After changing the toolkit, make the patch again from its folder:

    git add -A && git diff --cached --binary HEAD > ../nfl2k5/toolkit/xboxrecomp.patch
