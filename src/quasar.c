#include "quasar.h"
#include <math.h>
#include <string.h>
#include <stdint.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// xorshift64 PRNG for jet spawning
static uint64_t qrng_state = 1;

static int next_body_id = 0;

void quasar_set_next_id(int next_id)
{
    next_body_id = next_id;
}

static uint64_t qrng_next(void)
{
    uint64_t x = qrng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    qrng_state = x;
    return x;
}

static double qrng_uniform(void)
{
    return (qrng_next() >> 11) * (1.0 / 9007199254740992.0);
}

static double qrng_gaussian(void)
{
    double u1 = qrng_uniform();
    double u2 = qrng_uniform();
    if (u1 < 1e-15)
        u1 = 1e-15;
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

QuasarConfig quasar_default_config(void)
{
    QuasarConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.accretion_radius = 3.0;
    cfg.swallow_radius = 0.3;
    cfg.isco_radius = 0.5;
    cfg.viscosity_alpha = 0.05;
    cfg.jet_speed = 20.0;
    cfg.jet_mass = 0.5;
    cfg.jet_lifetime = 5.0;
    cfg.feedback_strength = 1.0;
    cfg.eta_eff = 0.1;
    cfg.eddington_k = 0.5;
    cfg.accretion_smoothing = 0.95;
    cfg.jet_cap = 2000;
    cfg.jet_count = 0;
    cfg.max_bodies = 0;
    cfg.jet_ring_count = 4;
    return cfg;
}

static void accrete_body(Body *smbh, Body *victim)
{
    // Conservation of momentum
    double new_mass = smbh->mass + victim->mass;
    smbh->vx = (smbh->mass * smbh->vx + victim->mass * victim->vx) / new_mass;
    smbh->vy = (smbh->mass * smbh->vy + victim->mass * victim->vy) / new_mass;
    smbh->vz = (smbh->mass * smbh->vz + victim->mass * victim->vz) / new_mass;

    // Nudge spin axis from accreted angular momentum
    double rx = victim->x - smbh->x;
    double ry = victim->y - smbh->y;
    double rz = victim->z - smbh->z;
    double rvx = victim->vx - smbh->vx;
    double rvy = victim->vy - smbh->vy;
    double rvz = victim->vz - smbh->vz;
    double lx = ry * rvz - rz * rvy;
    double ly = rz * rvx - rx * rvz;
    double lz = rx * rvy - ry * rvx;
    double l_mag = sqrt(lx * lx + ly * ly + lz * lz);

    if (l_mag > 1e-15) {
        double weight = victim->mass / new_mass * 0.01;
        smbh->spin_x += weight * lx / l_mag;
        smbh->spin_y += weight * ly / l_mag;
        smbh->spin_z += weight * lz / l_mag;
        double s_mag = sqrt(smbh->spin_x * smbh->spin_x + smbh->spin_y * smbh->spin_y +
                            smbh->spin_z * smbh->spin_z);
        if (s_mag > 1e-15) {
            smbh->spin_x /= s_mag;
            smbh->spin_y /= s_mag;
            smbh->spin_z /= s_mag;
        }
    }

    smbh->mass = new_mass;

    // Kill victim
    victim->mass = 0.0;
    victim->vx = victim->vy = victim->vz = 0.0;
    victim->ax = victim->ay = victim->az = 0.0;
}

static void apply_disk_drag(const Body *smbh, Body *gas, double alpha)
{
    double rx = gas->x - smbh->x;
    double ry = gas->y - smbh->y;
    double rz = gas->z - smbh->z;
    double r = sqrt(rx * rx + ry * ry + rz * rz);
    if (r < 1e-15)
        return;

    double rvx = gas->vx - smbh->vx;
    double rvy = gas->vy - smbh->vy;
    double rvz = gas->vz - smbh->vz;

    double v_dot_r = (rvx * rx + rvy * ry + rvz * rz) / r;
    double vr_x = v_dot_r * rx / r;
    double vr_y = v_dot_r * ry / r;
    double vr_z = v_dot_r * rz / r;

    gas->ax -= alpha * vr_x;
    gas->ay -= alpha * vr_y;
    gas->az -= alpha * vr_z;
}

static void
process_accretion(Body *bodies, int n, const QuasarConfig *cfg, double dt, double *mass_swallowed)
{
    (void)dt;
    *mass_swallowed = 0.0;
    double r_acc_sq = cfg->accretion_radius * cfg->accretion_radius;
    double r_swallow_sq = cfg->swallow_radius * cfg->swallow_radius;

    for (int s = 0; s < n; s++) {
        if (bodies[s].type != BODY_SMBH || bodies[s].mass <= 0.0)
            continue;
        Body *smbh = &bodies[s];

        for (int i = 0; i < n; i++) {
            if (i == s || bodies[i].mass <= 0.0)
                continue;
            if (bodies[i].type == BODY_SMBH)
                continue;

            double dx = bodies[i].x - smbh->x;
            double dy = bodies[i].y - smbh->y;
            double dz = bodies[i].z - smbh->z;
            double dist_sq = dx * dx + dy * dy + dz * dz;

            if (dist_sq > r_acc_sq)
                continue;

            if (dist_sq < r_swallow_sq) {
                *mass_swallowed += bodies[i].mass;
                accrete_body(smbh, &bodies[i]);
                continue;
            }

            double r = sqrt(dist_sq);
            double rvx = bodies[i].vx - smbh->vx;
            double rvy = bodies[i].vy - smbh->vy;
            double rvz = bodies[i].vz - smbh->vz;
            double lx = dy * rvz - dz * rvy;
            double ly = dz * rvx - dx * rvz;
            double lz = dx * rvy - dy * rvx;
            double l_sq = lx * lx + ly * ly + lz * lz;
            double r_circ = l_sq / (smbh->mass * r);

            if (r_circ > cfg->isco_radius && bodies[i].type != BODY_GAS) {
                bodies[i].type = BODY_GAS;
                /* Initialize SPH fields for newly converted gas */
                if (bodies[i].smoothing_h < 1e-10)
                    bodies[i].smoothing_h = cfg->accretion_radius * 0.3;
                if (bodies[i].internal_energy < 1e-10) {
                    double v2 = bodies[i].vx * bodies[i].vx + bodies[i].vy * bodies[i].vy +
                                bodies[i].vz * bodies[i].vz;
                    bodies[i].internal_energy = 0.001 * v2 + 0.01;
                }
            }

            if (bodies[i].type == BODY_GAS) {
                apply_disk_drag(smbh, &bodies[i], cfg->viscosity_alpha);
                if (r < cfg->isco_radius) {
                    *mass_swallowed += bodies[i].mass;
                    accrete_body(smbh, &bodies[i]);
                }
            }
        }
    }
}

static void apply_feedback(Body *bodies, int n, const QuasarConfig *cfg)
{
    double r_fb_sq = (cfg->accretion_radius * 3.0) * (cfg->accretion_radius * 3.0);

    for (int s = 0; s < n; s++) {
        if (bodies[s].type != BODY_SMBH || bodies[s].luminosity <= 0.0)
            continue;
        const Body *smbh = &bodies[s];

        for (int i = 0; i < n; i++) {
            if (i == s || bodies[i].mass <= 0.0 || bodies[i].type == BODY_SMBH)
                continue;

            double dx = bodies[i].x - smbh->x;
            double dy = bodies[i].y - smbh->y;
            double dz = bodies[i].z - smbh->z;
            double dist_sq = dx * dx + dy * dy + dz * dz;

            if (dist_sq > r_fb_sq || dist_sq < 1e-10)
                continue;

            double r = sqrt(dist_sq);
            double f_mag = cfg->feedback_strength * smbh->luminosity / (4.0 * M_PI * dist_sq);

            bodies[i].ax += f_mag * dx / r;
            bodies[i].ay += f_mag * dy / r;
            bodies[i].az += f_mag * dz / r;
        }
    }
}

static void spawn_jets(Body *bodies, int *n, int n_alloc, QuasarConfig *cfg)
{
    /* Jet instability phase counter — drives sinusoidal knot modulation */
    static int knot_phase = 0;
    knot_phase++;

    /* Kelvin-Helmholtz / kink instability: periodically vary jet speed and cone
       angle to create visible knot clusters and helical structure in the beams. */
    double phase_rad = knot_phase * 0.10;
    double phase_rad2 = knot_phase * 0.057;
    /* Speed modulation: 0.5× to 1.7× baseline — fast knots interleaved with gaps */
    double speed_mod = 1.0 + 0.6 * sin(phase_rad);
    if (speed_mod < 0.5)
        speed_mod = 0.5;
    /* Cone modulation: narrow to wide, offset in phase to create helical appearance */
    double cone_angle = 0.05 + 0.13 * (0.5 + 0.5 * sin(phase_rad2));

    /* Helix phase for lateral knot offset along the jet axis */
    double helix_phase = knot_phase * 0.04;

    for (int s = 0; s < *n; s++) {
        if (bodies[s].type != BODY_SMBH || bodies[s].luminosity <= 0.0)
            continue;
        const Body *smbh = &bodies[s];

        double jet_energy = 0.5 * cfg->jet_mass * cfg->jet_speed * cfg->jet_speed;
        if (jet_energy < 1e-15)
            continue;
        int n_spawn = (int)(smbh->luminosity / jet_energy);
        if (n_spawn < 2)
            n_spawn = 2;
        if (n_spawn > 8)
            n_spawn = 8;

        /* Build a pair of perpendicular vectors to the jet axis for helical offsets */
        double perp_x, perp_y, perp_z;
        if (fabs(smbh->spin_z) < 0.9) {
            perp_x = -smbh->spin_y;
            perp_y = smbh->spin_x;
            perp_z = 0.0;
        } else {
            perp_x = 0.0;
            perp_y = -smbh->spin_z;
            perp_z = smbh->spin_y;
        }
        double pmag = sqrt(perp_x * perp_x + perp_y * perp_y + perp_z * perp_z);
        if (pmag > 1e-15) {
            perp_x /= pmag;
            perp_y /= pmag;
            perp_z /= pmag;
        }

        /* Second perpendicular: spin_axis × perp (for helical rotation) */
        double perp2_x = smbh->spin_y * perp_z - smbh->spin_z * perp_y;
        double perp2_y = smbh->spin_z * perp_x - smbh->spin_x * perp_z;
        double perp2_z = smbh->spin_x * perp_y - smbh->spin_y * perp_x;
        double pmag2 = sqrt(perp2_x * perp2_x + perp2_y * perp2_y + perp2_z * perp2_z);
        if (pmag2 > 1e-15) {
            perp2_x /= pmag2;
            perp2_y /= pmag2;
            perp2_z /= pmag2;
        }

        /* Helical knot offset amplitude — modest so jets still look collimated */
        double helix_amp = cfg->swallow_radius * 0.35;
        double hx = helix_amp * (cos(helix_phase) * perp_x + sin(helix_phase) * perp2_x);
        double hy = helix_amp * (cos(helix_phase) * perp_y + sin(helix_phase) * perp2_y);
        double hz = helix_amp * (cos(helix_phase) * perp_z + sin(helix_phase) * perp2_z);

        double actual_speed = cfg->jet_speed * speed_mod;

        /* During a speed peak, eject a tight high-mass blob cluster.
           These appear as bright discrete condensations moving along the jet axis
           (analogous to HST knots in M87, 3C 273, etc.). */
        int burst_extra = (speed_mod > 1.35) ? 4 : 0;
        int total_spawn = n_spawn + burst_extra;

        for (int j = 0; j < total_spawn && cfg->jet_count < cfg->jet_cap; j++) {
            if (*n >= n_alloc)
                break;

            int is_burst = (j >= n_spawn);
            double sign = (j % 2 == 0) ? 1.0 : -1.0;

            /* Burst blobs: tight cone, higher speed, heavier mass, longer lifetime */
            double this_cone = is_burst ? 0.012 : cone_angle;
            double this_speed = is_burst ? actual_speed * 1.28 : actual_speed;
            double this_mass = is_burst ? cfg->jet_mass * 1.9 : cfg->jet_mass;
            double this_life = is_burst ? cfg->jet_lifetime * 1.4 : cfg->jet_lifetime;
            /* Burst particles spawn slightly ahead along the jet axis */
            double axial_fwd = is_burst ? cfg->swallow_radius * 0.6 : 0.0;

            double angle = qrng_uniform() * 2.0 * M_PI;
            double offset = qrng_gaussian() * this_cone;

            /* Spawn a ring of particles for limb brightening.
               Edge particles get lower mass (fainter) but the ring geometry
               creates a bright-edge, dim-center morphology when rendered
               with additive blending. */
            int ring_n = cfg->jet_ring_count;
            if (is_burst)
                ring_n = 1; /* bursts are single bright knots */

            for (int r = 0; r < ring_n; r++) {
                if (*n >= n_alloc || cfg->jet_count >= cfg->jet_cap)
                    break;

                Body *jet = &bodies[*n];
                memset(jet, 0, sizeof(Body));
                jet->type = BODY_JET;
                jet->id = next_body_id++;
                jet->lifetime = this_life;

                double ring_angle = (ring_n > 1) ? 2.0 * M_PI * r / ring_n + angle : angle;
                double ring_r = (ring_n > 1) ? cfg->swallow_radius * 0.15 : 0.0;

                /* Ring offset perpendicular to jet axis */
                double rx = ring_r * (cos(ring_angle) * perp_x + sin(ring_angle) * perp2_x);
                double ry = ring_r * (cos(ring_angle) * perp_y + sin(ring_angle) * perp2_y);
                double rz = ring_r * (cos(ring_angle) * perp_z + sin(ring_angle) * perp2_z);

                /* Edge particles get slightly less mass (limb effect comes from
                   additive blending of the ring overlapping at edges in projection) */
                jet->mass = (ring_n > 1) ? this_mass * 0.6 : this_mass;

                jet->x = smbh->x + sign * smbh->spin_x * (cfg->swallow_radius + axial_fwd) +
                         offset * (perp_x * cos(angle)) + sign * hx + rx;
                jet->y = smbh->y + sign * smbh->spin_y * (cfg->swallow_radius + axial_fwd) +
                         offset * (perp_y * cos(angle)) + sign * hy + ry;
                jet->z = smbh->z + sign * smbh->spin_z * (cfg->swallow_radius + axial_fwd) +
                         offset * (perp_z * sin(angle)) + sign * hz + rz;

                /* Slight outward velocity for progressive opening angle */
                double expand_v = this_speed * 0.04 * (1.0 + jet->lifetime * 0.1);
                jet->vx =
                    smbh->vx + sign * smbh->spin_x * this_speed + rx * expand_v / (ring_r + 1e-15);
                jet->vy =
                    smbh->vy + sign * smbh->spin_y * this_speed + ry * expand_v / (ring_r + 1e-15);
                jet->vz =
                    smbh->vz + sign * smbh->spin_z * this_speed + rz * expand_v / (ring_r + 1e-15);

                (*n)++;
                cfg->jet_count++;
            }
        }
    }
}

static void decay_jets(Body *bodies, int *n, int n_alloc, QuasarConfig *cfg, double dt)
{
    int current_n = *n;
    for (int i = 0; i < current_n; i++) {
        if (bodies[i].type != BODY_JET || bodies[i].mass <= 0.0)
            continue;
        bodies[i].lifetime -= dt;
        if (bodies[i].lifetime <= 0.0) {
            /* Spawn a lobe particle at the jet termination point */
            if (*n < n_alloc && bodies[i].mass > 0.2) {
                Body *lobe = &bodies[*n];
                memset(lobe, 0, sizeof(Body));
                lobe->type = BODY_LOBE;
                lobe->id = next_body_id++;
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

static void recycle_distant_jets(Body *bodies, int n, QuasarConfig *cfg)
{
    // Find first SMBH
    int smbh_idx = -1;
    for (int i = 0; i < n; i++) {
        if (bodies[i].type == BODY_SMBH && bodies[i].mass > 0.0) {
            smbh_idx = i;
            break;
        }
    }
    if (smbh_idx < 0)
        return;

    const Body *smbh = &bodies[smbh_idx];
    double recycle_r = cfg->accretion_radius * 10.0;
    double recycle_r_sq = recycle_r * recycle_r;

    for (int i = 0; i < n; i++) {
        if (bodies[i].type != BODY_JET || bodies[i].mass <= 0.0)
            continue;

        double dx = bodies[i].x - smbh->x;
        double dy = bodies[i].y - smbh->y;
        double dz = bodies[i].z - smbh->z;
        double dist_sq = dx * dx + dy * dy + dz * dz;

        if (dist_sq < recycle_r_sq)
            continue;

        // Recycle: place at accretion boundary with inward velocity
        double angle = 2.0 * M_PI * qrng_uniform();
        double cos_phi = 2.0 * qrng_uniform() - 1.0;
        double sin_phi = sqrt(1.0 - cos_phi * cos_phi);
        double r_place = cfg->accretion_radius;

        bodies[i].x = smbh->x + r_place * sin_phi * cos(angle);
        bodies[i].y = smbh->y + r_place * sin_phi * sin(angle);
        bodies[i].z = smbh->z + r_place * cos_phi;

        // Inward radial velocity at half circular speed
        double v_inward = 0.5 * sqrt(smbh->mass / r_place);
        double nx = (bodies[i].x - smbh->x) / r_place;
        double ny = (bodies[i].y - smbh->y) / r_place;
        double nz = (bodies[i].z - smbh->z) / r_place;
        bodies[i].vx = smbh->vx - v_inward * nx;
        bodies[i].vy = smbh->vy - v_inward * ny;
        bodies[i].vz = smbh->vz - v_inward * nz;

        bodies[i].ax = bodies[i].ay = bodies[i].az = 0.0;
        bodies[i].type = BODY_GAS;
        bodies[i].lifetime = 0.0;
        /* Initialize SPH fields for recycled gas */
        bodies[i].smoothing_h = cfg->accretion_radius * 0.3;
        double v2 =
            bodies[i].vx * bodies[i].vx + bodies[i].vy * bodies[i].vy + bodies[i].vz * bodies[i].vz;
        bodies[i].internal_energy = 0.001 * v2 + 0.01;
        bodies[i].density = 0.0;
        bodies[i].pressure = 0.0;
        cfg->jet_count--;
    }
}

void quasar_step(Body *bodies, int *n, int n_alloc, QuasarConfig *cfg, double dt)
{
    // 1. Process accretion
    double mass_swallowed = 0.0;
    process_accretion(bodies, *n, cfg, dt, &mass_swallowed);

    // 2. Update SMBH accretion rate and luminosity
    for (int i = 0; i < *n; i++) {
        if (bodies[i].type != BODY_SMBH)
            continue;
        double mdot_instant = mass_swallowed / dt;
        bodies[i].accretion_rate = cfg->accretion_smoothing * bodies[i].accretion_rate +
                                   (1.0 - cfg->accretion_smoothing) * mdot_instant;

        double l_edd = cfg->eddington_k * bodies[i].mass;
        bodies[i].luminosity = cfg->eta_eff * bodies[i].accretion_rate;
        if (bodies[i].luminosity > l_edd) {
            bodies[i].luminosity = l_edd;
        }
    }

    // 3. Apply AGN feedback
    apply_feedback(bodies, *n, cfg);

    // 4. Decay expired jet particles
    decay_jets(bodies, n, n_alloc, cfg, dt);

    // 4b. Recycle distant jet particles as infalling gas
    recycle_distant_jets(bodies, *n, cfg);

    // 5. Spawn new jet particles
    spawn_jets(bodies, n, n_alloc, cfg);
}

int quasar_compact(Body *bodies, int n)
{
    int write = 0;
    for (int read = 0; read < n; read++) {
        if (bodies[read].mass > 0.0) {
            if (write != read) {
                bodies[write] = bodies[read];
            }
            write++;
        }
    }
    return write;
}

/* Test wrapper — exposes static decay_jets for unit testing */
void decay_jets_wrapper(Body *bodies, int *n, int n_alloc, QuasarConfig *cfg, double dt)
{
    decay_jets(bodies, n, n_alloc, cfg, dt);
}
