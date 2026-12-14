# Quark Engine FPS findings and implementation batches

**Start with A1 in a crowded scene.** The default forward visibility cache still leaves a second spatial query and distance sort on the render thread. If a GPU capture shows that screen-space passes dominate, start with B1 instead.

This is a static source review of revision `a11dbd05b114`, targeting `DX11-AVX | x64` with Anomaly and GAMMA. All 18 proposals are open. The plan separates contact shadow work into skipping empty passes (B1) and reducing copies on active frames (D2). No engine changes, game runs or performance measurements accompanied this review. Priorities and risk assessments are estimates. Line numbers refer to the reviewed revision. Check the named functions against the current branch before starting work.

## Suggested order

| Batch | Work in suggested order | Primary benefit | Main risk |
| --- | --- | --- | --- |
| A | A1 forward query, A2 grass sorting, A3 grass predicates, A4 object lists | Less CPU work at current quality | Reusing state across views or changing order |
| B | B1 empty contact shadows, B2 fullscreen geometry, B3 rain | Fewer GPU passes and driver calls, less CPU work in rain | Stale history and shader compatibility |
| C | C1 bone palettes, C2 tree constants, C3 local light queries | Lower submission cost in crowds, forests and settlements | Cache invalidation and shadow coverage |
| D | D1 native TAA, D2 contact shadow history, D3 blur levels | Lower GPU bandwidth and pixel cost | Temporal artifacts and mod shader inputs |
| E | E1 portal visibility, E2 tree instancing, E3 grass instance buffers | Larger reductions in traversal and draw calls | Rendering correctness and material compatibility |
| Profile first | P1 NPC visual memory, P2 scheduler statistics | Smoother simulation in populated areas | Changes to Lua observations or scheduling |

Treat each item as a separate experiment. Compare the same save, camera path, weather, graphics preset, resolution, upscaler and mod list. Record the revision and hardware. Keep changes that reduce frame time consistently without a visible regression or a worse p99. Recheck the bottleneck after each batch.

## Measuring a change

Use the [build guide](../BUILDING.md) for the regular and Tracy configurations and the [installation guide](../README.md) for the game setup. Use the regular build for final timings. Warm shaders and caches, disable the frame cap and VSync for throughput comparisons, and keep latency settings constant.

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

### A1. Reuse the ordered dynamic snapshot in the forward pass

`src/Layers/xrRenderPC_R4/r4_R_render.cpp:39`, `:59`, `:104`, `:315`, `:1004` in `render_main` and `render_forward`. The switch defaults to 1 in `src/Layers/xrRender/xrRender_console.cpp:207`.

The opaque pass caches visible renderables and their frustums. The forward pass still calls `q_frustum`, calculates distance keys for renderables and lights, sorts them, and copies the sorted pointers back. The cache bypass starts later, at dynamic visibility testing. The earlier ordered list also drives the rotating `uLastLTRACK` lighting update.

**Change.** On a valid same-view cache hit, reuse the opaque ordering for light tracking and the existing visibility records for submission. Consider retaining only the ordered count and the next lighting candidate if that is sufficient. Preserve the current-view entity update, tracker advancement, portal traversal and static submission. The shared `lstRenderables` scratch list can be overwritten by shadow work in `src/Layers/xrRender/r__dsgraph_render.cpp:1025`. Check snapshot lifetime and invalidate on view changes.

**Check.** Compare `render_main/q_frustum` and `render_main/sort_dynamic` in Tracy. Expect the duplicate work to disappear on a hit. Check transparent objects and lighting with reuse on and off, empty lists, depth prefill, fast turns and the second viewport.

### A2. Sort each grass distance range once

`src/Layers/xrRender/DetailManager.cpp:781` in `UpdateVisibleM`, with band definitions in `src/Layers/xrRender/DetailManager.h:322`.

With tiling active, variants 1 and 2 sort the whole list by distance and then sort the far tail again by tile distance, tile key and slot distance. Variant 0 already skips the first sort.

**Change.** Partition variants 1 and 2 at the existing final band threshold. Sort the near prefix by the current distance comparator and the far suffix by the current tile comparator. Keep tie breaks, the exact threshold and the untiled path. Compare against the original on short lists and scenes with few distant slots, where partitioning can cost more than it saves.

**Check.** Compare ordered slot IDs per band, visible counts, tile boundaries and grass CPU time while moving across a band edge. Watch for changes in overdraw. `sort_near_instances` at `src/Layers/xrRender/DetailManager.cpp:666` also computes distance twice per near instance. Its count-and-fill design avoids moving entries, so measure before adding temporary storage.

### A3. Filter grass tiles before building occlusion boxes

`src/Layers/xrRenderDX10/dx10DetailManager_VS.cpp:924` in `query_grass_tiles`, with tile construction in `src/Layers/xrRender/DetailManager.cpp:813`.

The renderer grows the predicate pool and uploads 36 vertices per tile for up to 4,096 tiles. It then skips tiles below 16,384 indices and boxes too close to the camera. Those rejected tiles already consumed CPU preparation and upload space.

**Change.** Apply the two eligibility tests before pool growth and vertex generation. Compact eligible tile indices, retain the original cap and key associations, and skip the vertex lock when none qualify. Keep previous-query lookup by tile key, both predicate pools and nonblocking `GetData`. Clear stale associations even on an empty frame.

**Check.** Compare candidate count, eligible count and uploaded vertices. Query draws should stay the same for the same inputs. Check camera-near grass, sparse fields, dense occluded fields and rapid movement. Consider a reusable cube mesh only if box preparation remains expensive.

