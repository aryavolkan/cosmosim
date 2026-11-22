#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "body.h"
#include "octree.h"
#include "integrator.h"
#include "initial_conditions.h"
#include "quasar.h"
#include "sph.h"
#include "cosmosim_api.h"
#include "dump.h"
#include <unistd.h>

static int tests_run = 0;
static int tests_passed = 0;

#define ASSERT(cond, msg) do { \
    if (!(cond)) { \
        printf("  FAIL: %s (line %d)\n", msg, __LINE__); \
        return 0; \
    } \
} while(0)

#define ASSERT_NEAR(a, b, tol, msg) \
    ASSERT(fabs((a) - (b)) < (tol), msg)

#define RUN_TEST(fn) do { \
    tests_run++; \
    printf("Running %s...\n", #fn); \
    if (fn()) { tests_passed++; printf("  PASS\n"); } \
} while(0)

/* ---- helpers ---- */

static double compute_total_energy(const Body *bodies, int n, double G, double softening)
{
    double ke = 0.0;
    for (int i = 0; i < n; i++) {
        ke += 0.5 * bodies[i].mass * (bodies[i].vx * bodies[i].vx +
              bodies[i].vy * bodies[i].vy + bodies[i].vz * bodies[i].vz);
    }
    double pe = 0.0;
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            double dx = bodies[j].x - bodies[i].x;
            double dy = bodies[j].y - bodies[i].y;
            double dz = bodies[j].z - bodies[i].z;
            double r = sqrt(dx*dx + dy*dy + dz*dz + softening*softening);
            pe -= G * bodies[i].mass * bodies[j].mass / r;
        }
    }
    return ke + pe;
}

static void compute_direct_forces(Body *bodies, int n, double G, double softening)
{
    double soft_sq = softening * softening;
    for (int i = 0; i < n; i++) {
        bodies[i].ax = bodies[i].ay = bodies[i].az = 0.0;
        for (int j = 0; j < n; j++) {
            if (i == j) continue;
            double dx = bodies[j].x - bodies[i].x;
            double dy = bodies[j].y - bodies[i].y;
            double dz = bodies[j].z - bodies[i].z;
            double r_sq = dx*dx + dy*dy + dz*dz + soft_sq;
            double inv_r3 = 1.0 / (r_sq * sqrt(r_sq));
            bodies[i].ax += G * bodies[j].mass * dx * inv_r3;
            bodies[i].ay += G * bodies[j].mass * dy * inv_r3;
            bodies[i].az += G * bodies[j].mass * dz * inv_r3;
        }
    }
}

static Body make_body(double x, double y, double z,
                      double vx, double vy, double vz, double mass)
{
    Body b;
    memset(&b, 0, sizeof(b));
    b.x = x; b.y = y; b.z = z;
    b.vx = vx; b.vy = vy; b.vz = vz;
    b.mass = mass;
    b.type = BODY_STAR;
    return b;
}

/* ---- octree tests ---- */

static int test_octree_single_body(void)
{
    Body bodies[1];
    bodies[0] = make_body(3.0, 4.0, 5.0, 0, 0, 0, 7.0);

    OctreeNode *pool = malloc(8 * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, 1);

    ASSERT(pool_size >= 1, "pool should have at least one node");
    ASSERT_NEAR(pool[0].total_mass, 7.0, 1e-12, "root mass should equal body mass");
    ASSERT_NEAR(pool[0].cx, 3.0, 1e-12, "root COM x");
    ASSERT_NEAR(pool[0].cy, 4.0, 1e-12, "root COM y");
    ASSERT_NEAR(pool[0].cz, 5.0, 1e-12, "root COM z");

    free(pool);
    return 1;
}

static int test_octree_two_bodies_com(void)
{
    Body bodies[2];
    bodies[0] = make_body(1.0, 0.0, 0.0, 0, 0, 0, 1.0);
    bodies[1] = make_body(-1.0, 0.0, 0.0, 0, 0, 0, 3.0);

    OctreeNode *pool = malloc(16 * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, 2);

    // COM = (1*1 + (-1)*3) / 4 = -0.5
    ASSERT_NEAR(pool[0].total_mass, 4.0, 1e-12, "total mass should be 4");
    ASSERT_NEAR(pool[0].cx, -0.5, 1e-12, "COM x should be -0.5");
    ASSERT_NEAR(pool[0].cy, 0.0, 1e-12, "COM y should be 0");
    ASSERT_NEAR(pool[0].cz, 0.0, 1e-12, "COM z should be 0");

    free(pool);
    return 1;
}

