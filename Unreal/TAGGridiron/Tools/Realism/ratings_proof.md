# Ratings proof: outcome by rating level

Written by `Tools/SimProof.exe --ratings` (Tools/SimTestsLegacy.h `ratingTables`); do not edit by hand, re-run it.
Research/EAGameplay/08 differentiator D4 (EA complaint #9, "ratings do not matter enough").

Method: for each rating, the same 400 plays a level (the same seeds, teams and calls: common random numbers) are
run headless with every man at the rating's positions on that side set to the level and everything else as the
league (createLeague(2027)) has it. **Monotonic** = no step from one level to the next goes the wrong way by more than
2 standard errors of the difference; **matters** = the top level beats the bottom by more than 2 of them. No NFL decile spread is shown: neither nflverse nor NGS data in `Tools/Realism/` has outcome by player rating.

Run: 10 levels x 400 plays x 11 tables, 513 s.

## Verdicts

| Table | Rating set | Outcome | Monotonic | Matters | Low -> high |
|---|---|---|---|---|---|
| Pass block -> pressure | pass block (OL) | pressure rate (share of dropbacks) | yes | yes | 0.425 -> 0.098 |
| Pass rush -> pressure | pass rush (DL) | pressure rate (share of dropbacks) | yes | yes | 0.062 -> 0.375 |
| Pass rush -> sacks | pass rush (DL) | sack rate (share of dropbacks) | yes | yes | 0.005 -> 0.045 |
| Speed -> getting on top | speed (WR) | X and Z on go routes against man, yd past the nearest defender downfield at 2.6 s (yd) | yes | yes | -2.600 -> 1.276 |
| Catching -> contested catches | catching + catch in traffic (WR, TE) | catch rate, a defender within 1.5 yd at the arrival (share) | yes | yes | 0.091 -> 0.955 |
| Tackling -> broken tackles | tackling (all defenders) | broken or missed tackles a carry (per carry) | yes | yes | 1.350 -> 0.033 |
| Break tackle -> broken tackles | break tackle + elusiveness (RB) | broken or missed tackles a carry (per carry) | yes | yes | 0.015 -> 0.333 |
| Accuracy -> completion, 0-9 air yd | short / mid / deep accuracy (QB) | completion, 0-9 air yd (share) | yes | yes | 0.556 -> 0.851 |
| Accuracy -> completion, 10-19 air yd | short / mid / deep accuracy (QB) | completion, 10-19 air yd (share) | yes | yes | 0.386 -> 0.737 |
| Accuracy -> completion, 20+ air yd | short / mid / deep accuracy (QB) | completion, 20+ air yd (share) | yes | yes | 0.218 -> 0.668 |
| Awareness -> reaction to the throw | awareness + play recognition (LB, CB, S) | a zone defender's first move to the ball after the release (s) | yes | yes | 0.509 -> 0.358 |

## Pass block -> pressure

pass block (OL) -> pressure rate (share of dropbacks; should fall)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 400 | 0.4250 | 0.0247 |
| 47 | 400 | 0.3850 | 0.0243 |
| 53 | 400 | 0.3375 | 0.0236 |
| 60 | 400 | 0.3250 | 0.0234 |
| 66 | 400 | 0.2325 | 0.0211 |
| 73 | 400 | 0.1825 | 0.0193 |
| 79 | 400 | 0.1275 | 0.0167 |
| 86 | 400 | 0.1150 | 0.0160 |
| 92 | 400 | 0.0875 | 0.0141 |
| 99 | 400 | 0.0975 | 0.0148 |

## Pass rush -> pressure

pass rush (DL) -> pressure rate (share of dropbacks; should rise)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 400 | 0.0625 | 0.0121 |
| 47 | 400 | 0.0800 | 0.0136 |
| 53 | 400 | 0.0850 | 0.0139 |
| 60 | 400 | 0.0750 | 0.0132 |
| 66 | 400 | 0.1150 | 0.0160 |
| 73 | 400 | 0.1625 | 0.0184 |
| 79 | 400 | 0.2250 | 0.0209 |
| 86 | 400 | 0.2600 | 0.0219 |
| 92 | 400 | 0.3075 | 0.0231 |
| 99 | 400 | 0.3750 | 0.0242 |

## Pass rush -> sacks

pass rush (DL) -> sack rate (share of dropbacks; should rise)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 400 | 0.0050 | 0.0035 |
| 47 | 400 | 0.0050 | 0.0035 |
| 53 | 400 | 0.0100 | 0.0050 |
| 60 | 400 | 0.0100 | 0.0050 |
| 66 | 400 | 0.0150 | 0.0061 |
| 73 | 400 | 0.0125 | 0.0056 |
| 79 | 400 | 0.0175 | 0.0066 |
| 86 | 400 | 0.0350 | 0.0092 |
| 92 | 400 | 0.0450 | 0.0104 |
| 99 | 400 | 0.0450 | 0.0104 |

## Speed -> getting on top

speed (WR) -> X and Z on go routes against man, yd past the nearest defender downfield at 2.6 s (yd; should rise)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 366 | -2.6001 | 0.0428 |
| 47 | 366 | -2.6712 | 0.0457 |
| 53 | 366 | -2.5796 | 0.0472 |
| 60 | 366 | -2.2416 | 0.0478 |
| 66 | 366 | -1.8395 | 0.0493 |
| 73 | 366 | -1.1995 | 0.0503 |
| 79 | 366 | -0.6779 | 0.0496 |
| 86 | 366 | 0.0161 | 0.0495 |
| 92 | 366 | 0.5969 | 0.0498 |
| 99 | 366 | 1.2760 | 0.0500 |

## Catching -> contested catches

catching + catch in traffic (WR, TE) -> catch rate, a defender within 1.5 yd at the arrival (share; should rise)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 66 | 0.0909 | 0.0354 |
| 47 | 66 | 0.2121 | 0.0503 |
| 53 | 65 | 0.3231 | 0.0580 |
| 60 | 65 | 0.4000 | 0.0608 |
| 66 | 66 | 0.5455 | 0.0613 |
| 73 | 66 | 0.6667 | 0.0580 |
| 79 | 64 | 0.7656 | 0.0530 |
| 86 | 65 | 0.8769 | 0.0407 |
| 92 | 67 | 0.9403 | 0.0289 |
| 99 | 66 | 0.9545 | 0.0256 |

## Tackling -> broken tackles

tackling (all defenders) -> broken or missed tackles a carry (per carry; should fall)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 400 | 1.3500 | 0.0874 |
| 47 | 400 | 0.8375 | 0.0636 |
| 53 | 400 | 0.5950 | 0.0494 |
| 60 | 400 | 0.3725 | 0.0367 |
| 66 | 400 | 0.2525 | 0.0278 |
| 73 | 400 | 0.1775 | 0.0224 |
| 79 | 400 | 0.1175 | 0.0165 |
| 86 | 400 | 0.0850 | 0.0139 |
| 92 | 400 | 0.0600 | 0.0119 |
| 99 | 400 | 0.0325 | 0.0089 |

## Break tackle -> broken tackles

break tackle + elusiveness (RB) -> broken or missed tackles a carry (per carry; should rise)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 400 | 0.0150 | 0.0061 |
| 47 | 400 | 0.0250 | 0.0078 |
| 53 | 400 | 0.0325 | 0.0089 |
| 60 | 400 | 0.0475 | 0.0106 |
| 66 | 400 | 0.0650 | 0.0133 |
| 73 | 400 | 0.1075 | 0.0184 |
| 79 | 400 | 0.1500 | 0.0205 |
| 86 | 400 | 0.1800 | 0.0222 |
| 92 | 400 | 0.2475 | 0.0272 |
| 99 | 400 | 0.3325 | 0.0351 |

## Accuracy -> completion, 0-9 air yd

short / mid / deep accuracy (QB) -> completion, 0-9 air yd (share; should rise)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 329 | 0.5562 | 0.0274 |
| 47 | 331 | 0.5921 | 0.0270 |
| 53 | 334 | 0.6347 | 0.0263 |
| 60 | 337 | 0.6588 | 0.0258 |
| 66 | 335 | 0.6896 | 0.0253 |
| 73 | 337 | 0.7181 | 0.0245 |
| 79 | 338 | 0.7485 | 0.0236 |
| 86 | 341 | 0.7859 | 0.0222 |
| 92 | 342 | 0.8187 | 0.0208 |
| 99 | 348 | 0.8506 | 0.0191 |

## Accuracy -> completion, 10-19 air yd

short / mid / deep accuracy (QB) -> completion, 10-19 air yd (share; should rise)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 101 | 0.3861 | 0.0484 |
| 47 | 101 | 0.4356 | 0.0493 |
| 53 | 98 | 0.4694 | 0.0504 |
| 60 | 92 | 0.5543 | 0.0518 |
| 66 | 92 | 0.5870 | 0.0513 |
| 73 | 92 | 0.6304 | 0.0503 |
| 79 | 87 | 0.6322 | 0.0517 |
| 86 | 78 | 0.7051 | 0.0516 |
| 92 | 68 | 0.7206 | 0.0544 |
| 99 | 57 | 0.7368 | 0.0583 |

## Accuracy -> completion, 20+ air yd

short / mid / deep accuracy (QB) -> completion, 20+ air yd (share; should rise)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 408 | 0.2181 | 0.0204 |
| 47 | 407 | 0.2383 | 0.0211 |
| 53 | 407 | 0.2776 | 0.0222 |
| 60 | 407 | 0.3563 | 0.0237 |
| 66 | 407 | 0.3931 | 0.0242 |
| 73 | 407 | 0.4521 | 0.0247 |
| 79 | 407 | 0.5405 | 0.0247 |
| 86 | 407 | 0.6069 | 0.0242 |
| 92 | 407 | 0.6388 | 0.0238 |
| 99 | 407 | 0.6683 | 0.0233 |

## Awareness -> reaction to the throw

awareness + play recognition (LB, CB, S) -> a zone defender's first move to the ball after the release (s; should fall)

| Level | n | Mean | SE |
|---|---|---|---|
| 40 | 327 | 0.5089 | 0.0111 |
| 47 | 319 | 0.4882 | 0.0110 |
| 53 | 305 | 0.4816 | 0.0112 |
| 60 | 305 | 0.4641 | 0.0106 |
| 66 | 309 | 0.4490 | 0.0105 |
| 73 | 304 | 0.4335 | 0.0108 |
| 79 | 296 | 0.4285 | 0.0111 |
| 86 | 296 | 0.3984 | 0.0108 |
| 92 | 293 | 0.3833 | 0.0108 |
| 99 | 286 | 0.3578 | 0.0105 |
