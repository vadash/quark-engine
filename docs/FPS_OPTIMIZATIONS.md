# Quark Engine FPS findings and implementation batches

**Batches A and B are implemented.** Compare Batch B with `49755ab` on the same DLSS preset. Start with an empty area, a lit settlement and a route through changing rain. In-game performance and image quality still need measurement.

This plan targets `DX11-AVX | x64` with Anomaly, GAMMA and DLSS. The original review used `a11dbd05b114`. Source line numbers for open proposals refer to that revision. DLSS bypasses native TAA, so D1 is out of scope. Keep motion vectors, HUD masks and previous poses. Contact shadows run at internal resolution. Blur runs after DLSS at display-relative sizes.

## Suggested order

| Batch | Work | Primary benefit | Main risk |
| --- | --- | --- | --- |
| A (implemented) | A1 forward query, A2 grass sorting, A3 grass predicates, A4 object lists | Less CPU work | Visibility and update order |
| B (implemented) | B1 empty contact shadows, B2 fullscreen geometry, B3 rain, B4 light ordering | Fewer passes and buffer maps, less CPU work in rain | Shadow history and light selection |
| C (next) | C1 bone palettes, C2 tree constants | Lower submission cost in crowds and forests | Cache invalidation |
| D | Investigate D3 blur levels before D2 active contact shadow history | Lower GPU bandwidth and pixel cost | Mod shader inputs and temporal artifacts |
| E | E1 portal visibility, E2 tree instancing, E3 grass instance buffers | Less traversal and fewer draw calls | Rendering correctness and material compatibility |
| Profile first | C3 local light queries, P1 NPC visual memory, P2 scheduler statistics | Lower frame times in populated areas | Shadow coverage, Lua observations and scheduling |

Treat each item as a separate experiment. Compare the same save, camera path, weather, graphics preset, resolution, upscaler and mod list. Record the revision and hardware. Keep changes that reduce frame time consistently without a visible regression or a worse p99. Recheck the bottleneck after each batch.

## Measuring a change

Use the [manual Windows workflow](../.github/workflows/build.md) for release builds and the [installation guide](../README.md) for game setup. Use the regular build for final timings. Warm shaders and caches, disable the frame cap and VSync for throughput comparisons, and keep latency settings constant.

| Scene | What to inspect |
| --- | --- |
| Rostok or Rookie Village with NPCs in view | Dynamic sorting, `UpdateCL`, bones, job waits |
| Great Swamps or Zaton with a large grass radius | Grass sorting, eligible tiles, query draws, GPU geometry time |
| Red Forest with long sight lines | Tree constants, draw counts, sun shadows |
| Pripyat interiors and doorways | Multiple portal paths into the same sector, wall coverage |
| Night settlement and a nearby empty area | Light faces, contact shadow slots, shadow cache hits |
| Heavy rain, then falling rain density | Drop births, CPU spikes, splashes and collision |
| Fast camera turns and save transitions | History resets, stale visibility, frame-time spikes |

Run `frame_stats reset`, close the console, play the route, then run `frame_stats 50`. The report goes to `quark_frame_stats.txt` on the desktop. For a separate object-cost capture, run `frame_stats deep` to start a fresh window, collect the report, then toggle it off with `frame_stats deep`. Deep mode adds timing overhead per object. QUARK-PANEL's detailed THREADS view breaks down passes and draw calls.

For a live console switch, the existing A/B command can test the current forward visibility cache.

```text
frame_ab 60 r__forward_visibility_reuse 1 | r__forward_visibility_reuse 0
```

Close the console and leave the game unpaused. The command alternates states, excludes the start of each segment, restores A and writes `quark_frame_ab.txt` on the desktop. Compare median, p95 and p99 frame time in milliseconds. This example measures the existing switch. To isolate A1, compare baseline and changed builds with reuse enabled in both. Use the same approach for other changes without a live switch.

`frame_stats` measures CPU stages. Child timings are included in parent totals. A shorter render submission time alone cannot establish GPU savings. Use a GPU capture with pass timings for B1 and D, and Tracy for CPU hot paths and worker waits. See `src/xrEngine/xr_ioc_cmd.cpp:1110`, `src/xrEngine/frame_stats.h:14`, `src/xrEngine/frame_stats.cpp:635` and `src/xrEngine/device.cpp:2092`.

