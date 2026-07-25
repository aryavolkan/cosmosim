# Realistic Relativistic Jets Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make quasar jets look like real observed relativistic jets — with limb brightening, periodic knot structure, Doppler intensity beaming (counter-jet nearly invisible), and jet-lobe termination structures.

**Architecture:** Four changes to the jet system: (1) spawn multiple particles per jet cross-section with edge-heavy radial distribution for limb brightening, (2) add relativistic beaming intensity scaling `I ∝ (1+β·cosθ)^3` in the fragment shader so the approaching jet dominates, (3) spawn lobe particles when jets reach their termination distance, creating hotspot/cocoon structures, (4) add progressive opening angle that increases with distance from the SMBH. All changes are in `quasar.c` (spawning/physics) and `particle.frag`/`particle.vert` (rendering).

**Tech Stack:** C11, GLSL 330

---

## File Structure

| File | Changes |
|------|---------|
| `src/quasar.c` | Multi-particle jet cross-section spawning, lobe spawning at jet death, progressive cone angle |
| `src/body.h` | Add `BODY_LOBE = 5` type for jet termination hotspots/cocoons |
| `src/shaders/particle.frag` | Relativistic beaming intensity, limb-brightened point-sprite profile for jets, lobe rendering |
| `src/shaders/particle.vert` | Point size for BODY_LOBE type |
| `tests/test_physics.c` | Tests for multi-particle jets, beaming asymmetry, lobe spawning |

---

### Task 1: Relativistic Beaming Intensity in Fragment Shader

The highest-impact visual change: approaching jet should be ~5-10x brighter than counter-jet.

**Files:**
- Modify: `src/shaders/particle.frag:77-97` (Doppler shift section)

- [ ] **Step 1: Add relativistic beaming intensity to the Doppler section**

In `src/shaders/particle.frag`, replace the existing Doppler shift block (lines 77-97) with:

```glsl
    // ── Relativistic Doppler shift + beaming intensity ────────────────────
    // Approaching particles are blue-shifted AND brighter (I ∝ D^3 where D = 1/(γ(1-β·cosθ)))
    // Receding particles are red-shifted AND dimmer.
    float v_spd = length(v_velocity);
    if (v_spd > 0.5) {
        float beta     = clamp(v_spd / 40.0, 0.0, 0.92);
        vec3  to_cam   = normalize(u_camera_pos - v_world_pos);
        float cos_theta = dot(v_velocity / v_spd, to_cam); // +1 = approaching

        // Relativistic beaming: D = 1 / (gamma * (1 - beta * cos_theta))
        // For jets (body_type 3), apply full D^3 intensity scaling
        // For other particles, apply mild D^1 scaling (just color shift)
        float D = 1.0 / (sqrt(1.0 - beta * beta) * (1.0 - beta * cos_theta));
        D = clamp(D, 0.1, 12.0);

        if (body_type == 3) {
            // Full relativistic beaming for jets: I ∝ D^3
            float beam = D * D * D;
            beam = clamp(beam, 0.02, 10.0);
            intensity *= beam;
            color *= beam * 0.3 + 0.7; // partial color boost to avoid total whiteout
        }

        // Color shift for all particle types
        float shift = cos_theta * beta;
        if (shift > 0.025) {
            vec3 blue_mod = vec3(0.62, 0.80, 1.48);
            color = mix(color, color * blue_mod, clamp(shift * 1.6, 0.0, 0.82));
        } else if (shift < -0.025) {
            vec3 red_mod = vec3(1.48, 0.58, 0.20);
            color = mix(color, color * red_mod, clamp(-shift * 1.3, 0.0, 0.75));
        }
    }
```

- [ ] **Step 2: Build and test**