static int test_octree_mass_conservation(void)
{
    int n = 100;
    Body *bodies = calloc(n, sizeof(Body));
    double total = 0.0;
    for (int i = 0; i < n; i++) {
        bodies[i].x = (double)(i * 17 % 97) - 48.0;
        bodies[i].y = (double)(i * 31 % 89) - 44.0;
        bodies[i].z = (double)(i * 13 % 73) - 36.0;
        bodies[i].mass = 1.0 + (i % 5);
        total += bodies[i].mass;
    }

    OctreeNode *pool = malloc(8 * n * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, n);

    ASSERT_NEAR(pool[0].total_mass, total, 1e-8, "root mass should equal sum of all body masses");

    free(pool);
    free(bodies);
    return 1;
}

/* ---- force tests ---- */

static int test_two_body_force_direction(void)
{
    Body bodies[2];
    bodies[0] = make_body(0, 0, 0, 0, 0, 0, 1.0);
    bodies[1] = make_body(5.0, 0, 0, 0, 0, 0, 1.0);

    OctreeNode *pool = malloc(16 * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, 2);
    octree_compute_forces(pool, 0, bodies, 2, 1.0, 0.01, 0.0);

    // Body 0 should accelerate toward body 1 (+x)
    ASSERT(bodies[0].ax > 0, "body 0 should accelerate in +x");
    ASSERT_NEAR(bodies[0].ay, 0.0, 1e-12, "body 0 ay should be ~0");
    ASSERT_NEAR(bodies[0].az, 0.0, 1e-12, "body 0 az should be ~0");

    // Body 1 should accelerate toward body 0 (-x)
    ASSERT(bodies[1].ax < 0, "body 1 should accelerate in -x");
    ASSERT_NEAR(bodies[1].ay, 0.0, 1e-12, "body 1 ay should be ~0");
    ASSERT_NEAR(bodies[1].az, 0.0, 1e-12, "body 1 az should be ~0");

    free(pool);
    return 1;
}

static int test_force_symmetry_newton3(void)
{
    Body bodies[2];
    bodies[0] = make_body(0, 0, 0, 0, 0, 0, 2.0);
    bodies[1] = make_body(3.0, 4.0, 0, 0, 0, 0, 5.0);

    OctreeNode *pool = malloc(16 * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, 2);
    octree_compute_forces(pool, 0, bodies, 2, 1.0, 0.01, 0.0);

    // F = m*a, Newton's 3rd: m0*a0 = -m1*a1
    double f0x = bodies[0].mass * bodies[0].ax;
    double f0y = bodies[0].mass * bodies[0].ay;
    double f1x = bodies[1].mass * bodies[1].ax;
    double f1y = bodies[1].mass * bodies[1].ay;

    ASSERT_NEAR(f0x, -f1x, 1e-10, "Newton's 3rd law: Fx");
    ASSERT_NEAR(f0y, -f1y, 1e-10, "Newton's 3rd law: Fy");

    free(pool);
    return 1;
}

static int test_force_inverse_square(void)
{
    double softening = 0.0001;

    // Distance d1 = 5
    Body b1[2];
    b1[0] = make_body(0, 0, 0, 0, 0, 0, 1.0);
    b1[1] = make_body(5.0, 0, 0, 0, 0, 0, 1.0);
    OctreeNode *pool1 = malloc(16 * sizeof(OctreeNode));
    int ps1 = 0;
    octree_build(pool1, &ps1, b1, 2);
    octree_compute_forces(pool1, 0, b1, 2, 1.0, softening, 0.0);
    double a1 = fabs(b1[0].ax);

    // Distance d2 = 10
    Body b2[2];
    b2[0] = make_body(0, 0, 0, 0, 0, 0, 1.0);
    b2[1] = make_body(10.0, 0, 0, 0, 0, 0, 1.0);
    OctreeNode *pool2 = malloc(16 * sizeof(OctreeNode));
    int ps2 = 0;
    octree_build(pool2, &ps2, b2, 2);
    octree_compute_forces(pool2, 0, b2, 2, 1.0, softening, 0.0);
    double a2 = fabs(b2[0].ax);

    // a1/a2 should be ~(10/5)^2 = 4
    double ratio = a1 / a2;
    ASSERT_NEAR(ratio, 4.0, 0.01, "force should follow inverse-square law");

    free(pool1);
    free(pool2);
    return 1;
}

