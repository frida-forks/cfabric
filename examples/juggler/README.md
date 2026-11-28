# The Juggler — Eric Graham's 1987 raytracer, live

```
make demo-juggler        # 320x200, animated, 60 fps in a Cocoa window
make demo-juggler-ham    # the same, quantised like a 4-bit-per-channel HAM-6 display
```

This is not a homage drawn from scratch. It is **Eric Graham's actual renderer**
running **Eric Graham's actual scene**, compiled by CFabric and animated at 60 fps.

## What is whose

| File | Origin |
| :--- | :--- |
| `graham_rt1.c` | `rt1.c` from Graham's 1987 distribution. Copyright 1987 Eric Graham, notice retained: *"Permission is granted to copy and modify this file, provided that this notice is retained."* |
| `juggler.dat` | `robot.dat` from the same distribution: 13 objects, 9 interpolated chains, **79 spheres**, 1 lamp, camera `(-10,-4,5.5)`, angles `[-10,20]`, focal 35. |
| `scene.c` | **New.** The published C has no `.dat` reader — the parser lived inside the `ssg` Amiga binary. Written here from the archived format description. |
| `bvh.c` | **New.** Sphere BVH. 1987 had 512 KB and an hour per frame; this is what makes the identical algorithm realtime. |
| `juggler_core.c` | **New.** Three-ball animation, arm swing, pixel pump, tone mapping. |
| `juggler_cart.c` | **New.** tigr glue: renders into a `Tigr` bitmap and returns it. |
| `juggler_cli.c` | **New.** Headless driver used by the tests and the benchmark. |

Source: <https://github.com/AlphaPixel/Eric-Graham-1987-Juggler-Raytracer-1.0>
(archive of the recovered disk, published by the author's permission with an
attribution clause). We deliberately do **not** use `rt2.c` from that archive:
its header is more restrictive than `rt1.c`'s, and its contents (a one-sphere
stub `setup()` and the HAM encoder) are exactly the parts reimplemented here.

## Deviations from 1987

1. **`reflect()` is the law of reflection.** The published `rt1.c` ends it with
   `y[k] = xv*v[k] / (xn*n[k])`, dividing by the normal's components — any
   axis-aligned normal gives `n[k] == 0` and most sphere normals give nonsense.
   The function's own comment says "law of reflection" and its decomposition
   (`v = n(x·n) - x`) yields `y = xv*v - xn*n`, i.e. `x - 2(x·n)n`. That is what
   ships, and the rendered frame is the test.
2. **Mirror recursion is bounded** at 32 bounces. The original had no limit.
   The deepest bounce observed on the shipped scene is 6.
3. **The animation camera is staged.** `robot.dat`'s `-10°` is a still-life
   framing: a ball thrown above the head leaves the frame. The animated demo
   lifts the horizon to `-5°` and uses focal 30 so the whole arc and the feet
   fit. Observer position, azimuth, scene and renderer are untouched;
   `juggler_cli --dat-camera` renders Graham's exact view.
4. **The animation is ours, and it is simulated.** The 24 per-frame scene files
   of the original were never published — only the static `robot.dat` pose.
   Nothing is keyframed and nothing is ever parked: **every contact is a
   catch-and-throw**. The right hand throws a flat pass to the left (0.75 s,
   0.75 units of rise, under the head); the left throws high back over the head
   (1.5 s, 3 units). Three balls staggered by 0.75 s means one hand acts every
   0.75 s and all three balls are airborne at all times. Flight is integrated
   under gravity (semi-implicit Euler, 240 Hz) and the release velocity is
   solved so the ball meets the receiving hand at the scheduled time, so the
   arms decide the rhythm and physics does the rest. The differing arc heights
   are also what stop the balls colliding: their minimum separation over 300
   frames is 1.36 units against a 1.2-unit touching distance.
   The figure itself bobs: the torso, head and arms ride 0.18 units up on every
   second beat while the legs stay planted (the torso's bottom sphere still
   overlaps the leg tops, so the waist never opens), and the arms swing about
   their shoulders by 0.22 rad on every beat. The hands therefore move both with
   the body and with their own swing, which is what the throws are aimed from.
5. **HAM is approximated.** `--ham` quantises each channel to the 15 levels of a
   4-bit DAC with a 2×2 ordered dither. The real HAM-6 mode encoded
   "modify one channel of the previous pixel" in the Denise chip, not in this
   program, so this reproduces the *look*, not the bitstream.

## Numbers (Apple M1, 320×200, 24 frames)

| Engine | 24 frames | ms/frame | ≥ fps |
| :--- | ---: | ---: | ---: |
| **CFabric, BVH** | 196 ms | **8.2** | 122 |
| CFabric, brute force (79 spheres) | 583 ms | 24.3 | 41 |
| clang `-O2`, BVH | 170 ms | 7.1 | 141 |

CFabric is within **1.26×** of clang on this workload and the BVH is a **3.2×**
win over testing every sphere every ray. The window is capped at 60 fps by the
host's `NSTimer`, so both engines sit at the cap with headroom; the title bar
shows the achieved rate and the cart's actual render cost.

For scale: 320×200, 24 frames, HAM-6, on a 7.14 MHz Amiga 1000 — commonly
reported at **45 minutes to an hour per frame**, i.e. the better part of a day
for the loop you can now watch live.

## Verification

`tests/test_juggler.py` (part of `make test`) asserts:

- 24 animated frames hash identically under CFabric and clang `-O2`;
- `--brute` and the BVH hash identically (the acceleration is unobservable);
- the still frame is byte-identical to clang's, and contains the checkered floor,
  the sky, the red torso and the shadow;
- HAM output uses only 4-bit DAC levels (multiples of 17, at most 16 of them);
- the tigr host's framebuffer matches a clang build of the same cart, pixel for
  pixel;
- CFabric leaves the 24-frame budget under 120 ms/frame even on a busy machine.

## Compiler surface this exercises

79-element static array of structs containing `double[3]`, interpolated sphere
chains, recursion through `mirror()`, `sqrt`/`sin`/`cos`, a hand-written decimal
parser with no `malloc`, and IEEE inf/NaN paths from the original's geometry
code — all of it matched against clang bit for bit.
