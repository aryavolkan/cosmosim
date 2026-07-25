# SPH Gas Dynamics — Design Spec

## Problem

Gas particles (`BODY_GAS`) in cosmosim are collisionless — they feel gravity but have no pressure, shocks, or cooling. This means gas doesn't form accretion disks, doesn't produce bow shocks during galaxy collisions, and doesn't settle into thin structures. The visual result is a random particle cloud that looks identical to stars.

## Goal

Add Smoothed Particle Hydrodynamics (SPH) so gas particles have real pressure, shock physics, and radiative cooling. This produces:
- Visible accretion disk structure around SMBHs (thin disk with spiral density waves)
- Shock fronts and ram pressure stripping during galaxy mergers
- Temperature-dependent gas rendering (cold=purple, warm=orange, shocked=blue-white)

## Approach

Density-Entropy SPH (GADGET-2 style) with cubic spline kernel, Monaghan artificial viscosity, adaptive smoothing length, and power-law radiative cooling. Reuses the existing Barnes-Hut octree for neighbor finding.

Only `BODY_GAS` particles participate in SPH. Stars, jets, dust, lobes, and SMBHs are purely collisionless.

---

## 1. Body Extensions

Add 4 fields to the `Body` struct in `body.h`:

```c
double density;          // SPH: ρ from kernel sum
double pressure;         // SPH: P = A * ρ^γ
double internal_energy;  // SPH: u (thermal energy per unit mass)
double smoothing_h;      // SPH: adaptive smoothing length
```

Initial conditions set `internal_energy = 0.5 * v_circ^2 / (γ-1)` (virial temperature) and `smoothing_h` from mean interparticle spacing for gas particles.

CLI flag `--gas-fraction <f>` (default 0.2) controls the fraction of disk particles spawned as `BODY_GAS` instead of `BODY_STAR`.

## 2. SPH Module (`sph.c/h`)

New file pair containing all hydrodynamics.

### Public API

```c
void sph_compute_density(Body *bodies, int n, OctreeNode *tree);
void sph_compute_forces(Body *bodies, int n, OctreeNode *tree);
void sph_apply_cooling(Body *bodies, int n, double dt);
```

### SPH Kernel

Cubic spline (M4):

```
W(r, h) = (8/πh³) * { 1 - 6q² + 6q³       if 0 ≤ q ≤ 0.5
                     { 2(1 - q)³             if 0.5 < q ≤ 1
                     { 0                      if q > 1
where q = r/h
```

### Density Estimation

For each gas particle `i`, walk octree to find all particles within `h_i`:

```
ρ_i = Σ_j m_j W(|r_i - r_j|, h_i)
```

Sum runs over ALL particle types within the smoothing radius (gas feels the mass of nearby stars too, which is correct — SPH density should include all matter for pressure computation in a mixed system).

### Adaptive Smoothing Length

Target ~32 neighbors. After density computation:
- If neighbor count < 20: increase `h_i *= 1.2`
- If neighbor count > 48: decrease `h_i *= 0.8`
- Clamp to `[h_min, h_max]` where `h_min = softening * 0.5` and `h_max = softening * 20`

One adjustment per step (no convergence iteration — sufficient for real-time).

### Equation of State

Ideal gas with adiabatic index γ = 5/3:

```
P_i = (γ - 1) * ρ_i * u_i
```

Sound speed: `c_i = sqrt(γ * P_i / ρ_i)`

### SPH Forces

Pressure gradient + artificial viscosity, added to `ax/ay/az` on top of gravity:

```
a_i = -Σ_j m_j (P_i/ρ_i² + P_j/ρ_j² + Π_ij) ∇W_ij
```

### Artificial Viscosity (Monaghan 1992)

Captures shocks by adding dissipation when particles approach:

```
Π_ij = (-α * c̄_ij * μ_ij + β * μ_ij²) / ρ̄_ij    if v_ij · r_ij < 0
Π_ij = 0                                            otherwise

μ_ij = h̄_ij * (v_ij · r_ij) / (|r_ij|² + 0.01 * h̄_ij²)
```

Constants: `α = 1.0`, `β = 2.0` (standard Monaghan values). `c̄`, `ρ̄`, `h̄` are pairwise averages.

### Radiative Cooling

Bremsstrahlung-approximation cooling function:

```
du_i/dt = -Λ₀ * ρ_i * sqrt(u_i)
```

Applied after the leapfrog drift step. `Λ₀` is a tunable constant set so gas settles into a thin disk within ~100 dynamical times. Temperature floor: `u_min = 0.01 * u_initial` to prevent runaway cooling to zero.

Cooling is applied via implicit Euler to prevent negative energy:

```
u_new = max(u_min, u_old / (1 + dt * Λ₀ * ρ * 0.5 / sqrt(u_old + 1e-15)))
```

### OpenMP Parallelization

