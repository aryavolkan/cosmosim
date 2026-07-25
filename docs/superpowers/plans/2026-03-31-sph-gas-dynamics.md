# SPH Gas Dynamics Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add Smoothed Particle Hydrodynamics to gas particles so they have pressure, shocks, and radiative cooling — producing visible accretion disks, shock fronts, and temperature-dependent gas rendering.

**Architecture:** New `sph.c/h` module with density estimation, pressure forces, and cooling. Reuses existing Barnes-Hut octree for neighbor finding via new `octree_find_neighbors` function. SPH forces are computed inside the integrator step (after octree build, before second kick) so they combine naturally with gravity. Only BODY_GAS particles participate — zero overhead for stars/jets.

**Tech Stack:** C11, OpenMP

---

### Task 1: Extend Body Struct with SPH Fields

**Files:**
- Modify: `src/body.h`

- [ ] **Step 1: Add SPH fields to Body struct**

In `src/body.h`, add 4 new fields after the `lifetime` field:

```c
typedef struct {
    double x, y, z;
    double vx, vy, vz;
    double ax, ay, az;
    double mass;
    BodyType type;
    double spin_x, spin_y, spin_z; // SMBH: normalized spin/jet axis
    double accretion_rate;         // SMBH: exponential avg mass inflow
    double luminosity;             // SMBH: eta_eff * accretion_rate
    double lifetime;               // JET: remaining lifetime (seconds)
    double density;                // SPH: ρ from kernel sum
    double pressure;               // SPH: P = (γ-1) * ρ * u
    double internal_energy;        // SPH: u (thermal energy per unit mass)
    double smoothing_h;            // SPH: adaptive smoothing length
} Body;
```

- [ ] **Step 2: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 26/26 tests passed (new fields are zero-initialized by calloc in existing code)

- [ ] **Step 3: Commit**

```bash
git add src/body.h
git commit -m "feat: add SPH fields (density, pressure, internal_energy, smoothing_h) to Body"
```

---

### Task 2: Octree Neighbor Finding

**Files:**
- Modify: `src/octree.c`
- Modify: `src/octree.h`
- Modify: `tests/test_physics.c`

- [ ] **Step 1: Add test for neighbor finding**

In `tests/test_physics.c`, add before `/* ---- main ---- */`:

```c
static int test_sph_neighbor_count(void)
{
    /* Place 200 particles in a uniform cube [-5, 5]^3.
       Finding neighbors within radius 3.0 of center should return
       a reasonable count (not 0, not all 200). */
    int n = 200;
    Body *bodies = calloc(n, sizeof(Body));
    for (int i = 0; i < n; i++) {
        bodies[i].x = ((double)(i % 10) / 9.0) * 10.0 - 5.0;
        bodies[i].y = ((double)((i / 10) % 10) / 9.0) * 10.0 - 5.0;
        bodies[i].z = ((double)(i / 100) / 1.0) * 10.0 - 5.0;
        bodies[i].mass = 1.0;
    }

    OctreeNode *pool = malloc(8 * n * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, n);

    int neighbors[200];
    int count = octree_find_neighbors(pool, 0, bodies, n,
                                       0.0, 0.0, 0.0, 3.0,
                                       neighbors, 200);

    ASSERT(count > 5, "should find several neighbors near center");
    ASSERT(count < 150, "should not find all particles as neighbors");

    /* Verify all returned neighbors are actually within radius */
    for (int i = 0; i < count; i++) {
        int idx = neighbors[i];
        double dx = bodies[idx].x;
        double dy = bodies[idx].y;
        double dz = bodies[idx].z;
        double dist = sqrt(dx * dx + dy * dy + dz * dz);
        ASSERT(dist <= 3.0 + 1e-10, "neighbor should be within search radius");
    }

    free(pool);
    free(bodies);
    return 1;
}
```

Register it in main:

```c
    RUN_TEST(test_sph_neighbor_count);
```

- [ ] **Step 2: Run test to verify it fails**

```bash
cmake --build build 2>&1
```
Expected: compile error — `octree_find_neighbors` not declared.

- [ ] **Step 3: Declare octree_find_neighbors in octree.h**

In `src/octree.h`, add before `#endif`:

