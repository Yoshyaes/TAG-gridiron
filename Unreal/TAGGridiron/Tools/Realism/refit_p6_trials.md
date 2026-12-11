# P6 refit trials (2026-12-10): SimCalibrate 200 games, fit seeds 11/29/41, held-out 53/67/71 (fit.py's loss)

Losses: the mean of the seeds' losses, and in brackets the pooled loss (the loss of the seeds' mean stats). The *_400
rows are 400 games on six held-out seeds (53, 67, 71, 83, 97, 101) and no fit seeds - the gate: at 200 games one seed's
loss swings 0.4-3.2 and a near-null change (blockFat 0.08: about a skill point at the fatigue linemen have at the snap)
moved the three-seed held-out mean 0.82 -> 1.12, so the 200-game rows are screens only. Build: SimCalibrate from
ea/p6-refit (base = 361db9a), run as  SimCalibrate 400 <seed> --set k=v ... --json out  per seed.

Columns after the losses: mean fit / mean held-out of box.ypc, box.ypa, box.compPct, box.sackRate, pressured_pct, tacklers_per_tackle, missed_tackle_rate, first_run_le0_pct, first_run_tv, box.points, box.offTolerance, pbu_per_att_pct.

| trial | sets | fit loss | held-out loss | ypc | ypa | comp | sack% | press% | tkl/tk | missed | stuffed | run tv | pts | out | pbu% |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| base |  | 1.107 (0.797) | 0.816 (0.538) | 4.23/4.21 | 7.14/7.04 | 65.08/64.85 | 8.10/7.87 | 31.02/30.76 | 1.54/1.55 | 0.11/0.11 | 15.71/16.12 | 6.36/7.16 | 22.07/21.99 | 3.67/3.67 | 8.86/9.12 |
| gapFit1 | gapFit=1 | 1.423 (1.151) | 1.190 (0.994) | 4.73/4.68 | 7.08/7.07 | 64.81/65.61 | 7.76/7.30 | 30.22/30.01 | 1.54/1.54 | 0.12/0.12 | 15.16/15.18 | 6.23/5.95 | 23.38/23.23 | 4.00/2.67 | 8.93/9.04 |
| readKeys1 | readKeys=1 | 2.159 (1.573) | 1.635 (1.458) | 4.35/4.29 | 7.05/6.97 | 64.48/64.14 | 7.76/7.68 | 30.55/30.70 | 1.55/1.56 | 0.12/0.11 | 17.03/17.30 | 11.43/11.07 | 22.63/22.28 | 3.00/4.00 | 9.24/9.44 |
| stunts15 | stunts=0.15 | 1.363 (0.912) | 1.554 (1.176) | 4.28/4.20 | 7.06/7.07 | 64.84/64.99 | 8.45/7.89 | 30.83/30.31 | 1.54/1.55 | 0.12/0.12 | 15.71/16.29 | 6.83/7.02 | 21.51/22.32 | 6.00/4.00 | 9.18/9.00 |
| downBlock1 | downBlock=1 | 2.301 (2.001) | 1.208 (0.922) | 3.93/3.99 | 7.14/7.08 | 65.16/65.21 | 8.58/7.86 | 31.53/30.84 | 1.55/1.54 | 0.11/0.11 | 18.47/18.06 | 6.74/6.43 | 21.23/21.86 | 9.33/5.67 | 8.81/9.22 |
| matchCov1 | matchCov=1 | 0.874 (0.621) | 1.403 (0.770) | 4.17/4.12 | 7.04/7.00 | 65.22/64.73 | 8.04/7.72 | 30.69/30.28 | 1.55/1.55 | 0.11/0.11 | 15.98/16.60 | 6.91/6.18 | 21.46/22.04 | 5.00/4.00 | 8.70/8.94 |
| v3_zw6 | zoneWork=6 | 0.873 (0.641) | 0.855 (0.740) | 4.14/4.15 | 7.26/7.23 | 64.20/64.90 | 7.75/7.31 | 30.21/30.01 | 1.54/1.54 | 0.11/0.11 | 15.82/16.88 | 6.62/6.84 | 22.54/22.74 | 2.33/2.00 | 9.30/9.37 |
| v3_g2r45 | gapFit=2 gapRelease=45 | 1.388 (0.965) | 0.572 (0.453) | 4.22/4.31 | 6.96/7.14 | 64.22/65.28 | 8.28/7.52 | 31.18/30.72 | 1.54/1.54 | 0.12/0.12 | 16.10/15.61 | 7.19/6.73 | 21.71/22.60 | 6.33/1.67 | 9.10/8.81 |
| v3_bf08 | blockFat=0.08 | 1.419 (0.648) | 1.117 (0.933) | 4.18/4.18 | 6.99/6.96 | 64.70/64.69 | 8.19/8.01 | 31.36/30.93 | 1.54/1.54 | 0.11/0.11 | 15.78/16.61 | 6.93/7.28 | 21.50/21.78 | 6.33/5.33 | 8.99/8.89 |
| base400 |  | - (-) | 1.762 (1.130) | -/4.20 | -/6.93 | -/64.25 | -/8.26 | -/31.05 | -/1.55 | -/0.11 | -/15.92 | -/6.68 | -/21.62 | -/6.83 | -/9.10 |
| zw6_400 | zoneWork=6 | - (-) | 1.018 (0.791) | -/4.13 | -/7.22 | -/64.47 | -/7.77 | -/30.21 | -/1.55 | -/0.11 | -/16.23 | -/6.70 | -/22.65 | -/2.50 | -/9.37 |
| g2r45_400 | gapFit=2 gapRelease=45 | - (-) | 0.752 (0.508) | -/4.25 | -/7.07 | -/64.77 | -/7.75 | -/30.51 | -/1.54 | -/0.12 | -/15.69 | -/6.62 | -/22.39 | -/3.00 | -/9.08 |
| dn2e5_400 | downBlock=2 downEdge=5 | - (-) | 1.791 (1.036) | -/4.18 | -/6.99 | -/64.27 | -/8.08 | -/30.53 | -/1.55 | -/0.12 | -/16.38 | -/6.97 | -/21.79 | -/5.17 | -/9.23 |
| mc1_400 | matchCov=1 | - (-) | 1.426 (0.796) | -/4.14 | -/6.97 | -/64.56 | -/7.88 | -/30.39 | -/1.54 | -/0.11 | -/16.24 | -/6.64 | -/21.84 | -/5.00 | -/9.01 |
| st15_400 | stunts=0.15 | - (-) | 1.381 (0.883) | -/4.23 | -/7.03 | -/64.71 | -/7.85 | -/30.14 | -/1.54 | -/0.12 | -/15.87 | -/6.91 | -/22.22 | -/3.83 | -/9.03 |
| zs1_400 | zoneSight=1 | - (-) | 1.887 (1.651) | -/4.16 | -/7.28 | -/64.30 | -/8.23 | -/30.96 | -/1.53 | -/0.12 | -/16.00 | -/7.01 | -/22.50 | -/4.83 | -/9.00 |
| joint_400 | zoneWork=6 gapFit=2 gapRelease=45 matchCov=1 stunts=0.15 | - (-) | 1.449 (1.217) | -/4.17 | -/7.23 | -/64.86 | -/7.66 | -/29.85 | -/1.55 | -/0.12 | -/16.11 | -/6.75 | -/22.57 | -/1.67 | -/9.04 |
| joint2_400 | gapFit=2 gapRelease=45 matchCov=1 stunts=0.15 | - (-) | 1.099 (0.738) | -/4.18 | -/6.95 | -/64.59 | -/7.82 | -/29.82 | -/1.54 | -/0.11 | -/15.96 | -/6.70 | -/21.86 | -/4.83 | -/8.99 |

Verdict (the 6 x 400 gate, against base400): ON - gapFit 2 + gapRelease 45 (better on all six seeds). OFF - zoneWork,
matchCov and stunts each beat today's defaults alone but add loss on top of the edge (joint2 0.738 pooled, joint 1.217,
against the edge alone's 0.508); downBlock 2 + downEdge 5 a tie; zoneSight 1 worse (7.28 yd an attempt); readKeys and
blockFat on the 200-game screens only (readKeys clearly worse, blockFat too small to see). No fit was run: the baseline
predates P7a's fourth_go counter fix and its clockSmart default.
