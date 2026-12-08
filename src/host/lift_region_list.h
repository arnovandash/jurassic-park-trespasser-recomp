/*
 * Host replacements for stretches inside lifted functions, in 1.0.116 addresses, sorted, one per line:
 *   LIFT_REGION(first instruction, address after the last one, FNV-1a of the stretch's bytes)
 * The host defines lift_region_<first>. tools/run_lift.py puts RECOMP_LIFT_REGION(lift_region_<first>, L_<end>) in front of
 * the first instruction and rejects a stretch that holds a call the host cannot stand for, a return or a jump out, or
 * whose bytes differ from the fingerprint (tools/lift_hooks.py). lift_region_0053A6C9 (polygon area in sub_0053A680,
 * LIFT_REGION(0053A6C9, 0053A712, BCEEF997)) matches the lifted stretch but is no faster for the polygons the game draws,
 * so it is not listed. Nor are the fog of a vertex list (sub_0051CF90) and the vertex copy of
 * sub_0055D430: native versions were slower than the lifted loops. Listing a region changes the lift: regenerate it (docs/BUILD.md).
 */
LIFT_REGION(0049FD3E, 0049FE4B, 7A8AEB2E)
LIFT_REGION(0055904E, 00559195, 0635153F)
LIFT_REGION(0055B931, 0055C17B, BD7522CF)
LIFT_REGION(0055C933, 0055CA83, 9C4E547B)
LIFT_REGION(0055CAC4, 0055CC0D, D61A9D45)
LIFT_REGION(0055DB7A, 0055DCB4, EFC06324)