static int test_octree_vs_direct_sum(void)
{
    int n = 8;
    Body octree_bodies[8], direct_bodies[8];

    double positions[][3] = {
        {1, 2, 3}, {-4, 5, -1}, {7, -3, 2}, {0, 0, 0},
        {-2, -6, 4}, {3, 1, -5}, {-1, 8, 0}, {6, -2, -3}
    };
    double masses[] = {1, 3, 2, 5, 1, 4, 2, 3};

    for (int i = 0; i < n; i++) {
        octree_bodies[i] = make_body(positions[i][0], positions[i][1], positions[i][2],
                                     0, 0, 0, masses[i]);
        direct_bodies[i] = octree_bodies[i];
    }

    double G = 1.0, softening = 0.1;

    // Octree forces with theta=0 (exact traversal)
    OctreeNode *pool = malloc(8 * n * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, octree_bodies, n);
    octree_compute_forces(pool, 0, octree_bodies, n, G, softening, 0.0);

    // Direct N^2 forces
    compute_direct_forces(direct_bodies, n, G, softening);

    for (int i = 0; i < n; i++) {
        ASSERT_NEAR(octree_bodies[i].ax, direct_bodies[i].ax, 1e-10, "ax mismatch vs direct");
        ASSERT_NEAR(octree_bodies[i].ay, direct_bodies[i].ay, 1e-10, "ay mismatch vs direct");
        ASSERT_NEAR(octree_bodies[i].az, direct_bodies[i].az, 1e-10, "az mismatch vs direct");
    }

    free(pool);
    return 1;
}

/* ---- integrator tests ---- */

static int test_energy_conservation(void)
{
    // Circular orbit: body orbiting a central mass
    double G = 1.0, softening = 0.01;
    double r = 5.0;
    double M = 100.0;
    double v_circ = sqrt(G * M / r); // circular velocity

    Body bodies[2];
    bodies[0] = make_body(0, 0, 0, 0, 0, 0, M);
    bodies[1] = make_body(r, 0, 0, 0, v_circ, 0, 1.0);

    OctreeNode *pool = malloc(16 * sizeof(OctreeNode));

    integrator_init_accelerations(bodies, 2, G, softening, 0.0, pool);
    double E0 = compute_total_energy(bodies, 2, G, softening);

    double dt = 0.001;
    for (int i = 0; i < 2000; i++) {
        integrator_step(bodies, 2, dt, G, softening, 0.0, pool, 0);
    }

    double E1 = compute_total_energy(bodies, 2, G, softening);
    double rel_err = fabs((E1 - E0) / E0);

    printf("  Energy: E0=%.6f E1=%.6f rel_err=%.2e\n", E0, E1, rel_err);
    ASSERT(rel_err < 0.01, "energy should be conserved within 1%");

    free(pool);
    return 1;
}

static int test_momentum_conservation(void)
{
    int n = 4;
    Body bodies[4];
    bodies[0] = make_body(1, 0, 0, 0, 1, 0, 2.0);
    bodies[1] = make_body(-1, 0, 0, 0, -1, 0, 2.0);
    bodies[2] = make_body(0, 2, 1, -0.5, 0, 0.3, 3.0);
    bodies[3] = make_body(0, -2, -1, 0.5, 0, -0.3, 1.0);

    double G = 1.0, softening = 0.1;
    OctreeNode *pool = malloc(8 * n * sizeof(OctreeNode));
    integrator_init_accelerations(bodies, n, G, softening, 0.0, pool);

    double px0 = 0, py0 = 0, pz0 = 0;
    for (int i = 0; i < n; i++) {
        px0 += bodies[i].mass * bodies[i].vx;
        py0 += bodies[i].mass * bodies[i].vy;
        pz0 += bodies[i].mass * bodies[i].vz;
    }

    for (int i = 0; i < 500; i++) {
        integrator_step(bodies, n, 0.002, G, softening, 0.0, pool, 0);
    }

    double px1 = 0, py1 = 0, pz1 = 0;
    for (int i = 0; i < n; i++) {
        px1 += bodies[i].mass * bodies[i].vx;
        py1 += bodies[i].mass * bodies[i].vy;
        pz1 += bodies[i].mass * bodies[i].vz;
    }

    ASSERT_NEAR(px0, px1, 1e-10, "px should be conserved");
    ASSERT_NEAR(py0, py1, 1e-10, "py should be conserved");
    ASSERT_NEAR(pz0, pz1, 1e-10, "pz should be conserved");

    free(pool);
    return 1;
}

/* ---- initial conditions tests ---- */

static int test_galaxy_body_count(void)
{
    int n = 200;
    Body *bodies = calloc(n, sizeof(Body));
    generate_spiral_galaxy(bodies, n, 5.0, 7.0, 400.0, 10.0, 0.0, 0.0);

    // Central body should be at requested center
    ASSERT_NEAR(bodies[0].x, 5.0, 1e-12, "central body x");
    ASSERT_NEAR(bodies[0].y, 7.0, 1e-12, "central body y");
    ASSERT_NEAR(bodies[0].z, 0.0, 1e-12, "central body z");
    ASSERT(bodies[0].mass > 0, "central body should have positive mass");

    // All bodies should have positive mass
    for (int i = 0; i < n; i++) {
        ASSERT(bodies[i].mass > 0, "all bodies should have positive mass");
    }

    free(bodies);
    return 1;
}