```c
/* Find all body indices within radius of (cx,cy,cz).
   Returns count of neighbors found (capped at buf_capacity). */
int octree_find_neighbors(const OctreeNode *pool,
                          int root,
                          const Body *bodies,
                          int n,
                          double cx,
                          double cy,
                          double cz,
                          double radius,
                          int *neighbor_buf,
                          int buf_capacity);
```

- [ ] **Step 4: Implement octree_find_neighbors in octree.c**

Add at the end of `src/octree.c`:

```c
static void find_neighbors_recursive(const OctreeNode *pool,
                                     int node_idx,
                                     const Body *bodies,
                                     double cx,
                                     double cy,
                                     double cz,
                                     double radius,
                                     double radius_sq,
                                     int *neighbor_buf,
                                     int *count,
                                     int buf_capacity)
{
    const OctreeNode *node = &pool[node_idx];

    /* Check if this node's bounding box intersects the search sphere.
       Box spans [center - half_size, center + half_size] in each axis. */
    double dx = fmax(0.0, fabs(cx - node->center_x) - node->half_size);
    double dy = fmax(0.0, fabs(cy - node->center_y) - node->half_size);
    double dz = fmax(0.0, fabs(cz - node->center_z) - node->half_size);
    if (dx * dx + dy * dy + dz * dz > radius_sq)
        return;

    /* Leaf node: check the single body */
    if (node->body_index >= 0) {
        if (*count >= buf_capacity)
            return;
        const Body *b = &bodies[node->body_index];
        if (b->mass <= 0.0)
            return;
        double bx = b->x - cx;
        double by = b->y - cy;
        double bz = b->z - cz;
        if (bx * bx + by * by + bz * bz <= radius_sq) {
            neighbor_buf[*count] = node->body_index;
            (*count)++;
        }
        return;
    }

    /* Internal node: recurse into children */
    for (int c = 0; c < 8; c++) {
        if (node->children[c] >= 0 && *count < buf_capacity) {
            find_neighbors_recursive(pool, node->children[c], bodies,
                                     cx, cy, cz, radius, radius_sq,
                                     neighbor_buf, count, buf_capacity);
        }
    }
}

int octree_find_neighbors(const OctreeNode *pool,
                          int root,
                          const Body *bodies,
                          int n,
                          double cx,
                          double cy,
                          double cz,
                          double radius,
                          int *neighbor_buf,
                          int buf_capacity)
{
    (void)n;
    int count = 0;
    find_neighbors_recursive(pool, root, bodies, cx, cy, cz,
                             radius, radius * radius,
                             neighbor_buf, &count, buf_capacity);
    return count;
}
```

- [ ] **Step 5: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 27/27 tests passed

- [ ] **Step 6: Commit**

```bash
git add src/octree.c src/octree.h tests/test_physics.c
git commit -m "feat: add octree_find_neighbors for SPH neighbor search"
```

---

### Task 3: SPH Core — Density and Pressure

**Files:**
- Create: `src/sph.h`
- Create: `src/sph.c`
- Modify: `CMakeLists.txt`
- Modify: `tests/test_physics.c`

- [ ] **Step 1: Add SPH density test**

In `tests/test_physics.c`, add before `/* ---- main ---- */`:

```c
static int test_sph_density_uniform(void)
{
    /* 64 gas particles in a uniform 4x4x4 grid in [-2,2]^3.
       All densities should be approximately equal. */
    int n = 64;
    Body *bodies = calloc(n, sizeof(Body));
    int idx = 0;
    for (int ix = 0; ix < 4; ix++) {
        for (int iy = 0; iy < 4; iy++) {
            for (int iz = 0; iz < 4; iz++) {
                bodies[idx].x = -1.5 + ix * 1.0;
                bodies[idx].y = -1.5 + iy * 1.0;
                bodies[idx].z = -1.5 + iz * 1.0;
                bodies[idx].mass = 1.0;
                bodies[idx].type = BODY_GAS;
                bodies[idx].internal_energy = 1.0;
                bodies[idx].smoothing_h = 1.5;
                idx++;
            }
        }
    }

    OctreeNode *pool = malloc(8 * n * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, n);
    sph_compute_density(bodies, n, pool);

    /* All interior particles should have similar density */
    double min_rho = 1e30, max_rho = 0.0;
    int interior_count = 0;
    for (int i = 0; i < n; i++) {
        /* Skip edge particles (within 1.0 of boundary) */
        if (fabs(bodies[i].x) > 1.0 || fabs(bodies[i].y) > 1.0 || fabs(bodies[i].z) > 1.0)
            continue;
        interior_count++;
        if (bodies[i].density < min_rho) min_rho = bodies[i].density;
        if (bodies[i].density > max_rho) max_rho = bodies[i].density;
    }

    ASSERT(interior_count >= 4, "should have interior particles");
    ASSERT(min_rho > 0.0, "density should be positive");
    /* Interior densities within 30% of each other */
    ASSERT(max_rho / min_rho < 1.3, "uniform grid density should be roughly equal");

    free(pool);
    free(bodies);
    return 1;
}
```