Both `sph_compute_density` and `sph_compute_forces` use `#pragma omp parallel for schedule(dynamic)` over gas particles, same pattern as `octree_compute_forces`.

## 3. Octree Neighbor Finding

Add to `octree.c/h`:

```c
int octree_find_neighbors(const OctreeNode *tree, int root,
                          const Body *bodies, int n,
                          double cx, double cy, double cz, double radius,
                          int *neighbor_buf, int buf_capacity);
```

Walks the tree recursively. For each node:
- If node bounding box doesn't intersect sphere `(cx, cy, cz, radius)`: skip
- If leaf: check distance, add to buffer if within radius
- If internal: recurse into children

Returns count of neighbors found (capped at `buf_capacity`).

## 4. Simulation Loop Integration

Current:
```
build octree → gravity → quasar step → leapfrog → render
```

New:
```
build octree → gravity → SPH density → SPH forces → quasar step → leapfrog → SPH cooling → render
```

SPH density and forces are computed AFTER gravity (they add to `ax/ay/az`). Cooling is applied AFTER the leapfrog drift (energy update is separate from momentum).

`integrator.c` is unchanged — SPH just adds extra acceleration before the kick.

## 5. Rendering

### Upload Buffer

Grows from 8 to 10 floats per body: `x, y, z, mass, vx, vy, vz, type, internal_energy, density`. For non-gas particles, `internal_energy = 0` and `density = 0`.

### Vertex Shader

New varying `v_internal_energy`. Gas point size scales inversely with density (compact in dense regions):

```glsl
float density_scale = clamp(2.0 / (log(v_density + 1.0) + 1.0), 0.5, 2.0);
base_size = clamp(2.0 + log(a_mass + 1.0) * 1.5, 1.0, 15.0) * density_scale;
```

Density is uploaded as the 10th float in the buffer (index 9). For non-gas particles it's 0.

### Fragment Shader

Gas coloring from `internal_energy` (temperature proxy):

```glsl
float temp = clamp(log(v_internal_energy + 1.0) / 8.0, 0.0, 1.0);
vec3 cold_gas  = vec3(0.2, 0.1, 0.4);   // cold: dark purple (molecular clouds)
vec3 warm_gas  = vec3(1.0, 0.4, 0.1);   // warm: orange (HII regions)
vec3 hot_gas   = vec3(1.5, 1.5, 2.5);   // hot: blue-white (shocked gas)
color = temp < 0.5
    ? mix(cold_gas, warm_gas, temp * 2.0)
    : mix(warm_gas, hot_gas, (temp - 0.5) * 2.0);
```

## 6. Performance

With 20% gas fraction (20k gas out of 100k):
- SPH density: 20k octree walks × ~32 neighbors = ~640k kernel evaluations per substep
- SPH forces: same ~640k evaluations
- Cooling: trivial (20k scalar updates)
- Total SPH cost: comparable to gravity tree walk → ~2x overall runtime

At higher gas fractions (50%), SPH cost scales linearly → ~3x overall runtime.

## 7. Testing

6 new tests:

1. **test_sph_density_uniform** — 100 gas particles in uniform cube → all densities equal within 5%
2. **test_sph_pressure_gradient** — Dense/sparse interface → particles accelerate from dense to sparse
3. **test_sph_shock_tube** — Sod shock tube → rarefaction left, shock right after 50 steps
4. **test_sph_cooling_reduces_energy** — High energy gas → energy decreases but stays above floor
5. **test_sph_neighbor_count** — Adaptive h gives 16-48 neighbors in realistic distribution
6. **test_star_unaffected_by_sph** — Stars have zero SPH acceleration

## 8. Files

| File | Action | Lines |
|------|--------|-------|
| `src/sph.c` | Create | ~700 |
| `src/sph.h` | Create | ~20 |
| `src/body.h` | Modify | +4 fields |
| `src/octree.c` | Modify | +80 (neighbor finding) |
| `src/octree.h` | Modify | +1 declaration |
| `src/main.c` | Modify | +30 (SPH calls + CLI flag) |
| `src/initial_conditions.c` | Modify | +20 (SPH field init + gas fraction) |
| `src/renderer.c` | Modify | +15 (upload buffer expansion) |
| `src/shaders/particle.vert` | Modify | +10 (density varying + point size) |
| `src/shaders/particle.frag` | Modify | +15 (temperature coloring) |
| `tests/test_physics.c` | Modify | +150 (6 tests) |
| `CMakeLists.txt` | Modify | +1 (add sph.c) |

Total: ~1050 lines of new/modified code.

## Out of Scope

- Star formation (converting cold dense gas to stars)
- Magnetic fields / MHD
- Chemical enrichment / metallicity
- Sub-grid turbulence models
- Mesh-based hydro (Eulerian/AMR)
- Dark matter halo particles