## Batch A — Remove repeated CPU work

| Change | Commit | What to check |
| --- | --- | --- |
| A1. Reuse the opaque lighting candidate and skip the forward query and sort on a cache hit | `f6927fe` | Compare `render_main/q_frustum` and `render_main/sort_dynamic`. Check transparency, lighting, empty lists, depth prefill, fast turns and the second viewport. |
| A2. Sort near and tiled grass ranges independently | `176cc2d` | Compare slot order, tile boundaries, overdraw and CPU time as the camera crosses a band edge. |
| A3. Build occlusion boxes only for eligible grass tiles | `4743bd2` | Compare uploaded vertices and draw counts in sparse and dense fields. Check near grass and rapid movement. |
| A4. Swap the merged crow queue into the update workload | `49755ab` | Check update order in both modes, parent and child updates, callback requeueing and deferred destruction. |

## Batch B — Skip unused effects and repeated setup

### B1. Skip empty local contact shadows

`phase_ssfx_sss_ext` in `src/Layers/xrRender/rendertarget_phase_blur.cpp` checks the eight slots after refresh and removal. Empty frames skip two shadow draws, two texture copies and the combine draw. The empty state uses white output and neutral history for both groups. Directional contact shadows are independent.

**Check.** Capture empty, partially occupied and full scenes. Move from zero to one light and back, cross the range threshold, toggle local shadows, reload a save and change DLSS resolution. Check both groups for stale shadows or a flash on the first active frame.

### B2. Reuse fullscreen geometry

Each horizontal and vertical blur pair shares one quad. The three active local shadow draws share another. This reduces vertex buffer maps from six to three for blur and from three to one for active local shadows. All six blur draws and their shader inputs remain in use.

**Check.** Compare map counts and CPU submission time. Inspect image edges and texture alignment after resizing and changing DLSS presets.

### B3. Share rain parameters within a view

`dxRainRender::Render` and `CEffect_Rain::Born` share the wind, gust, camera origin and speed factors across new and respawning drops. Each drop keeps its random position, direction, speed and collision query. The vertex reservation covers all live drops while density falls.

**Check.** Measure CPU time during rain onset, sustained rain, falling density and fast camera movement. Check splashes, indoor cover and moving objects.

### B4. Order local shadow candidates by priority and distance

When filling free slots, lights whose range contains the camera come first. Within each priority, nearer lights come first. This fixes the invalid sort comparator and can change which lights receive contact shadows. Existing slots persist between refreshes.

**Check.** Compare more than eight eligible lights with mixed priorities and equal distances. Check selection as the camera crosses a light's range. Separate selection changes from B1 timing comparisons.

## Batch C — Reduce repeated scene submission work

### C1. Cache packed bone matrices per pose revision

`src/Layers/xrRender/SkeletonX.cpp:35`, `:61`, `:132`, `:211` in `upload_bone_palette` and `CSkeletonX::_Render`.

Hardware-skinned submeshes transpose the first `RMS_bonecount` parent matrices into three vectors per bone before comparing the result with the constant buffer. Shaders that consume motion history can repeat that work for the previous pose. Existing upload suppression saves driver work after packing.

**Change.** Reuse packed prefixes on the parent skeleton across compatible submeshes and passes. Track actual pose changes, including same-frame recalculation. Keep current and previous palettes separate. Preserve the once-per-frame history advance, missing-constant fast path and custom shader destinations. Bound extra storage to skeletons that benefit.

**Check.** Compare matrices packed per pose, CPU time, constant-buffer bytes and memory use. Test animated crowds, multiple submeshes, shadows drawn before opaque geometry, motion vectors on and off, and pose changes within a frame.

### C2. Bind shared tree animation constants once per compatible binding

`src/Layers/xrRender/FTreeVisual.cpp:171` and `src/Layers/xrRender/R_Backend_tree.cpp:7`.