Add `#include "sph.h"` at the top of `tests/test_physics.c` (after the existing includes).

Register: `RUN_TEST(test_sph_density_uniform);`

- [ ] **Step 2: Create sph.h**

```c
#ifndef SPH_H
#define SPH_H

#include "body.h"
#include "octree.h"

#define SPH_GAMMA (5.0 / 3.0)
#define SPH_TARGET_NEIGHBORS 32
#define SPH_MAX_NEIGHBORS 128

/* Compute density and pressure for all BODY_GAS particles using octree. */
void sph_compute_density(Body *bodies, int n, const OctreeNode *tree);

/* Compute SPH accelerations (pressure gradient + artificial viscosity).
   Adds to ax/ay/az on top of existing gravity forces. */
void sph_compute_forces(Body *bodies, int n, const OctreeNode *tree);

/* Apply radiative cooling: reduces internal_energy toward a floor. */
void sph_apply_cooling(Body *bodies, int n, double dt);

#endif
```

- [ ] **Step 3: Create sph.c with density computation**

```c
#include "sph.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ── Cubic spline kernel (M4) ──────────────────────────────────────────── */

static double kernel_W(double r, double h)
{
    double q = r / h;
    if (q > 1.0)
        return 0.0;
    double norm = 8.0 / (M_PI * h * h * h);
    if (q <= 0.5) {
        return norm * (1.0 - 6.0 * q * q + 6.0 * q * q * q);
    } else {
        double t = 1.0 - q;
        return norm * 2.0 * t * t * t;
    }
}

static double kernel_dWdr(double r, double h)
{
    double q = r / h;
    if (q > 1.0 || r < 1e-15)
        return 0.0;
    double norm = 8.0 / (M_PI * h * h * h);
    if (q <= 0.5) {
        return norm * (-12.0 * q + 18.0 * q * q) / h;
    } else {
        double t = 1.0 - q;
        return norm * (-6.0 * t * t) / h;
    }
}

/* ── Density estimation ────────────────────────────────────────────────── */

void sph_compute_density(Body *bodies, int n, const OctreeNode *tree)
{
    int neighbor_buf[SPH_MAX_NEIGHBORS];

#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic) private(neighbor_buf)
#endif
    for (int i = 0; i < n; i++) {
        if (bodies[i].type != BODY_GAS || bodies[i].mass <= 0.0)
            continue;

        double h = bodies[i].smoothing_h;
        int nn = octree_find_neighbors(tree, 0, bodies, n,
                                       bodies[i].x, bodies[i].y, bodies[i].z,
                                       h, neighbor_buf, SPH_MAX_NEIGHBORS);

        /* Adaptive smoothing: adjust h to get ~TARGET neighbors */
        if (nn < 20 && h < 50.0)
            bodies[i].smoothing_h = h * 1.2;
        else if (nn > 48 && h > 0.1)
            bodies[i].smoothing_h = h * 0.8;

        /* Compute density: ρ = Σ m_j W(r_ij, h) */
        double rho = 0.0;
        for (int k = 0; k < nn; k++) {
            int j = neighbor_buf[k];
            if (bodies[j].mass <= 0.0)
                continue;
            double dx = bodies[i].x - bodies[j].x;
            double dy = bodies[i].y - bodies[j].y;
            double dz = bodies[i].z - bodies[j].z;
            double r = sqrt(dx * dx + dy * dy + dz * dz);
            rho += bodies[j].mass * kernel_W(r, h);
        }

        if (rho < 1e-15)
            rho = 1e-15;
        bodies[i].density = rho;

        /* Equation of state: P = (γ-1) * ρ * u */
        double u = bodies[i].internal_energy;
        if (u < 1e-15)
            u = 1e-15;
        bodies[i].pressure = (SPH_GAMMA - 1.0) * rho * u;
    }
}
```