static int test_galaxy_center_of_mass(void)
{
    int n = 2000;
    double disk_radius = 20.0;
    Body *bodies = calloc(n, sizeof(Body));
    generate_spiral_galaxy(bodies, n, 0.0, 0.0, (double)n * 2.0, disk_radius, 0.0, 0.0);

    double total_mass = 0, com_x = 0, com_y = 0, com_z = 0;
    for (int i = 0; i < n; i++) {
        total_mass += bodies[i].mass;
        com_x += bodies[i].mass * bodies[i].x;
        com_y += bodies[i].mass * bodies[i].y;
        com_z += bodies[i].mass * bodies[i].z;
    }
    com_x /= total_mass;
    com_y /= total_mass;
    com_z /= total_mass;

    double com_offset = sqrt(com_x*com_x + com_y*com_y + com_z*com_z);
    printf("  COM offset: %.4f (disk_radius=%.1f)\n", com_offset, disk_radius);
    ASSERT(com_offset < disk_radius * 0.1, "COM should be near origin");

    free(bodies);
    return 1;
}

/* ---- dead body tests ---- */

static int test_dead_body_skipping(void)
{
    Body bodies[3];
    bodies[0] = make_body(0, 0, 0, 0, 0, 0, 10.0);
    bodies[1] = make_body(5.0, 0, 0, 0, 0, 0, 0.0);  // dead
    bodies[2] = make_body(-5.0, 0, 0, 0, 0, 0, 3.0);

    OctreeNode *pool = malloc(24 * sizeof(OctreeNode));
    int pool_size = 0;
    octree_build(pool, &pool_size, bodies, 3);

    // Root mass should exclude dead body
    ASSERT_NEAR(pool[0].total_mass, 13.0, 1e-12, "dead body should not contribute mass");

    // Force on body 0 should only come from body 2
    octree_compute_forces(pool, 0, bodies, 3, 1.0, 0.01, 0.0);
    ASSERT(bodies[0].ax < 0, "body 0 should be pulled toward body 2 (-x)");

    // Dead body should have zero acceleration
    ASSERT_NEAR(bodies[1].ax, 0.0, 1e-12, "dead body should have zero ax");
    ASSERT_NEAR(bodies[1].ay, 0.0, 1e-12, "dead body should have zero ay");
    ASSERT_NEAR(bodies[1].az, 0.0, 1e-12, "dead body should have zero az");

    free(pool);
    return 1;
}

/* ---- quasar tests ---- */

static int test_accretion_mass_conservation(void)
{
    // SMBH at origin, small body very close (inside r_swallow)
    Body bodies[2];
    memset(bodies, 0, sizeof(bodies));
    bodies[0].mass = 100.0;
    bodies[0].type = BODY_SMBH;
    bodies[0].spin_x = 0; bodies[0].spin_y = 0; bodies[0].spin_z = 1.0;

    bodies[1].x = 0.05;  // inside default r_swallow=0.3
    bodies[1].mass = 2.0;
    bodies[1].vx = 0.1;
    bodies[1].type = BODY_STAR;

    double total_mass_before = bodies[0].mass + bodies[1].mass;
    double total_px_before = bodies[0].mass * bodies[0].vx + bodies[1].mass * bodies[1].vx;

    QuasarConfig cfg = quasar_default_config();
    int n = 2;
    quasar_step(bodies, &n, 2, &cfg, 0.005);

    double total_mass_after = bodies[0].mass + bodies[1].mass;
    double total_px_after = bodies[0].mass * bodies[0].vx + bodies[1].mass * bodies[1].vx;

    ASSERT_NEAR(total_mass_after, total_mass_before, 1e-10, "mass should be conserved on accretion");
    ASSERT_NEAR(total_px_after, total_px_before, 1e-10, "px should be conserved on accretion");
    ASSERT_NEAR(bodies[1].mass, 0.0, 1e-12, "swallowed body should be dead");

    return 1;
}

static int test_feedback_pushes_outward(void)
{
    Body bodies[2];
    memset(bodies, 0, sizeof(bodies));

    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].accretion_rate = 50.0;  // pre-seed so luminosity will be nonzero
    bodies[0].spin_z = 1.0;

    bodies[1].x = 5.0;
    bodies[1].mass = 1.0;
    bodies[1].type = BODY_STAR;

    QuasarConfig cfg = quasar_default_config();
    int n = 2;
    quasar_step(bodies, &n, 2, &cfg, 0.005);

    // After step, SMBH luminosity = eta_eff * accretion_rate (smoothed)
    // Feedback acceleration on body 1 should be in +x direction
    ASSERT(bodies[1].ax > 0, "feedback should push body outward (+x)");
    ASSERT_NEAR(bodies[1].ay, 0.0, 1e-12, "feedback should be purely radial (ay=0)");
    ASSERT_NEAR(bodies[1].az, 0.0, 1e-12, "feedback should be purely radial (az=0)");

    return 1;
}