`tvs.calculate()` already runs once per frame. Each tree still submits wind, wave, previous wind and wave, quantization constants and up to four bender data ranges. Equality checks can suppress GPU uploads while CPU dispatch and comparisons remain.

**Change.** Reuse these values for a compatible frame and constant-table binding. Invalidate when another pass writes the same ranges or the binding changes. Keep transforms and the tree's `c_scale`, `c_bias` and sun coefficients per instance.

**Check.** Compare tree CPU submission cost and constant updates in a forest. Inspect per-tree lighting, wind, previous-frame movement, interactive vegetation and shadows.

### C3. Share candidate collection across point-light faces

`src/Layers/xrRenderPC_R4/r2_R_lights.cpp:149`, `:219`, `:405`, `:612`.

A point light can export six shadow faces. Static casters already have a cache and workers gather faces. Each surviving face still traverses portals, queries dynamic spatials and searches its sector list for each candidate.

**Change.** Profile surviving face counts first. For lights with several expensive faces, try one conservative dynamic query per parent light and classify candidates against each face. Retain independent portal frustums, per-face ordering and the existing static cache. Consider indexed sector lookup only for long sector lists. Local grass candidate generation at `src/Layers/xrRender/DetailManager.cpp:925` is relevant only with local grass shadows enabled. See the gate at `r2_R_lights.cpp:14`.

**Check.** Compare `fsLightTraverse`, visible faces, empty maps, cache reuse and shadow draw counts. Inspect moving lights, sector boundaries, offscreen contributions, GI and volumetrics. A broad parent query may lose when only one face survives.

## Batch D — Reduce GPU memory traffic

### D2. Rotate extended contact shadow history

`src/Layers/xrRender/rendertarget_phase_blur.cpp:831`, `:859`, `src/Layers/xrRenderPC_R4/blender_blur.cpp:425` and `src/Layers/xrRenderPC_R4/r4_rendertarget.cpp:694`.

Each of the two light groups samples its old history and copies the new result out of a shared temporary surface. The combine pass reads both new histories and writes to the temporary surface consumed by lighting.

**Change.** After B1, measure busy scenes. Explore rotating the roles of the three compatible targets across draws so a completed group's previous surface becomes available for the next write. Update every affected shader binding and keep reads and writes disjoint. Account for the neutral output and history reset rules from B1.

**Check.** Verify both groups independently and together, including lights changing slot groups. Inspect the GPU capture for copy removal, binding hazards and correct lighting inputs.

### D3. Generate only required blur levels

`src/Layers/xrRenderPC_R4/r4_rendertarget_phase_combine.cpp:601`, `src/Layers/xrRender/rendertarget_phase_blur.cpp:10` and `src/Layers/xrRenderPC_R4/blender_bloom_build.cpp:165`.

The main viewport runs six blur draws, horizontal and vertical at half, quarter and eighth display dimensions. SSFX bloom consumes half resolution. Combine, night vision, depth of field and mod shaders can consume other levels. Fog scattering also uses blur targets as scratch space.

**Change.** Establish the deepest required level from active shader variants and their actual inputs. Stop at that level only when all later consumers are accounted for. Keep the full chain for unknown mod dependencies. Treat moving blur to internal rendering resolution as a separate quality experiment.

**Check.** Use a GPU capture to identify sampled levels with different bloom, fog, night vision and depth-of-field settings. Check the second viewport, custom shaders, display scaling and odd resolutions.

## Batch E — Larger renderer changes

### E1. Preserve independent portal masks in a shared static walk

`src/Layers/xrRenderPC_R4/r4_R_render.cpp:22`, `src/Layers/xrRender/r__dsgraph_build.cpp:1481`, `:1530`, `:1692`.

A sector visible through several portals becomes a single worker item that walks the root once per frustum. The HOM can reuse visibility results, but hierarchy traversal still repeats. The experimental visibility path is hard-disabled because reduced masks caused stale or missing G-buffer fragments.

**Change.** Keep the existing gate disabled while exploring a traversal that propagates a separate surviving plane mask for every applicable frustum. Reject a subtree only if all frustums reject it. Preserve first-acceptance behavior, ordering and thread ownership of visibility data.

