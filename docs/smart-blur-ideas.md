# Smart Blur: research and 100 ideas

What other tools and papers do about motion blur, in-between frames and on-screen displays, and what that means for Clipper. No code was taken from any of them.

**How to read it.** Every line is: idea - how it works. *Affects* the quality settings. *Gain*. *Risk*. Source (for the first 50). **State**.

- State: **In** = in the engine now, **Kept** = was already there and stays, **Later** = worth doing, not in this version, **No** = looked at and turned down (why).
- F = Fast, M = Middle, P = Perfect, all = every setting with Smart Blur on. With Smart Blur and Auto Config both off none of this runs: the original blend does.
- Evidence: *(measured)* = compared with the true picture on drawn scenes, *(counted)* = from counted work, *(reasoned)* = from the code, the arithmetic or the publication only.
- Sources marked † were read as source code for this list, ‡ as their published documentation; the others are cited for the method as published.
- Ranked by expected value against effort and risk, best first, in both halves.

## What the others do, in short

| Tool | What it does | What it showed |
|---|---|---|
| f0e/blur † | Interpolates with SVPflow or RIFE through VapourSynth, then a weighted blend of whole frames; duplicate frames are looked for by a threshold and filled in | The blend is only as smooth as the number of in-between frames, and a still HUD goes through the interpolator with the rest |
| teres † | The same chain (interpolate, then weights) rewritten in Rust with RIFE on the GPU | Weight shapes as plain functions; one copy to the GPU, everything after stays there |
| smoothie † | VapourSynth chain with masks painted by hand per game to keep the HUD out | A mask by hand is exact and has to be redrawn for every game and layout |
| interpolini † (GPL-3.0: read, not copied) | Interpolates and blends in one GPU step with half-size motion vectors, and peels a HUD off by how still it is | Writing each in-between frame out and reading it again is the avoidable cost |
| FidelityFX Frame Interpolation ‡ | Game motion vectors plus optical flow, a disocclusion mask, an inpainting pyramid; the HUD is drawn on afterwards | Where nothing was seen, a coarse fill beats a wrong warp |
| Game engines (McGuire, Jimenez, Sousa) | Blur along one motion per tile, with neighbouring tiles' motion spread over the edge | Things must smear past their own outline, or the outline stays sharp in the smear |
| Televisions, broadcast tools | Logos and subtitles found by how long an edge stands still, kept off the motion estimate | Stillness counts only while the picture moves |

## 50 ideas from research