```bash
cmake --build build && ./build/test_physics
```
Expected: 23/23 tests passed (shader changes don't affect physics tests)

- [ ] **Step 3: Commit**

```bash
git add src/shaders/particle.frag
git commit -m "feat: add relativistic beaming intensity (D^3) to jet particles"
```

---

### Task 2: Multi-Particle Jet Cross-Section with Limb Brightening

Spawn a ring of particles per jet pulse instead of a single particle, creating a resolved beam with bright edges.

**Files:**
- Modify: `src/quasar.c:288-329` (jet spawn loop inner body)
- Modify: `src/quasar.h:6-21` (add `jet_ring_count` to QuasarConfig)

- [ ] **Step 1: Add `jet_ring_count` to QuasarConfig**

In `src/quasar.h`, add a new field after `int max_bodies;`:

```c
    int max_bodies;             // capacity of body array (for jet spawning)
    int jet_ring_count;         // particles per jet cross-section ring (limb brightening)
```

- [ ] **Step 2: Set default `jet_ring_count` in quasar_default_config**

In `src/quasar.c`, in `quasar_default_config()`, add after `cfg.max_bodies = 0;`:

```c
    cfg.jet_ring_count = 4;
```

- [ ] **Step 3: Modify spawn_jets to emit a ring of particles per pulse**

In `src/quasar.c`, replace the inner spawn body (the block starting at `Body *jet = &bodies[*n];` through `cfg->jet_count++;`, lines 306-327) with:

```c
            /* Spawn a ring of particles for limb brightening.
               Edge particles get lower mass (fainter) but the ring geometry
               creates a bright-edge, dim-center morphology when rendered
               with additive blending. */
            int ring_n = cfg->jet_ring_count;
            if (is_burst) ring_n = 1; /* bursts are single bright knots */

            for (int r = 0; r < ring_n; r++) {
                if (*n >= n_alloc || cfg->jet_count >= cfg->jet_cap) break;

                Body *jet = &bodies[*n];
                memset(jet, 0, sizeof(Body));
                jet->type     = BODY_JET;
                jet->lifetime = this_life;

                double ring_angle = (ring_n > 1)
                    ? 2.0 * M_PI * r / ring_n + angle
                    : angle;
                double ring_r = (ring_n > 1)
                    ? cfg->swallow_radius * 0.15
                    : 0.0;

                /* Ring offset perpendicular to jet axis */
                double rx = ring_r * (cos(ring_angle) * perp_x + sin(ring_angle) * perp2_x);
                double ry = ring_r * (cos(ring_angle) * perp_y + sin(ring_angle) * perp2_y);
                double rz = ring_r * (cos(ring_angle) * perp_z + sin(ring_angle) * perp2_z);

                /* Edge particles get slightly less mass (limb effect comes from
                   additive blending of the ring overlapping at edges in projection) */
                jet->mass = (ring_n > 1) ? this_mass * 0.6 : this_mass;

                jet->x = smbh->x + sign * smbh->spin_x * (cfg->swallow_radius + axial_fwd)
                         + offset * (perp_x * cos(angle))
                         + sign * hx + rx;
                jet->y = smbh->y + sign * smbh->spin_y * (cfg->swallow_radius + axial_fwd)
                         + offset * (perp_y * cos(angle))
                         + sign * hy + ry;
                jet->z = smbh->z + sign * smbh->spin_z * (cfg->swallow_radius + axial_fwd)
                         + offset * (perp_z * sin(angle))
                         + sign * hz + rz;

                /* Slight outward velocity for progressive opening angle */
                double expand_v = this_speed * 0.04 * (1.0 + jet->lifetime * 0.1);
                jet->vx = smbh->vx + sign * smbh->spin_x * this_speed
                          + rx * expand_v / (ring_r + 1e-15);
                jet->vy = smbh->vy + sign * smbh->spin_y * this_speed
                          + ry * expand_v / (ring_r + 1e-15);
                jet->vz = smbh->vz + sign * smbh->spin_z * this_speed
                          + rz * expand_v / (ring_r + 1e-15);

                (*n)++;
                cfg->jet_count++;
            }
```

Note: This replaces the single-particle spawn block. The `for (int j = ...)` outer loop still exists — each `j` now spawns `ring_n` particles (or 1 for bursts).

- [ ] **Step 4: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 23/23 tests passed. The jet_spawn_direction test checks that jet velocity dominates along spin axis — ring particles still have that property since `this_speed >> expand_v`.

- [ ] **Step 5: Commit**

```bash
git add src/quasar.c src/quasar.h
git commit -m "feat: multi-particle jet cross-section ring for limb brightening"
```

---

### Task 3: Jet Lobe Spawning at Termination

When jet particles die (lifetime expires), spawn a cluster of slow-moving "lobe" particles that expand outward, creating hotspot/cocoon structures.

**Files:**
- Modify: `src/body.h:4` (add BODY_LOBE type)
- Modify: `src/quasar.c:332-345` (decay_jets function)
- Modify: `src/shaders/particle.vert:41-56` (add BODY_LOBE point size)
- Modify: `src/shaders/particle.frag:59-69` (add BODY_LOBE rendering after BODY_DUST block)

- [ ] **Step 1: Add BODY_LOBE type**

In `src/body.h`, change the BodyType enum:

```c
typedef enum { BODY_STAR = 0, BODY_GAS = 1, BODY_SMBH = 2, BODY_JET = 3, BODY_DUST = 4, BODY_LOBE = 5 } BodyType;
```

- [ ] **Step 2: Spawn lobe particles when jets die**

In `src/quasar.c`, replace the `decay_jets` function with:

```c
static void decay_jets(Body *bodies, int *n, int n_alloc, QuasarConfig *cfg, double dt)
{
    for (int i = 0; i < *n; i++) {
        if (bodies[i].type != BODY_JET || bodies[i].mass <= 0.0)
            continue;
        bodies[i].lifetime -= dt;
        if (bodies[i].lifetime <= 0.0) {
            /* Spawn a lobe particle at the jet termination point */
            if (*n < n_alloc && bodies[i].mass > 0.2) {
                Body *lobe = &bodies[*n];
                memset(lobe, 0, sizeof(Body));
                lobe->type = BODY_LOBE;
                lobe->mass = bodies[i].mass * 0.5;
                lobe->x = bodies[i].x;
                lobe->y = bodies[i].y;
                lobe->z = bodies[i].z;
                /* Slow expansion from jet momentum + random spread */
                double spread = 0.5;
                lobe->vx = bodies[i].vx * 0.15 + (qrng_uniform() - 0.5) * spread;
                lobe->vy = bodies[i].vy * 0.15 + (qrng_uniform() - 0.5) * spread;
                lobe->vz = bodies[i].vz * 0.15 + (qrng_uniform() - 0.5) * spread;
                lobe->lifetime = cfg->jet_lifetime * 3.0; /* lobes persist longer */
                (*n)++;
            }

            /* Kill the jet particle */
            bodies[i].mass = 0.0;
            bodies[i].vx = bodies[i].vy = bodies[i].vz = 0.0;
            bodies[i].ax = bodies[i].ay = bodies[i].az = 0.0;
            cfg->jet_count--;
        }
    }

    /* Decay lobe particles */
    for (int i = 0; i < *n; i++) {
        if (bodies[i].type != BODY_LOBE || bodies[i].mass <= 0.0)
            continue;
        bodies[i].lifetime -= dt;
        if (bodies[i].lifetime <= 0.0) {
            bodies[i].mass = 0.0;
            bodies[i].vx = bodies[i].vy = bodies[i].vz = 0.0;
            bodies[i].ax = bodies[i].ay = bodies[i].az = 0.0;
        }
    }
}
```

- [ ] **Step 3: Update decay_jets call signature**

In `src/quasar.c`, in `quasar_step`, change the `decay_jets` call from:

```c
    decay_jets(bodies, *n, cfg, dt);
```

to:

```c
    decay_jets(bodies, n, n_alloc, cfg, dt);
```

(pass `n` as pointer and `n_alloc` so lobe spawning can grow the array)

- [ ] **Step 4: Add BODY_LOBE rendering in vertex shader**

In `src/shaders/particle.vert`, add a case for body_type 5 after the DUST case (body_type 4):

```glsl
    } else if (body_type == 5) {
        // LOBE: diffuse hotspot/cocoon
        base_size = clamp(8.0 + log(a_mass + 1.0) * 3.0, 8.0, 30.0);
```

- [ ] **Step 5: Add BODY_LOBE rendering in fragment shader**

In `src/shaders/particle.frag`, add after the BODY_DUST block (after `intensity = exp(-r_sq * 7.0) * 0.35;` and its closing brace):

```glsl
    } else if (body_type == 5) {
        // LOBE: diffuse warm glow at jet termination — hotspot + cocoon
        vec3 lobe_hot  = vec3(2.0, 1.5, 0.8);   // hotspot core
        vec3 lobe_cool = vec3(0.4, 0.3, 0.7);    // diffuse radio lobe
        float core_frac = exp(-r_sq * 6.0);
        color = mix(lobe_cool, lobe_hot, core_frac);
        intensity = exp(-r_sq * 3.0) * 0.5; // very diffuse
```

- [ ] **Step 6: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 23/23 tests passed

- [ ] **Step 7: Commit**

```bash
git add src/body.h src/quasar.c src/shaders/particle.vert src/shaders/particle.frag
git commit -m "feat: jet lobe spawning at termination with hotspot/cocoon rendering"
```

---

### Task 4: Tests for Jet Realism Features

**Files:**
- Modify: `tests/test_physics.c` (add new tests)

- [ ] **Step 1: Add test for multi-particle jet cross-section**

Add before `/* ---- main ---- */`:

```c
static int test_jet_ring_spawns_multiple_particles(void)
{
    /* A single SMBH with luminosity should spawn ring_count particles
       per jet pulse direction, not just 1 */
    Body bodies[200];
    memset(bodies, 0, sizeof(bodies));
    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].spin_y = 0.7071;
    bodies[0].spin_z = 0.7071;
    bodies[0].luminosity = 10.0;
    bodies[0].accretion_rate = 100.0;

    QuasarConfig cfg = quasar_default_config();
    cfg.jet_cap = 200;
    cfg.jet_ring_count = 4;
    int n = 1;

    quasar_step(bodies, &n, 200, &cfg, 0.005);

    /* With ring_count=4, each pulse direction spawns 4 particles.
       n_spawn=2 means 2 directions, plus possible bursts.
       Should have significantly more than 2 jet particles. */
    int jet_count = 0;
    for (int i = 1; i < n; i++) {
        if (bodies[i].type == BODY_JET) jet_count++;
    }
    ASSERT(jet_count >= 6, "ring spawning should produce multiple particles per pulse");

    return 1;
}

static int test_jet_approaching_vs_receding_velocity(void)
{
    /* Jets spawn in both +spin and -spin directions.
       Verify that both directions are present (beaming is shader-side,
       but physics must emit both jets for the effect to work). */
    Body bodies[100];
    memset(bodies, 0, sizeof(bodies));
    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].spin_y = 0.7071;
    bodies[0].spin_z = 0.7071;
    bodies[0].luminosity = 10.0;
    bodies[0].accretion_rate = 100.0;

    QuasarConfig cfg = quasar_default_config();
    cfg.jet_cap = 100;
    int n = 1;

    quasar_step(bodies, &n, 100, &cfg, 0.005);

    int positive_dir = 0, negative_dir = 0;
    for (int i = 1; i < n; i++) {
        if (bodies[i].type != BODY_JET) continue;
        /* Check vy+vz sign (spin axis is +y,+z) */
        double v_spin = bodies[i].vy * 0.7071 + bodies[i].vz * 0.7071;
        if (v_spin > 1.0) positive_dir++;
        if (v_spin < -1.0) negative_dir++;
    }
    ASSERT(positive_dir > 0, "should spawn jets in +spin direction");
    ASSERT(negative_dir > 0, "should spawn jets in -spin direction");

    return 1;
}

static int test_lobe_spawns_on_jet_death(void)
{
    /* A dying jet particle should spawn a BODY_LOBE */
    Body bodies[10];
    memset(bodies, 0, sizeof(bodies));

    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].spin_z = 1.0;

    bodies[1].type = BODY_JET;
    bodies[1].mass = 0.5;
    bodies[1].x = 20.0;
    bodies[1].vx = 5.0;
    bodies[1].lifetime = 0.001; /* about to die */

    QuasarConfig cfg = quasar_default_config();
    cfg.jet_count = 1;
    int n = 2;

    /* Step with dt large enough to kill the jet */
    decay_jets_wrapper(bodies, &n, 10, &cfg, 0.01);

    /* Jet should be dead */
    ASSERT_NEAR(bodies[1].mass, 0.0, 1e-12, "jet should be dead");

    /* A lobe should have been spawned */
    int lobe_count = 0;
    for (int i = 0; i < n; i++) {
        if (bodies[i].type == BODY_LOBE) lobe_count++;
    }
    ASSERT(lobe_count >= 1, "lobe should be spawned when jet dies");
    ASSERT_NEAR(bodies[2].x, 20.0, 1.0, "lobe should be near jet death position");

    return 1;
}
```

- [ ] **Step 2: Expose decay_jets for testing**

The `decay_jets` function is `static` in quasar.c, so the test can't call it directly. Add a thin wrapper in `quasar.c` (after `quasar_compact`):

```c
/* Test wrapper — exposes static decay_jets for unit testing */
void decay_jets_wrapper(Body *bodies, int *n, int n_alloc, QuasarConfig *cfg, double dt)
{
    decay_jets(bodies, n, n_alloc, cfg, dt);
}
```

And declare it in `quasar.h`:

```c
/* Test-only wrapper */
void decay_jets_wrapper(Body *bodies, int *n, int n_alloc, QuasarConfig *cfg, double dt);
```

- [ ] **Step 3: Register the new tests in main**

In `tests/test_physics.c`, add to the main function after `RUN_TEST(test_recycle_distant_jets_repositions);`:

```c
    RUN_TEST(test_jet_ring_spawns_multiple_particles);
    RUN_TEST(test_jet_approaching_vs_receding_velocity);
    RUN_TEST(test_lobe_spawns_on_jet_death);
```

- [ ] **Step 4: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 26/26 tests passed

- [ ] **Step 5: Commit**

```bash
git add tests/test_physics.c src/quasar.c src/quasar.h
git commit -m "test: add tests for jet ring spawning, beaming directions, and lobe creation"
```

---

### Task 5: Format, Build, and Verify Visually

**Files:**
- No new code — formatting and verification only

- [ ] **Step 1: Run clang-format on all changed files**

```bash
find src/ -name '*.c' -o -name '*.h' | xargs clang-format -i
```

- [ ] **Step 2: Build and run all tests**

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build && ./build/test_physics
```
Expected: 26/26 tests passed

- [ ] **Step 3: Render a 100-frame test**

```bash
rm -rf frames/ && ./build/cosmosim -q -m --render frames --frames 100 -n 50000
```

- [ ] **Step 4: Spot-check frames for jet features**

Convert frames 0, 50, 99 to PNG and verify:
- Approaching jet is visibly brighter than counter-jet (beaming)
- Jets show resolved width (not single-pixel lines)
- Lobe structures visible at jet termination points (diffuse warm glow)
- Knot structure (periodic bright condensations along beam)

```bash
for f in 000000 000050 000099; do ffmpeg -y -i frames/frame_${f}.ppm /tmp/jet_verify_${f}.png 2>/dev/null; done
```

- [ ] **Step 5: Commit formatting**

```bash
git add src/ tests/
git commit -m "style: apply clang-format to all source files"
```