**Check.** Compare accepted visual IDs and G-buffer images against the current per-frustum path. Walk through doorways and overlapping portal views. Look for missing walls and light or dark patches. Measure worker balance and hierarchy visits before considering activation.

### E2. Instance compatible trees

`src/Layers/xrRender/FTreeVisual.cpp:171`, `:281`, `:330`.

Repeated tree geometry is submitted per visual. If draw submission remains expensive after C2, group compatible opaque instances by geometry, material, shader permutation, LOD and pass. Stream per-instance transforms and lighting, then draw with `DrawIndexedInstanced`. Preserve culling, animation history and shadow variants. Keep incompatible custom materials on their existing path.

**Check.** Compare draw counts, CPU time, GPU time, instance bytes and overdraw. Check LOD boundaries, wind, lighting variation and shadow silhouettes.

### E3. Stream grass instances outside constant buffers

`src/Layers/xrRenderDX10/dx10DetailManager_VS.cpp:678`, `:704`, `:762` and `src/Layers/xrRenderDX10/dx10ConstantBuffer.cpp:88`.

Workers already pack grass and the renderer caches upload data. The final path still copies packed rows and extra data into constant-buffer batches and breaks batches on predicate changes.

**Change.** Prototype a streaming instance buffer for one compatible grass shader family. Retain distance bands, tile predicates, alpha and fade rules, benders, motion history and shadow selection. Reuse data across passes only where the per-pass filtering and scale agree. Check shader pack compatibility before expanding support.

**Check.** Compare `fcCBufferUploads`, `fcCBufferBytes`, draw counts, driver CPU cost and GPU time against the current path. Inspect dense grass in motion, tile boundaries, sun cascades and local shadows.

## Profile first — Simulation

### P1. Combine compatible NPC visual memory cleanup passes

`src/xrGame/visual_memory_manager.cpp:1118` in `CVisualMemoryManager::update`.

The update expires visibility, adds observations, resets stale partial observations and removes offline entries. The Lua path takes a pointer snapshot and rebuilds observer context because callbacks can mutate state. Index caches already invalidate conditionally on removal.

**Change.** Start with the adjacent reset and offline cleanup of `m_not_yet_visible_objects` if these loops are significant. Preserve stable survivor order, timestamps, masks and index invalidation. Keep expiration and insertion on their original sides of Lua callbacks.

**Check.** Profile a crowded scene with and without visibility callbacks. Compare observation timing, disappearance, reappearance and offline object removal.

### P2. Separate scheduler reporting from prediction if contention is measurable

`src/xrEngine/xrSheduler.cpp:185`, `:690`, `:765`.

Objects with timing history already skip class prediction. Measured callbacks can still take an exclusive lock to update class statistics, cost estimates and slow-hit counts. The code alone cannot establish contention.

**Change.** Inspect lock wait time and callback volume in Tracy. If reporting is expensive, consider batching reporting-only counters while preserving the feedback used by the current scheduling decisions. Avoid changing callback cadence on the strength of a static scan.

**Check.** Compare scheduling time, callback deferrals, heavy callbacks, worker waits and p99 frame time under the same workload. Confirm class reports and reset behavior still agree.

## Existing behavior worth preserving

- Static shadow caching, worker-side static visibility, grass packing and staggered distant sun shadows already exist. Measure remaining work before extending parallelism.
- The old query synchronization wait is gated on multiple GPUs at `src/Layers/xrRenderPC_R4/r4_R_render.cpp:530`. Grass query reads already use `D3D11_ASYNC_GETDATA_DONOTFLUSH`.
- Motion vectors also carry HUD masks. `src/Layers/xrRenderPC_R4/r4_rendertarget.cpp:55` explains why disabling TAA alone does not make the buffer disposable.
- Physics clears `st_dirty` at the end of `CPHObject::Collide` and tests the other object's flag in `CollideDynamics` at `src/xrPhysics/PHObject.cpp:129` and `:143`. A second general pair-deduplication layer has no demonstrated benefit.
- The engine already overlaps simulation and rendering and budgets sound occlusion and Lua collection. Use the actual frame and worker timings to decide whether further scheduling work is justified.