1. **Look at three frames where something is covered** - what's hidden in the pair is usually open in the frame before or after: taken from there. Affects all. +1 to +5 dB beside moving things (measured). Risk: a third frame that doesn't match, so it's checked first. Herbst, Seitz, Baker 2009 (occlusion reasoning for temporal interpolation). **In**
2. **One motion for the whole view** - 8 numbers (a homography) fitted to the view's turn on a 128-pixel picture, offered to every block. all. Fast flicks found where block search can't reach (measured). Risk: scenes with depth; blocks keep their own if better. Fischler & Bolles 1981; Reddy & Chatterji 1996. **In**
3. **Interpolate and blend in one go** - each pixel's samples are summed where they're read; no in-between frame is ever written. all. Most of the memory traffic gone (counted). Risk: none seen. interpolini †. **Kept**
4. **Layers with their own motion** - the weapon or a thrown object is moved as one rigid piece over the view. all. +2.5 dB on a knife being drawn (measured). Risk: a wrong split; needs a clear win over the plain motion. Wang & Adelson 1994. **In**
5. **Occlusion from disagreeing motion** - forward and backward motion that don't cancel out mark what's covered. all. Fewer torn edges (measured). Risk: noise in flat areas. Alvarez et al. 2007. **Kept**
6. **Smear past the outline** - a moving thing's samples are spread over the pixels it crosses, not only those it stands on. all. Soft trails with no sharp edge inside (measured). Risk: halos; share limited by its coverage. McGuire et al. 2012. **In**
7. **Edge-aware smoothing of the motion** - neighbours count by how alike their picture is. F. No "bubbles" round moving things (measured). Risk: leaves an outlier alone in busy texture. Tomasi & Manduchi 1998; bilateral solver 2016. **In**
8. **Motion search as a pyramid with a few good guesses** - parents, neighbours, last pair, the view. all. A tenth of the looks of a full search (counted). Risk: repeating patterns. PatchMatch 2009; DIS flow 2016. **Kept**
9. **Exposure by time stamps** - each source frame counts for the time it was on screen. all. Even smear with uneven frame times (reasoned). Risk: broken time stamps; checked for order. Brooks & Barron 2019. **Kept**
10. **Curved motion through three frames** - position, speed and its change. all. Trails follow a swing (measured). Risk: overshoot; bend is limited. Xu et al. 2019 (quadratic interpolation). **In**
11. **Scene cuts by both difference and motion** - a big change is a cut only when no motion explains it. all. No sharp frame in the middle of a flick (measured). Risk: a cut between two like views. Zhang et al. 1993 (twin comparison). **In**
12. **HUD found by what holds still while the picture moves** - per-pixel evidence over pairs. all. Works in any game (measured). Risk: a scene that never moves has no evidence; then nothing smears either. Broadcast logo detection (Meisinger 2005). **Kept**
13. **HUD out before, HUD in after** - motion and blur see a picture with the HUD taken off. all. Nothing drags at its edges (measured). Risk: the fill behind it. FidelityFX ‡, smoothie †. **Kept**
14. **See-through panels as gain and offset** - a panel is `a * picture + b`: taken off and put back by the same two numbers. all. Glass panels hold still while the scene blurs behind (measured). Risk: panels that change opacity; followed over time. Levin et al. 2008 (matting). **Kept**
15. **Prefiltered strips along the motion** - long smears read an already averaged strip. F. Cost no longer grows with the length (counted). Risk: only for straight, even motion, and making the strips costs too: only when a quarter of the picture needs them. Crow 1984; Guertin et al. 2014. **In**
16. **Tile classes** - still, one motion, mixed: the last alone takes the full path. all. Less work where nothing happens (counted). Risk: class edges; tiles are spread by one. Jimenez 2014. **Kept**
17. **Coarse fill where nothing was ever seen** - from the open blocks round it. all. A calm patch rather than a torn one (measured). Risk: soft. FidelityFX inpainting pyramid ‡. **Kept**
18. **Census-like matching on texture, not brightness** - for flashes and fades. M P. Motion survives a muzzle flash. Risk: cost per look about 1.6x. Zabih & Woodfill 1994. **Later**
19. **Duplicate frames found by motion** - a repeat between moving frames is skipped, a still picture isn't. all. No stutter in the smear (measured). Risk: slow pans; needs movement either side. f0e/blur †, interpolini †. **Kept**
20. **Shutter in fractions** - the first and last sample count for the part inside the shutter. all. No pumping at odd ratios such as 144 to 60 (reasoned). Risk: none. teres †. **Kept**
21. **Weights integrated, not sampled** - a curve's area over each slice. all. Same look at any input rate (reasoned). Risk: tiny change against sampled weights, so never in the original blend. f0e/blur †. **Kept**
22. **Consistency by a check there and back at half size** - F. A third of the check's cost (counted). Risk: thin things. interpolini †. **Kept**
23. **Rotation through log-polar phase correlation** - as a second guess for the view's turn. F M P. Rolls of the camera. Risk: a transform per frame. Reddy & Chatterji 1996. **Later**
24. **Semi-global smoothing of the vectors** - P. Fewer outliers on walls and sky. Risk: hard to run in parallel, +40 % on the search. Hirschmüller 2008. **No** (the view's motion gives most of it at a hundredth of the cost)
25. **Guided upsampling of the motion** - block motion to pixels by the picture's edges. M P. Cleaner outlines. Risk: texture taken for edges. He et al. 2010. **Kept** (as the edge pick in the draw step)
26. **Softmax splatting** - forward motion, the nearer thing wins. P. Right order at crossings. Risk: atomics, holes to fill. Niklaus & Liu 2020. **Later**
27. **The largest motion near by decides the reach** - tile maximum, then neighbours. all. A fast thing smears into still tiles (measured). Risk: more work beside it. McGuire et al. 2012. **Kept**
28. **Stratified sample places** - every pixel starts its samples a little differently. all. No steps in long smears (measured). Risk: grain; its size is held under one level. Cook et al. 1984; interleaved gradient noise 2014. **Kept**
29. **Blending in light** - values summed as light, as a shutter does. all. Bright things leave bright trails. Risk: a different look, so an option. Any film pipeline. **Kept**
30. **A colour grid test for tricky blends** - reject a sample whose colour fits neither end. all. No ghost colours (measured). Risk: real new colours in a flash. Baker et al. 2011 (Middlebury). **Kept**
31. **Learned interpolation (RIFE, FILM)** - a small network for the in-between. P. Good on hair and smoke. Risk: 60+ MB of weights, slow on 4 GB cards, bends text. Huang 2022; Reda 2022. **No**
32. **NVIDIA's optical flow unit** - motion from the hardware. all. Frees the shaders on RTX cards. Risk: one maker only, 4-pixel grid, two results to keep alike. OFA SDK. **No** (one path for every card is worth more)
33. **FSR's optical flow as the guess** - all. Risk: tied to one graphics API. FidelityFX ‡. **No**
34. **Temporal smoothing of the HUD mask** - decays over a few pairs. all. No flicker (measured). Risk: a closed panel stays a moment; dropped where the picture changed. TV subtitle detectors. **Kept**
35. **HUD text by stroke width** - letters have even strokes. M P. Finds pop-ups sooner. Risk: signs in the world. Epshtein et al. 2010. **Later**
36. **Hand-drawn masks** - all. Exact. Risk: per game work, breaks on a patch. smoothie †. **No** (no per-game tricks)
37. **Half-size vectors kept in 16 bits** - all. Half the reads (counted). Risk: large motion is clamped at 8191 px. interpolini †. **Kept**
38. **Adaptive number of samples** - by the length of the way, to one per 1.5 pixels. all. No gaps, no waste (measured). Risk: none. Rosado 2007 (GPU Gems 3). **Kept**
39. **Two-direction gather at tile edges** - half along the tile's motion, half along the pixel's. F. Softer edges in cheap tiles. Risk: doubles their samples. Guertin et al. 2014. **Later**
40. **Depth from parallax** - what moves more under a sideways move is nearer. P. Right order at outlines. Risk: turns have none. Irani & Anandan 1996. **Later**
41. **Robust fit** - outliers count less by their miss, in steps. all. The view's fit isn't pulled by a big enemy (measured). Risk: none. Black & Anandan 1996. **In**
42. **Overlapping blocks** - each pixel from four blocks, weighted. M P. No block pattern (measured). Risk: soft at edges, off there. Orchard & Sullivan 1994. **Kept**
43. **Sub-pixel motion by a parabola through three costs** - M P. A quarter pixel. Risk: flat costs. Standard in codecs. **Kept**
44. **Sharper sampling (bicubic)** - M P. Keeps text in the world crisp in slow pans (measured). Risk: 4x the reads, so only where the way is short. Keys 1981. **Kept**
45. **Frames sent once** - the GPU keeps what it decoded; the CPU only sees numbers. all. No copies (counted). teres †. **Kept**
46. **Small windows for small things** - a second, finer grid shifted by half a block. all. Thin things get a motion. Risk: twice the search. OpenCV Farnebäck users; codecs' split modes. **Kept**
47. **Film-like shutter curve** - opens and closes softly. all. Softer ends. Risk: less smear at the same angle. Teres † and f0e/blur † weight lists. **Kept** (as weights)
48. **Random restarts in the search** - F. Escapes local minima. Risk: noise in flat walls, different result per run. PatchMatch 2009. **No** (results have to repeat exactly)
49. **Poisson blending of filled holes** - P. No seam. Risk: many passes. Pérez 2003. **No** (holes are a frame long; not seen)
50. **Patch search for filled holes** - P. Texture in the hole. Risk: slow, flickers. Criminisi 2004. **No**

## 50 of our own

1. **Key pairs** - at a high input rate motion is worked out about 110 times a second, whatever the recording's rate; the recorded frames between aren't thrown away but *used as samples* where they stand. all with Smart Blur. From 240 fps on the cost per second stops growing with the rate (counted). Risk: very quick turns between keys; the frames between are checked. **In**
2. **Real frames before made ones** - a sample within reach of a recorded frame's own instant is read from that frame. all. At 240 and up most samples are real pixels (measured). Risk: a different HUD state in it; the HUD is taken off first. **In**
3. **The weapon as its own guess** - after the view, a second search only over what the view leaves unexplained. all. Knife and gun follow their arc (measured). Risk: two things at once; the larger wins. **In**
4. **Standing on the screen is a motion too** - for the search's penalty, "doesn't move" is as likely as "moves with the view". all. A held weapon in a turn isn't dragged (measured). **In**
5. **The statistical bar for a separate thing** - accepted only if its fit beats the view's by more than chance for that many points. all. No phantom layers in plain pans (measured). **In**
6. **Four quads at once** - where one motion is all there is, a row of eight by two pixels goes its middle's way, and along a long smear one value for every two or four pixels says it all. F. Two to four times fewer reads there (counted), no loss seen (measured). Risk: outlines and short ways; they keep the full path. **In**
7. **Per-grid flags** - the two half-shifted grids say separately which of them belongs to the view, so their motions are never averaged across an outline. F. No squares at outlines (measured). **In**
8. **The exact way for the background** - where a pixel is the view's, it follows the fitted turn itself instead of its block's rounded vector. F. +0.7 to +3 dB in turns (measured). **In**
9. **A cut needs a witness** - before a hard change counts as a cut the small pictures must fail to line up under any turn. all. (measured) **In**
10. **One plate per frame, remade only when it learns something** - the frame without its HUD is made again only if a new neighbour would change it, twice at most. all. (counted) **In**
11. **Early yes** - a block whose first guess is off by no more than noise isn't searched. F. (counted) **In**
12. **Covered from both sides** - what's hidden in A shows in the frame before, what's hidden in B in the one after: each side asks only its own. all. (measured) **In**
13. **Recorded motion inside the smear** - with frames between, the way through a pair is bent through their places. all. (measured) **In**
14. **Time-weighted meeting of both motions** - the vector used at an instant is a mix of the forward and backward one by where that instant is. F. (measured) **In**
15. **Listening to the neighbours** - on a plain surface neither motion explains a pixel better, so whose it is was a guess: three short passes let each pair of pixels listen to those round it that look alike and are surer. F, M, P. +0.1 to +0.5 dB and a quarter fewer specks at a thing's outline (measured). Risk: a thing's own outline in M and P got worse by 1 dB, so there it's left alone. **In**
16. **Ragged seams** - blocks that are drawn in two different ways meet in a ragged line, not a straight one. F, M, P. About half the squares in fast turns, no dB lost (measured). Risk: a little grain there instead. **In**
17. **What's in front first** - where the weapon covers an instant completely, the picture behind it isn't looked for at that instant; the turn itself is worked out once a picture, not once a pixel. F. (counted, same result bit for bit) **In**
18. **Settled blocks** - once a block's classes agree with its neighbours' in both grids, the per-pixel questions are skipped. F. (counted) **In**
19. **The HUD goes on last, from the nearest real frame** - never a mix of two of its states. all. (measured) **Kept**
20. **Stillness at the pace of the picture** - a HUD's evidence counts per 1/15 s of movement, not per frame. all. (reasoned) **Kept**
21. **Known now, used a pair earlier** - a HUD found in this pair is also taken off the last one before it's drawn. all. (measured) **Kept**
22. **Pointer as a layer** - the mouse pointer is lifted off and drawn along its own full-rate track. all. (measured) **Kept**
23. **Squares counted, not guessed** - a test that counts block-shaped errors on the 8-pixel grid, used on every change. (measured) **In** (as a check while developing)
24. **Same numbers on every card** - one source for NVIDIA, AMD, Intel and the processor, compared bit by bit or in dB before a card is trusted. all. **In**
25. **Half-rate HUD work with a check** - every second pair takes the last mask and drops what changed. F. About 9 % (counted). Risk: pop-ups a frame later. **Later**
26. **Backward motion from forward** - splat the forward field, search only the holes. F. A third of the search. Risk: outlines. **Later**
27. **Sample budget by contrast** - flat surroundings need two samples, not twenty. F. Risk: a small bright thing crossing; the tile's range has to say so. **Later**
28. **Smear at half height where it's vertical, half width where it's level** - F. Half the samples in quick turns. Risk: edges of things. **Later**
29. **Blur the blur's own error away** - the warp's miss at both ends is known: spread it over the pair as a correction. M P. Risk: doubles in flashes. **Later**
30. **Confidence shows as length** - where the motion is unsure the smear gets shorter, not blurrier. all. Risk: uneven smear in fog. **Later**
31. **Three-pair vote on a thing's class** - a block can't be weapon, view, weapon in three pairs in a row. all. Risk: a real quick change; one pair late. **Later**
32. **HUD mask by layout** - corners and edges of the screen get their evidence sooner than the middle. all. Risk: a layout with a middle panel; only the waiting time changes. **Later**
33. **Trail fill for low rates** - at 24 to 30 fps the sample count goes by the arc of the thing, not of the block. all. No gaps in a knife's trail (measured). **In**
34. **Search radius from the mouse** - the recorded mouse movement bounds the turn. all, own recordings only. Risk: menus; only a guess. **Kept**
35. **Turn speed carried over** - the next pair's first guess is this pair's turn plus its change. all. (counted) **In**
36. **Small pictures for the big question** - view and thing are searched on 128-pixel pictures only, then settled on the 1/4 size. all. Under 1 % of a pair's cost (counted). **In**
37. **Two plates, one see-through** - the picture behind a panel is kept with its own certainty. M P. Risk: memory. **Later**
38. **Grain after, not before** - recorded noise is averaged away by the smear; a like amount back on top. all. Risk: file size. **Later**
39. **Encode hints from the motion** - the encoder gets the blur's own vectors. all. A few % at one bitrate. Risk: only on some encoders. **Later**
40. **Skip what the encoder will skip** - still tiles are copied from the last output frame. F. Large in menus and lobbies. Risk: slow fades; compared exactly. **Later**
41. **Repeated work kept across a preview** - the preview's motion is used for the export of the same clip. all. Export starts ahead. Risk: disk space, edits. **Later**
42. **Half the pairs per card in Turbo, joined at a scene cut** - no doubled frames at the joint. all. Risk: clips without cuts. **Later**
43. **Quality by content** - Fast's cheap path for calm tiles inside Perfect. P. Risk: seams; needs the same numbers from both. **Later**
44. **A HUD's own movement** - a panel sliding in is a thing with its own motion, not picture. all. Risk: kill feeds that jump. **Later**
45. **Scope circle** - inside a scope the view turns by another factor: a second view fit in the round area. all. Risk: rare, costs a search. **Later**
46. **Muzzle flash as light** - a frame much brighter in one place gives its light, not its motion. all. Risk: explosions that last. **Later**
47. **Vectors at 16-pixel blocks in Fast** - F. A quarter of the search. Loses thin things (measured in an earlier version). **No**
48. **One key pair per output frame** - F. Half the search at 240. Loses up to 6 dB in quick turns (measured). **No**
49. **A thing found by difference alone** - all. Flags every flash (measured on drawn scenes). **No**
50. **Mixed precision sums** - F. 16-bit sums. Bands in dark skies (reasoned: 1/255 over 64 samples). **No**

## Conclusions

- The largest gains came from *not guessing*: real frames between keys, a third frame for what's covered, one exact motion for the view, one for the weapon.
- Fast now does the same work per second of clip from 240 fps up (1440 fps included), because its motion and its samples follow the video that's made and not the recording.
- At 60 fps in, the HUD detector is about a third of Fast's work and the samples another third. The next gains are ideas 25, 26 and 40 of the second list.
- All dB figures are from drawn scenes with a known true picture; speeds are counted work for the model of one card. Nothing here was timed on AMD or Intel hardware.