### A4. Swap the crow update list into the workload

`src/xrEngine/xr_object_list.cpp:275` in `CObjectList::Update`.

After merging the crow queues, the engine copies the selected pointers into `m_update_workload` and clears the crow vector. In normal crow mode the source is disposable. In full active-object mode it remains authoritative.

**Change.** Clear the previous workload and swap buffers with the merged crow vector in crow mode. Keep the snapshot copy for `objects_active`. Preserve the separate flag-reset pass before `SingleUpdate` so callbacks can schedule objects for the next frame.

**Check.** Compare `CObjectList/Copy update workload` and update order with both modes, including parent-child updates, requeueing during callbacks and deferred destruction. Expect a small gain unless the workload is large.

## Batch B — Skip unused effects and repeated setup

### B1. Skip local contact shadows with no active light slots

`src/Layers/xrRenderPC_R4/r4_R_render.cpp:879`, `src/Layers/xrRender/rendertarget_phase_blur.cpp:616`, `:829`, `:857`, `:880`, and `src/Layers/xrRenderPC_R4/blender_blur.cpp:418`.

With SSFX SSS installed, `ps_ssfx_sss_quality.w > 0` and the main viewport active, `phase_ssfx_sss_ext` draws two screen-sized shadow passes, copies both results and combines them. This happens even when all eight slots are empty. Selection runs periodically and occupied slots persist between refreshes.

**Change.** Determine occupancy after slot maintenance, including removals. Skip the draws and copies if no slot contributes. Initialize or restore neutral output on entry to the empty state and reset or seed both history surfaces before they are sampled again. The disabled path at `r4_R_render.cpp:886` clears the combined target to white. Verify the neutral history values against the installed shader pack. Investigate skipping an empty group of four only after checking how the combine shader reads it.

**Check.** Capture empty, partially occupied and full scenes. Move from zero to one light and back, cross the range threshold, toggle the effect and reload a save. Check for stale shadows or a flash on the first active frame.

**Separate correctness issue.** `SortLights` at `rendertarget_phase_blur.cpp:5` combines two less-than comparisons with `&&`. This fails the strict weak ordering required by `std::sort`. Confirm intended priority and distance precedence before switching to a lexicographic comparator. Measure the empty-pass change separately because different light selection changes the workload.

### B2. Reuse fullscreen geometry

`src/Layers/xrRender/R_DStreams.cpp:46` and `src/Layers/xrRender/rendertarget_phase_blur.cpp:38`.

Each `RCache.Vertex.Lock` and `Unlock` maps and unmaps the dynamic vertex buffer. Several adjacent passes rebuild identical four-vertex quads. The six blur draws use three sizes. The three extended shadow draws use the same size.

**Change.** First reuse a single quad within consecutive compatible passes while its buffer range remains valid. For wider reuse, consider immutable geometry or a fullscreen triangle generated by `SV_VertexID`. Preserve the vertex layout, UVs, color, depth, viewport scaling and custom shader inputs.

**Check.** Compare map counts and CPU submission time. Inspect image edges and texture alignment at native resolution, with an upscaler and after resizing.

### B3. Calculate common rain parameters once per view

`src/Layers/xrRender/dxRainRender.cpp:58`, `src/xrEngine/Rain.cpp:82`, `:108`, `:143`. The live rendering loop is in `dxRainRender.cpp`.

Each `Born` call samples the same frame's wind and Perlin gust, computes trigonometric offsets, projects the camera position and calculates a common speed multiplier. Births also perform individual collision queries. Density increases can create many drops in one frame.

**Change.** Prepare the shared wind axis, offsets, camera origin and speed factors once for a render invocation that needs births. Preserve random draw order and per-drop direction, speed and collision. Reserve the target item capacity when growing. Consider reusing the normalized direction for line geometry after verifying the length assumptions. Profile collision separately before considering batched static queries.

**Check.** Measure CPU time during rain onset, sustained rain, declining density and fast camera movement. Check splash positions, indoor cover and moving objects.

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

### D1. Alternate native TAA history surfaces

`src/Layers/xrRender/rendertarget_phase_smaa.cpp:122`, `:156`, `src/Layers/xrRenderPC_R4/blender_smaa.cpp:55`, `src/Layers/xrRenderPC_R4/r4_rendertarget.cpp:671` and `src/Layers/xrRenderPC_R4/r4_rendertarget_phase_combine.cpp:669`.

Native SSFX TAA copies prepared motion data from `rt_ssfx_accum` to `rt_ssfx_taa`, then copies the blended image into `rt_ssfx_prev_frame` before sharpening. DLSS and FSR bypass this path. The preparation pass can sample the old `rt_ssfx_taa`, and sharpening reads the newly blended history.

**Change.** Alternate compatible read and write surfaces and update the named shader bindings. Preserve the old input until the draw completes, ensure sharpening sees the current result, and account for other users of shared scratch targets. Keep history seeding after load and reset. Check HDR, MSAA, resource formats and sizes before swapping anything.

For SDR without MSAA, the two copies move a logical `2 × (8 + 4) = 24` bytes per pixel including reads and writes. These estimates exclude additional history initialization and depth copies. Physical traffic depends on caching and compression.

| Resolution | MB per frame | GB/s at 120 FPS |
| --- | ---: | ---: |
| 1920 × 1080 | 49.8 | 5.97 |
| 2560 × 1440 | 88.5 | 10.62 |
| 3840 × 2160 | 199.1 | 23.89 |

**Check.** Compare GPU pass times and copy events. Test camera motion, save transitions, resizing, HDR and switching upscalers. Inspect ghosting and first-frame history.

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