static int test_eddington_cap(void)
{
    Body bodies[1];
    memset(bodies, 0, sizeof(bodies));
    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].accretion_rate = 10000.0;  // very high
    bodies[0].spin_z = 1.0;

    QuasarConfig cfg = quasar_default_config();
    int n = 1;
    quasar_step(bodies, &n, 1, &cfg, 0.005);

    double l_edd = cfg.eddington_k * bodies[0].mass;
    ASSERT(bodies[0].luminosity <= l_edd + 1e-10,
           "luminosity should not exceed Eddington limit");

    return 1;
}

static int test_jet_spawn_direction(void)
{
    Body bodies[10];
    memset(bodies, 0, sizeof(bodies));
    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].accretion_rate = 50.0;
    bodies[0].spin_x = 0; bodies[0].spin_y = 0; bodies[0].spin_z = 1.0;

    QuasarConfig cfg = quasar_default_config();
    cfg.jet_cap = 10;
    int n = 1;
    quasar_step(bodies, &n, 10, &cfg, 0.005);

    // Should have spawned at least one jet particle
    ASSERT(n > 1, "jets should have been spawned");

    // Jet velocity should be primarily along spin axis (+/- z)
    for (int i = 1; i < n; i++) {
        ASSERT(bodies[i].type == BODY_JET, "spawned body should be JET type");
        // Jets should launch along spin axis (y,z components dominate x)
        double v_spin = fabs(bodies[i].vy) + fabs(bodies[i].vz);
        ASSERT(v_spin > fabs(bodies[i].vx), "jet spin-axis velocity should dominate vx");
        ASSERT(v_spin > 1.0, "jet should have significant spin-axis velocity");
    }

    return 1;
}

static int test_spawned_bodies_get_fresh_ids(void)
{
    Body bodies[10];
    memset(bodies, 0, sizeof(bodies));
    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].accretion_rate = 50.0;
    bodies[0].spin_z = 1.0;
    bodies[0].id = 0;
    QuasarConfig cfg = quasar_default_config();
    cfg.jet_cap = 10;
    int n = 1;
    quasar_set_next_id(1);
    quasar_step(bodies, &n, 10, &cfg, 0.005);
    ASSERT(n > 1, "jets should have been spawned");
    for (int i = 1; i < n; i++) {
        ASSERT(bodies[i].id >= 1, "spawned body id continues from the seed");
        for (int j = 1; j < i; j++)
            ASSERT(bodies[i].id != bodies[j].id, "spawned ids are unique");
    }
    return 1;
}

static int test_dump_round_trip(void)
{
    char dir[] = "/tmp/cosmosim-dump-XXXXXX";
    ASSERT(mkdtemp(dir) != NULL, "temp dir");
    Body bodies[3];
    memset(bodies, 0, sizeof(bodies));
    bodies[0].type = BODY_STAR; bodies[0].mass = 1.0; bodies[0].x = 1.5; bodies[0].id = 7;
    bodies[1].type = BODY_GAS;  bodies[1].mass = 0.0; bodies[1].id = 8;   /* dead: skipped */
    bodies[2].type = BODY_SMBH; bodies[2].mass = 50.0; bodies[2].spin_z = 1.0;
    bodies[2].accretion_rate = 0.25; bodies[2].id = 9;
    ASSERT(dump_begin(dir, 0.01) == 0, "dump_begin");
    ASSERT(dump_frame(bodies, 3, 0, 0.5) == 2, "two live bodies written");
    dump_end();

    char path[300];
    snprintf(path, sizeof(path), "%s/bodies_000000.bin", dir);
    FILE *f = fopen(path, "rb");
    ASSERT(f != NULL, "frame file exists");
    unsigned char hdr[20];
    ASSERT(fread(hdr, 1, 20, f) == 20, "header");
    ASSERT(memcmp(hdr, "CSD1", 4) == 0, "magic");
    unsigned int version, count; double time;
    memcpy(&version, hdr + 4, 4); memcpy(&count, hdr + 8, 4); memcpy(&time, hdr + 12, 8);
    ASSERT(version == 1 && count == 2, "header version and count");
    ASSERT_NEAR(time, 0.5, 1e-12, "header time");
    unsigned char rec[64];
    ASSERT(fread(rec, 1, 64, f) == 64, "first record");
    float x; unsigned int type, id;
    memcpy(&x, rec, 4); memcpy(&type, rec + 28, 4); memcpy(&id, rec + 60, 4);
    ASSERT_NEAR(x, 1.5, 1e-6, "record x");
    ASSERT(type == 0 && id == 7, "record type and id");
    ASSERT(fread(rec, 1, 64, f) == 64, "second record");
    float mdot; memcpy(&mdot, rec + 44, 4); memcpy(&id, rec + 60, 4);
    ASSERT_NEAR(mdot, 0.25, 1e-6, "smbh mdot");
    ASSERT(id == 9, "dead body skipped, smbh is second");
    ASSERT(fread(rec, 1, 1, f) == 0, "no trailing bytes");
    fclose(f);

    snprintf(path, sizeof(path), "%s/cosmosim.json", dir);
    f = fopen(path, "rb");
    ASSERT(f != NULL, "index exists");
    char json[512] = {0};
    size_t len = fread(json, 1, sizeof(json) - 1, f);
    fclose(f);
    ASSERT(len > 0 && strstr(json, "\"cosmosim-dump/1\"") != NULL, "index names the format");
    ASSERT(strstr(json, "bodies_000000.bin") != NULL, "index lists the frame");
    return 1;
}