- [ ] **Step 4: Add sph.c to CMakeLists.txt**

In `CMakeLists.txt`, add `src/sph.c` to the `cosmosim_physics` library:

```cmake
add_library(cosmosim_physics STATIC
    src/octree.c
    src/integrator.c
    src/initial_conditions.c
    src/quasar.c
    src/sph.c
)
```

- [ ] **Step 5: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 28/28 tests passed

- [ ] **Step 6: Commit**

```bash
git add src/sph.h src/sph.c CMakeLists.txt tests/test_physics.c
git commit -m "feat: SPH density estimation with cubic spline kernel and adaptive smoothing"
```

---

### Task 4: SPH Forces — Pressure Gradient + Artificial Viscosity

**Files:**
- Modify: `src/sph.c`
- Modify: `tests/test_physics.c`

- [ ] **Step 1: Add pressure gradient test**

In `tests/test_physics.c`, add before `/* ---- main ---- */`:

```c
static int test_sph_pressure_gradient(void)
{
    /* Dense gas on left (x<0), sparse on right (x>0).
       After one SPH force step, interface particles should
       accelerate from dense toward sparse (positive ax). */
    int n = 40;
    Body *bodies = calloc(n, sizeof(Body));

    /* Dense region: 30 particles in [-3, 0] */
    for (int i = 0; i < 30; i++) {
        bodies[i].x = -3.0 + (double)i * 0.1;
        bodies[i].y = 0.0;
        bodies[i].z = 0.0;
        bodies[i].mass = 1.0;
        bodies[i].type = BODY_GAS;
        bodies[i].internal_energy = 1.0;
        bodies[i].smoothing_h = 0.5;
    }
    /* Sparse region: 10 particles in [0, 3] */
    for (int i = 30; i < 40; i++) {
        bodies[i].x = (double)(i - 30) * 0.3;
        bodies[i].y = 0.0;
        bodies[i].z = 0.0;
        bodies[i].mass = 1.0;
        bodies[i].type = BODY_GAS;
        bodies[i].internal_energy = 1.0;
        bodies[i].smoothing_h = 0.5;
    }

    OctreeNode *pool = malloc(8 * n * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, n);
    sph_compute_density(bodies, n, pool);

    /* Zero accelerations before computing SPH forces */
    for (int i = 0; i < n; i++)
        bodies[i].ax = bodies[i].ay = bodies[i].az = 0.0;

    sph_compute_forces(bodies, n, pool);

    /* Particles near the interface (around x=0) should be pushed rightward
       (from dense to sparse) — positive ax */
    int found_positive = 0;
    for (int i = 25; i < 35; i++) {
        if (bodies[i].ax > 0.0)
            found_positive++;
    }
    ASSERT(found_positive > 0, "pressure should push particles from dense to sparse (+x)");

    free(pool);
    free(bodies);
    return 1;
}

static int test_star_unaffected_by_sph(void)
{
    /* Stars mixed with gas should have zero SPH acceleration */
    int n = 20;
    Body *bodies = calloc(n, sizeof(Body));
    for (int i = 0; i < n; i++) {
        bodies[i].x = (double)i * 0.5;
        bodies[i].mass = 1.0;
        bodies[i].type = (i % 2 == 0) ? BODY_GAS : BODY_STAR;
        bodies[i].internal_energy = 1.0;
        bodies[i].smoothing_h = 2.0;
    }

    OctreeNode *pool = malloc(8 * n * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, n);
    sph_compute_density(bodies, n, pool);

    for (int i = 0; i < n; i++)
        bodies[i].ax = bodies[i].ay = bodies[i].az = 0.0;
    sph_compute_forces(bodies, n, pool);

    /* Stars should have zero SPH acceleration */
    for (int i = 0; i < n; i++) {
        if (bodies[i].type == BODY_STAR) {
            ASSERT_NEAR(bodies[i].ax, 0.0, 1e-12, "star ax should be zero from SPH");
            ASSERT_NEAR(bodies[i].ay, 0.0, 1e-12, "star ay should be zero from SPH");
            ASSERT_NEAR(bodies[i].az, 0.0, 1e-12, "star az should be zero from SPH");
        }
    }

    free(pool);
    free(bodies);
    return 1;
}
```

Register both: `RUN_TEST(test_sph_pressure_gradient);` and `RUN_TEST(test_star_unaffected_by_sph);`