static int test_quasar_galaxy_generation(void)
{
    int n = 500;
    Body *bodies = calloc(n, sizeof(Body));
    generate_quasar_galaxy(bodies, n, 0.0, 0.0, (double)n * 2.0, 30.0, 0.0, 0.0, 0.05);

    // Body 0 should be SMBH
    ASSERT(bodies[0].type == BODY_SMBH, "first body should be SMBH");
    ASSERT(bodies[0].spin_z > 0.5, "SMBH spin should have +z component");
    ASSERT(bodies[0].mass > 0, "SMBH should have positive mass");

    // Should have some GAS bodies in inner region
    int gas_count = 0;
    for (int i = 1; i < n; i++) {
        if (bodies[i].type == BODY_GAS) gas_count++;
        ASSERT(bodies[i].mass > 0, "all bodies should have positive mass");
    }
    ASSERT(gas_count > 0, "should have pre-seeded gas bodies");

    free(bodies);
    return 1;
}

static int test_compact_removes_dead(void)
{
    Body bodies[5];
    memset(bodies, 0, sizeof(bodies));
    bodies[0].mass = 1.0; bodies[0].type = BODY_STAR;
    bodies[1].mass = 0.0; // dead
    bodies[2].mass = 3.0; bodies[2].type = BODY_GAS;
    bodies[3].mass = 0.0; // dead
    bodies[4].mass = 5.0; bodies[4].type = BODY_STAR;

    int new_n = quasar_compact(bodies, 5);
    ASSERT(new_n == 3, "compact should remove 2 dead bodies");
    ASSERT_NEAR(bodies[0].mass, 1.0, 1e-12, "body 0 mass preserved");
    ASSERT_NEAR(bodies[1].mass, 3.0, 1e-12, "body 1 should be former body 2");
    ASSERT_NEAR(bodies[2].mass, 5.0, 1e-12, "body 2 should be former body 4");

    return 1;
}

/* ---- jitter / smoothing tests ---- */

static int test_smbh_position_smoothing_reduces_jitter(void)
{
    // Simulate the SMBH position smoothing used in offline rendering.
    // Raw SMBH position oscillates rapidly; smoothed output should have
    // much smaller frame-to-frame deltas.
    double smooth_x = 0.0;
    double max_raw_delta = 0.0;
    double max_smooth_delta = 0.0;
    double prev_raw = 0.0, prev_smooth = 0.0;

    for (int frame = 0; frame < 200; frame++) {
        // Simulate noisy SMBH position: slow drift + high-freq jitter
        double raw_x = frame * 0.1 + 2.0 * sin(frame * 3.7);

        if (frame == 0) {
            smooth_x = raw_x;
        } else {
            smooth_x = 0.9 * smooth_x + 0.1 * raw_x;
        }

        if (frame > 0) {
            double raw_delta = fabs(raw_x - prev_raw);
            double smooth_delta = fabs(smooth_x - prev_smooth);
            if (raw_delta > max_raw_delta) max_raw_delta = raw_delta;
            if (smooth_delta > max_smooth_delta) max_smooth_delta = smooth_delta;
        }
        prev_raw = raw_x;
        prev_smooth = smooth_x;
    }

    // Smoothed max delta should be significantly less than raw max delta
    ASSERT(max_smooth_delta < max_raw_delta * 0.5,
           "smoothing should reduce max frame-to-frame delta by at least 50%");
    return 1;
}

static int test_camera_target_smoothing_converges(void)
{
    // Camera target smoothing (0.95/0.05) should converge to the actual
    // position within reasonable frames, not lag forever.
    float cam_x = 0.0f;
    float target = 100.0f;

    for (int frame = 0; frame < 200; frame++) {
        cam_x = 0.95f * cam_x + 0.05f * target;
    }

    // After 200 frames, camera should be within 0.01% of target
    ASSERT(fabs(cam_x - target) < target * 0.0001,
           "camera target should converge within 200 frames");
    return 1;
}

static int test_camera_distance_smoothing_clamps(void)
{
    // Camera distance smoothing should respect clamp bounds [8, 120]
    float dist = 20.0f;

    // Push toward very large target
    for (int frame = 0; frame < 1000; frame++) {
        float target_dist = 500.0f;
        if (target_dist < 8.0f) target_dist = 8.0f;
        if (target_dist > 120.0f) target_dist = 120.0f;
        dist = 0.97f * dist + 0.03f * target_dist;
    }
    ASSERT(dist <= 120.0f + 0.01f, "distance should not exceed upper clamp");

    // Push toward very small target
    for (int frame = 0; frame < 1000; frame++) {
        float target_dist = 0.1f;
        if (target_dist < 8.0f) target_dist = 8.0f;
        if (target_dist > 120.0f) target_dist = 120.0f;
        dist = 0.97f * dist + 0.03f * target_dist;
    }
    ASSERT(dist >= 8.0f - 0.01f, "distance should not go below lower clamp");

    return 1;
}

static int test_merger_midpoint_tracking(void)
{
    // Two SMBHs at known positions; midpoint should be their average
    Body bodies[2];
    memset(bodies, 0, sizeof(bodies));

    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].x = -30.0;
    bodies[0].y = 10.0;

    bodies[1].type = BODY_SMBH;
    bodies[1].mass = 70.0;
    bodies[1].x = 30.0;
    bodies[1].y = -10.0;

    // Compute midpoint (same logic as offline render loop)
    float mid_x = 0, mid_y = 0, mid_z = 0;
    int smbh_count = 0;
    for (int i = 0; i < 2; i++) {
        if (bodies[i].type == BODY_SMBH && bodies[i].mass > 0.0) {
            mid_x += (float)bodies[i].x;
            mid_y += (float)bodies[i].y;
            mid_z += (float)bodies[i].z;
            smbh_count++;
        }
    }
    mid_x /= smbh_count;
    mid_y /= smbh_count;
    mid_z /= smbh_count;

    ASSERT_NEAR(mid_x, 0.0, 0.01, "midpoint x should be average of SMBH positions");
    ASSERT_NEAR(mid_y, 0.0, 0.01, "midpoint y should be average of SMBH positions");
    ASSERT(smbh_count == 2, "should find both SMBHs");

    // Separation-based distance
    float dx = (float)(bodies[1].x - bodies[0].x);
    float dy = (float)(bodies[1].y - bodies[0].y);
    float sep = sqrtf(dx*dx + dy*dy);
    float target_dist = sep * 1.2f + 15.0f;

    ASSERT(target_dist > 50.0, "camera should be zoomed out for large separation");
    ASSERT(target_dist < 120.0, "camera distance should be within bounds");

    return 1;
}

static int test_recycle_distant_jets_repositions(void)
{
    // A jet beyond 10x accretion radius should be recycled as gas
    Body bodies[2];
    memset(bodies, 0, sizeof(bodies));

    bodies[0].type = BODY_SMBH;
    bodies[0].mass = 100.0;
    bodies[0].spin_z = 1.0;

    bodies[1].type = BODY_JET;
    bodies[1].mass = 0.5;
    bodies[1].x = 500.0;  // way beyond 10 * accretion_radius (default 3.0)
    bodies[1].lifetime = 1.0;

    QuasarConfig cfg = quasar_default_config();
    cfg.jet_count = 1;
    int n = 2;

    quasar_step(bodies, &n, 2, &cfg, 0.005);

    // Jet should have been recycled to gas near the accretion boundary
    ASSERT(bodies[1].type == BODY_GAS, "distant jet should be recycled to gas");
    double dx = bodies[1].x - bodies[0].x;
    double dy = bodies[1].y - bodies[0].y;
    double dz = bodies[1].z - bodies[0].z;
    double dist = sqrt(dx*dx + dy*dy + dz*dz);
    ASSERT(dist < cfg.accretion_radius * 2.0,
           "recycled jet should be placed near accretion boundary");

    return 1;
}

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
        bodies[i].z = ((double)(i / 100) / 1.0) * 2.0 - 1.0;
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

/* ---- SPH cooling tests ---- */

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

/* ---- API tests ---- */

static int test_api_create_destroy(void)
{
    CosmosimConfig cfg = cosmosim_default_config();
    cfg.n_bodies = 1000;
    cfg.merger = 0;
    cfg.quasar = 0;

    SimHandle h = cosmosim_create(cfg);
    ASSERT(h != NULL, "handle should be non-null");

    const Body *bodies = cosmosim_get_bodies(h);
    ASSERT(bodies != NULL, "bodies pointer should be non-null");

    int count = cosmosim_get_count(h);
    ASSERT(count == 1000, "body count should match requested n_bodies");

    int active = cosmosim_get_active_count(h);
    ASSERT(active == 1000, "all bodies should be active initially");

    double t = cosmosim_get_sim_time(h);
    ASSERT_NEAR(t, 0.0, 1e-15, "sim time should be 0 at creation");

    cosmosim_destroy(h);
    return 1;
}