- [ ] **Step 2: Implement sph_compute_forces**

Add to the end of `src/sph.c`:

```c
/* ── SPH forces: pressure gradient + Monaghan artificial viscosity ──── */

void sph_compute_forces(Body *bodies, int n, const OctreeNode *tree)
{
    int neighbor_buf[SPH_MAX_NEIGHBORS];

#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic) private(neighbor_buf)
#endif
    for (int i = 0; i < n; i++) {
        if (bodies[i].type != BODY_GAS || bodies[i].mass <= 0.0)
            continue;

        double h_i = bodies[i].smoothing_h;
        double rho_i = bodies[i].density;
        double P_i = bodies[i].pressure;
        double u_i = bodies[i].internal_energy;
        if (u_i < 1e-15)
            u_i = 1e-15;
        double c_i = sqrt(SPH_GAMMA * P_i / (rho_i + 1e-15));

        int nn = octree_find_neighbors(tree, 0, bodies, n,
                                       bodies[i].x, bodies[i].y, bodies[i].z,
                                       h_i, neighbor_buf, SPH_MAX_NEIGHBORS);

        double ax_sph = 0.0, ay_sph = 0.0, az_sph = 0.0;

        for (int k = 0; k < nn; k++) {
            int j = neighbor_buf[k];
            if (j == i || bodies[j].mass <= 0.0)
                continue;
            /* Only gas-gas interactions for SPH forces */
            if (bodies[j].type != BODY_GAS)
                continue;

            double dx = bodies[i].x - bodies[j].x;
            double dy = bodies[i].y - bodies[j].y;
            double dz = bodies[i].z - bodies[j].z;
            double r = sqrt(dx * dx + dy * dy + dz * dz);
            if (r < 1e-15)
                continue;

            double h_j = bodies[j].smoothing_h;
            double h_avg = 0.5 * (h_i + h_j);
            double rho_j = bodies[j].density;
            double P_j = bodies[j].pressure;
            double u_j = bodies[j].internal_energy;
            if (u_j < 1e-15)
                u_j = 1e-15;
            double c_j = sqrt(SPH_GAMMA * P_j / (rho_j + 1e-15));

            /* Monaghan artificial viscosity */
            double dvx = bodies[i].vx - bodies[j].vx;
            double dvy = bodies[i].vy - bodies[j].vy;
            double dvz = bodies[i].vz - bodies[j].vz;
            double vr = dvx * dx + dvy * dy + dvz * dz;

            double Pi_ij = 0.0;
            if (vr < 0.0) { /* particles approaching */
                double mu = h_avg * vr / (r * r + 0.01 * h_avg * h_avg);
                double c_avg = 0.5 * (c_i + c_j);
                double rho_avg = 0.5 * (rho_i + rho_j);
                double alpha_visc = 1.0;
                double beta_visc = 2.0;
                Pi_ij = (-alpha_visc * c_avg * mu + beta_visc * mu * mu) / (rho_avg + 1e-15);
            }

            /* Kernel gradient (scalar part — direction is r_hat) */
            double dWdr = kernel_dWdr(r, h_avg);
            double dWdx = dWdr * dx / r;
            double dWdy = dWdr * dy / r;
            double dWdz = dWdr * dz / r;

            /* Pressure gradient + viscosity: a = -Σ m_j (P_i/ρ_i² + P_j/ρ_j² + Π_ij) ∇W */
            double factor =
                bodies[j].mass * (P_i / (rho_i * rho_i + 1e-15) + P_j / (rho_j * rho_j + 1e-15) + Pi_ij);

            ax_sph -= factor * dWdx;
            ay_sph -= factor * dWdy;
            az_sph -= factor * dWdz;
        }

        bodies[i].ax += ax_sph;
        bodies[i].ay += ay_sph;
        bodies[i].az += az_sph;
    }
}
```

- [ ] **Step 3: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 30/30 tests passed

- [ ] **Step 4: Commit**

```bash
git add src/sph.c tests/test_physics.c
git commit -m "feat: SPH pressure gradient and Monaghan artificial viscosity forces"
```

---

### Task 5: Radiative Cooling

**Files:**
- Modify: `src/sph.c`
- Modify: `tests/test_physics.c`

- [ ] **Step 1: Add cooling test**

In `tests/test_physics.c`, add before `/* ---- main ---- */`:

```c
static int test_sph_cooling_reduces_energy(void)
{
    /* Hot gas should cool over time but not below floor */
    int n = 5;
    Body bodies[5];
    memset(bodies, 0, sizeof(bodies));
    for (int i = 0; i < n; i++) {
        bodies[i].x = (double)i;
        bodies[i].mass = 1.0;
        bodies[i].type = BODY_GAS;
        bodies[i].internal_energy = 100.0; /* very hot */
        bodies[i].density = 1.0;
    }

    double u_before = bodies[0].internal_energy;
    for (int step = 0; step < 50; step++) {
        sph_apply_cooling(bodies, n, 0.01);
    }
    double u_after = bodies[0].internal_energy;

    ASSERT(u_after < u_before, "cooling should reduce internal energy");
    ASSERT(u_after > 0.0, "energy should stay positive (floor)");

    return 1;
}
```

Register: `RUN_TEST(test_sph_cooling_reduces_energy);`

- [ ] **Step 2: Implement sph_apply_cooling**

Add to the end of `src/sph.c`:

```c
/* ── Radiative cooling ─────────────────────────────────────────────────── */

void sph_apply_cooling(Body *bodies, int n, double dt)
{
    /* Bremsstrahlung-approximation: du/dt = -Λ₀ * ρ * sqrt(u)
       Integrated implicitly to prevent negative energy. */
    double lambda0 = 0.05; /* tuned so disk forms in ~100 dynamical times */

#ifdef _OPENMP
#pragma omp parallel for schedule(static)
#endif
    for (int i = 0; i < n; i++) {
        if (bodies[i].type != BODY_GAS || bodies[i].mass <= 0.0)
            continue;

        double u = bodies[i].internal_energy;
        double rho = bodies[i].density;
        if (u < 1e-15 || rho < 1e-15)
            continue;

        /* Implicit Euler: u_new = u / (1 + dt * Λ₀ * ρ * 0.5 / sqrt(u)) */
        double denom = 1.0 + dt * lambda0 * rho * 0.5 / sqrt(u);
        double u_new = u / denom;

        /* Temperature floor: 1% of initial thermal energy */
        double u_min = 0.01;
        if (u_new < u_min)
            u_new = u_min;

        bodies[i].internal_energy = u_new;
        /* Update pressure with new energy */
        bodies[i].pressure = (SPH_GAMMA - 1.0) * rho * u_new;
    }
}
```

- [ ] **Step 3: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 31/31 tests passed

- [ ] **Step 4: Commit**

```bash
git add src/sph.c tests/test_physics.c
git commit -m "feat: SPH radiative cooling with implicit Euler and temperature floor"
```

---

### Task 6: Integrate SPH into the Simulation Loop

**Files:**
- Modify: `src/integrator.c`
- Modify: `src/integrator.h`
- Modify: `src/main.c`
- Modify: `src/initial_conditions.c`

- [ ] **Step 1: Add SPH flag to integrator_step**

In `src/integrator.h`, change the `integrator_step` signature to accept an `sph_enabled` flag:

```c
void integrator_step(Body *bodies,
                     int n,
                     double dt,
                     double G,
                     double softening,
                     double theta,
                     OctreeNode *pool,
                     int sph_enabled);

void integrator_init_accelerations(
    Body *bodies, int n, double G, double softening, double theta, OctreeNode *pool);
```

- [ ] **Step 2: Modify integrator.c to call SPH after octree build**

In `src/integrator.c`, add `#include "sph.h"` at the top, then update `integrator_step`:

```c
#include "integrator.h"
#include "sph.h"

void integrator_init_accelerations(
    Body *bodies, int n, double G, double softening, double theta, OctreeNode *pool)
{
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, n);
    octree_compute_forces(pool, 0, bodies, n, G, softening, theta);
}

void integrator_step(Body *bodies,
                     int n,
                     double dt,
                     double G,
                     double softening,
                     double theta,
                     OctreeNode *pool,
                     int sph_enabled)
{
    // Kick (half step) + Drift (full step)
    for (int i = 0; i < n; i++) {
        if (bodies[i].mass <= 0.0)
            continue;
        bodies[i].vx += 0.5 * bodies[i].ax * dt;
        bodies[i].vy += 0.5 * bodies[i].ay * dt;
        bodies[i].vz += 0.5 * bodies[i].az * dt;
        bodies[i].x += bodies[i].vx * dt;
        bodies[i].y += bodies[i].vy * dt;
        bodies[i].z += bodies[i].vz * dt;
    }

    // Recompute accelerations (gravity)
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, n);
    octree_compute_forces(pool, 0, bodies, n, G, softening, theta);

    // SPH: density + pressure forces (added on top of gravity)
    if (sph_enabled) {
        sph_compute_density(bodies, n, pool);
        sph_compute_forces(bodies, n, pool);
    }

    // Kick (half step)
    for (int i = 0; i < n; i++) {
        if (bodies[i].mass <= 0.0)
            continue;
        bodies[i].vx += 0.5 * bodies[i].ax * dt;
        bodies[i].vy += 0.5 * bodies[i].ay * dt;
        bodies[i].vz += 0.5 * bodies[i].az * dt;
    }

    // SPH cooling (after velocity update)
    if (sph_enabled) {
        sph_apply_cooling(bodies, n, dt);
    }
}
```

- [ ] **Step 3: Update all integrator_step calls in main.c**

Search for `integrator_step(` in `src/main.c` and add the `sph_enabled` argument. There are two call sites — one in the offline render loop and one in the interactive loop. Both should pass `quasar` (the int flag) as the sph_enabled argument, since SPH is enabled whenever quasar mode is on.

Change every occurrence of:
```c
integrator_step(bodies, current_n, dt, G, SOFTENING, theta, pool);
```
to:
```c
integrator_step(bodies, current_n, dt, G, SOFTENING, theta, pool, quasar);
```

- [ ] **Step 4: Add --gas-fraction CLI flag and initialize SPH fields**

In `src/main.c`, add after the `double feedback_strength` declaration:

```c
    double gas_fraction = 0.2;
```

Add CLI parsing alongside the other flags:

```c
        } else if (strcmp(argv[i], "--gas-fraction") == 0 && i + 1 < argc) {
            gas_fraction = atof(argv[++i]);
```

Pass `gas_fraction` to the initial conditions (this requires modifying the function signatures — see next step).

- [ ] **Step 5: Initialize SPH fields in initial_conditions.c**

In `src/initial_conditions.c`, in `generate_spiral_galaxy`, after the body generation loop, add SPH initialization for gas particles. The gas fraction is applied by converting a fraction of disk particles to BODY_GAS:

After the existing disk body generation loop (after line ~102 `bodies[i].az = 0.0;`), add:

```c
        /* Initialize SPH fields for all particles (zero for non-gas) */
        bodies[i].density = 0.0;
        bodies[i].pressure = 0.0;
        bodies[i].internal_energy = 0.0;
        bodies[i].smoothing_h = 0.0;
```

In `generate_quasar_galaxy`, after the "Pre-seed inner 20% as gas" loop, add SPH initialization for gas particles:

```c
    /* Initialize SPH fields for gas particles */
    double mean_spacing = disk_radius / sqrt((double)n);
    for (int i = 1; i < n; i++) {
        if (bodies[i].type == BODY_GAS) {
            double dx = bodies[i].x - cx;
            double dy = bodies[i].y - cy;
            double r = sqrt(dx * dx + dy * dy);
            if (r < 1e-10) r = 1e-10;
            double m_enc = galaxy_mass * (1.0 - exp(-r / (disk_radius / 4.0)));
            double v_circ_local = sqrt(m_enc / r);
            bodies[i].internal_energy = 0.5 * v_circ_local * v_circ_local / (SPH_GAMMA - 1.0);
            bodies[i].smoothing_h = mean_spacing * 2.0;
        }
    }
```

Add `#include "sph.h"` at the top of `initial_conditions.c` for the `SPH_GAMMA` constant.

- [ ] **Step 6: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 31/31 tests passed (existing tests pass `0` for sph_enabled via the old call sites — but we changed the signature so all callers must be updated, including tests)

If tests fail to compile, update `test_physics.c` calls to `integrator_step` to add `, 0` as the last argument.

- [ ] **Step 7: Commit**

```bash
git add src/integrator.c src/integrator.h src/main.c src/initial_conditions.c
git commit -m "feat: integrate SPH into simulation loop with gas-fraction CLI flag"
```

---

### Task 7: Rendering — Temperature-Based Gas Coloring

**Files:**
- Modify: `src/renderer.c`
- Modify: `src/shaders/particle.vert`
- Modify: `src/shaders/particle.frag`