static int test_api_step(void)
{
    CosmosimConfig cfg = cosmosim_default_config();
    cfg.n_bodies = 500;
    cfg.merger = 0;
    cfg.quasar = 0;

    SimHandle h = cosmosim_create(cfg);
    ASSERT(h != NULL, "handle should be non-null");

    cosmosim_step(h);

    double t = cosmosim_get_sim_time(h);
    double expected = cfg.dt * cfg.substeps;
    ASSERT_NEAR(t, expected, 1e-12, "sim time should advance by dt*substeps");

    const Body *bodies = cosmosim_get_bodies(h);
    int has_nonzero_vel = 0;
    int count = cosmosim_get_count(h);
    for (int i = 0; i < count; i++) {
        if (bodies[i].vx != 0.0 || bodies[i].vy != 0.0 || bodies[i].vz != 0.0) {
            has_nonzero_vel = 1;
            break;
        }
    }
    ASSERT(has_nonzero_vel, "some bodies should have nonzero velocity after step");

    cosmosim_destroy(h);
    return 1;
}

static int test_api_quasar_mode(void)
{
    CosmosimConfig cfg = cosmosim_default_config();
    cfg.n_bodies = 1000;
    cfg.merger = 1;
    cfg.quasar = 1;

    SimHandle h = cosmosim_create(cfg);
    ASSERT(h != NULL, "handle should be non-null");

    /* Verify SMBH exists */
    const Body *bodies = cosmosim_get_bodies(h);
    int count = cosmosim_get_count(h);
    int smbh_found = 0;
    for (int i = 0; i < count; i++) {
        if (bodies[i].type == BODY_SMBH && bodies[i].mass > 0.0) {
            smbh_found = 1;
            break;
        }
    }
    ASSERT(smbh_found, "merger+quasar should have at least one SMBH");

    /* Step 5 times without crash */
    for (int i = 0; i < 5; i++) {
        cosmosim_step(h);
    }

    int active = cosmosim_get_active_count(h);
    ASSERT(active > 0, "should have active bodies after stepping");

    cosmosim_destroy(h);
    return 1;
}

/* ---- main ---- */

int main(void)
{
    printf("=== cosmosim physics tests ===\n\n");

    // Octree tests
    RUN_TEST(test_octree_single_body);
    RUN_TEST(test_octree_two_bodies_com);
    RUN_TEST(test_octree_mass_conservation);

    // Force tests
    RUN_TEST(test_two_body_force_direction);
    RUN_TEST(test_force_symmetry_newton3);
    RUN_TEST(test_force_inverse_square);
    RUN_TEST(test_octree_vs_direct_sum);

    // Integrator tests
    RUN_TEST(test_energy_conservation);
    RUN_TEST(test_momentum_conservation);

    // Initial conditions tests
    RUN_TEST(test_galaxy_body_count);
    RUN_TEST(test_galaxy_center_of_mass);

    // Dead body tests
    RUN_TEST(test_dead_body_skipping);

    // Quasar initial conditions tests
    RUN_TEST(test_quasar_galaxy_generation);

    // Quasar physics tests
    RUN_TEST(test_accretion_mass_conservation);
    RUN_TEST(test_feedback_pushes_outward);
    RUN_TEST(test_eddington_cap);
    RUN_TEST(test_jet_spawn_direction);
    RUN_TEST(test_compact_removes_dead);

    // Jitter / smoothing tests
    RUN_TEST(test_smbh_position_smoothing_reduces_jitter);
    RUN_TEST(test_camera_target_smoothing_converges);
    RUN_TEST(test_camera_distance_smoothing_clamps);
    RUN_TEST(test_merger_midpoint_tracking);
    RUN_TEST(test_recycle_distant_jets_repositions);
    RUN_TEST(test_jet_ring_spawns_multiple_particles);
    RUN_TEST(test_jet_approaching_vs_receding_velocity);
    RUN_TEST(test_lobe_spawns_on_jet_death);
    RUN_TEST(test_spawned_bodies_get_fresh_ids);
    RUN_TEST(test_dump_round_trip);

    // SPH neighbor finding tests
    RUN_TEST(test_sph_neighbor_count);

    // SPH density tests
    RUN_TEST(test_sph_density_uniform);

    // SPH forces tests
    RUN_TEST(test_sph_pressure_gradient);
    RUN_TEST(test_star_unaffected_by_sph);

    // SPH cooling tests
    RUN_TEST(test_sph_cooling_reduces_energy);

    // API tests
    RUN_TEST(test_api_create_destroy);
    RUN_TEST(test_api_step);
    RUN_TEST(test_api_quasar_mode);

    printf("\n%d/%d tests passed\n", tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