- [ ] **Step 1: Expand upload buffer to 10 floats per body**

In `src/renderer.c`, change all occurrences of `8` in the upload buffer to `10`:

Change `n * 8` to `n * 10` in the capacity check.
Change `count * 8` to `count * 10` in the offset calculation.
Change `count * 8 * sizeof(float)` to `count * 10 * sizeof(float)` in `glBufferData`.

Add the two new fields after `upload_buf[off + 7] = (float)bodies[i].type;`:

```c
        upload_buf[off + 8] = (float)bodies[i].internal_energy;
        upload_buf[off + 9] = (float)bodies[i].density;
```

Update the comment from "8 floats per body" to "10 floats per body".

- [ ] **Step 2: Update vertex attribute layout**

In `src/renderer.c`, in `renderer_init`, the VBO layout needs to be updated for 10 floats per vertex. Find the vertex attribute setup and change stride from `8 * sizeof(float)` to `10 * sizeof(float)`.

Add two new vertex attributes:

```c
    // Attribute 4: internal_energy (1 float at offset 32)
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (void *)(8 * sizeof(float)));

    // Attribute 5: density (1 float at offset 36)
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (void *)(9 * sizeof(float)));
```

- [ ] **Step 3: Update vertex shader**

In `src/shaders/particle.vert`, add new inputs and outputs:

```glsl
layout(location = 4) in float a_internal_energy;
layout(location = 5) in float a_density;

out float v_internal_energy;
out float v_density;
```

In main(), add:
```glsl
    v_internal_energy = a_internal_energy;
    v_density = a_density;
```

Update gas point size to use density:

```glsl
    } else if (body_type == 1) {
        // GAS: size scales inversely with SPH density (compact where dense)
        float density_scale = clamp(2.0 / (log(v_density + 1.0) + 1.0), 0.5, 2.0);
        base_size = clamp(2.0 + log(a_mass + 1.0) * 1.5, 1.0, 15.0) * density_scale;
    }
```

(Replace the existing `STAR/GAS` case with separate GAS and STAR cases.)

- [ ] **Step 4: Update fragment shader gas coloring**

In `src/shaders/particle.frag`, add new varyings:

```glsl
in float v_internal_energy;
in float v_density;
```

Replace the existing `body_type == 1` (GAS) block with temperature-based coloring:

```glsl
    } else if (body_type == 1) {
        // GAS: temperature coloring from SPH internal energy
        float temp = clamp(log(v_internal_energy + 1.0) / 8.0, 0.0, 1.0);
        vec3 cold_gas  = vec3(0.2, 0.1, 0.4);   // cold: dark purple (molecular clouds)
        vec3 warm_gas  = vec3(1.0, 0.4, 0.1);   // warm: orange (HII regions)
        vec3 hot_gas   = vec3(1.5, 1.5, 2.5);   // hot: blue-white (shocked gas)
        if (temp < 0.5) {
            color = mix(cold_gas, warm_gas, temp * 2.0);
        } else {
            color = mix(warm_gas, hot_gas, (temp - 0.5) * 2.0);
        }
        float brightness_boost = u_smbh_luminosity * 0.01;
        color *= (1.0 + brightness_boost);
```

- [ ] **Step 5: Build and run tests**

```bash
cmake --build build && ./build/test_physics
```
Expected: 31/31 tests passed

- [ ] **Step 6: Commit**

```bash
git add src/renderer.c src/shaders/particle.vert src/shaders/particle.frag
git commit -m "feat: temperature-based gas rendering from SPH internal energy and density"
```

---

### Task 8: Format, Build, and Verify

**Files:**
- No new code — formatting and verification only

- [ ] **Step 1: Run clang-format**

```bash
find src/ -name '*.c' -o -name '*.h' | xargs clang-format -i
```

- [ ] **Step 2: Full rebuild and test**

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build && ./build/test_physics
```
Expected: 31/31 tests passed

- [ ] **Step 3: Quick visual test (50k particles)**

```bash
rm -rf frames/ && ./build/cosmosim -q -m --render frames --frames 50 --render-substeps 16 -n 50000
```

Check frame 0 and 49 — gas should show temperature coloring (purple/orange/white) distinct from stars.

- [ ] **Step 4: Commit formatting**

```bash
git add src/ tests/
git commit -m "style: apply clang-format after SPH implementation"
```
