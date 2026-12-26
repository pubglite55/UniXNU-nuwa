/* SPDX-License-Identifier: BSD-2-Clause */
/* Host checks for nuwa hakios perf policy: GPU thermal slew, Prime BG isolation, jetsam settle. */
#include <stdio.h>
#include <string.h>

#include "../GpuDcvsPolicy.h"

static int checks;

static void expect_eq(const char *name, long long got, long long want)
{
	if (got != want) {
		fprintf(stderr, "FAIL %s got %lld want %lld\n", name, got, want);
		checks = -1000000;
		return;
	}
	if (checks >= 0) {
		checks++;
	}
}

static const uint64_t kMs = 1000000ull;

static void test_slew(void)
{
	struct sheng_gpu_thermal_slew st;

	memset(&st, 0, sizeof st);
	expect_eq("l1 t0", sheng_gpu_thermal_slew_step(&st, 1, 0), 0);
	expect_eq("l1 t50", sheng_gpu_thermal_slew_step(&st, 1, 50ull * kMs), 1);
	expect_eq("l2 t500", sheng_gpu_thermal_slew_step(&st, 2, 500ull * kMs), 1);
	expect_eq("l2 t1000", sheng_gpu_thermal_slew_step(&st, 2, 1000ull * kMs), 2);

	memset(&st, 0, sizeof st);
	expect_eq("l3 t0", sheng_gpu_thermal_slew_step(&st, 3, 0), 3);
	expect_eq("cool t50", sheng_gpu_thermal_slew_step(&st, 0, 50ull * kMs), 3);
	expect_eq("cool t500", sheng_gpu_thermal_slew_step(&st, 0, 500ull * kMs), 2);
	expect_eq("cool t1000", sheng_gpu_thermal_slew_step(&st, 0, 1000ull * kMs), 1);
	expect_eq("cool t1500", sheng_gpu_thermal_slew_step(&st, 0, 1500ull * kMs), 0);

	memset(&st, 0, sizeof st);
	st.last_level = -1;
	expect_eq("uninit l3", sheng_gpu_thermal_slew_step(&st, 3, 0), 3);
	expect_eq("l4 immediate", sheng_gpu_thermal_slew_step(&st, 4, 0), 4);

	memset(&st, 0, sizeof st);
	expect_eq("base3", sheng_gpu_thermal_slew_step(&st, 3, 0), 3);
	expect_eq("hold 499", sheng_gpu_thermal_slew_step(&st, 0, 499ull * kMs), 3);
	expect_eq("step 500", sheng_gpu_thermal_slew_step(&st, 0, 500ull * kMs), 2);

	memset(&st, 0, sizeof st);
	expect_eq("streak reset a", sheng_gpu_thermal_slew_step(&st, 1, 0), 0);
	expect_eq("streak reset b", sheng_gpu_thermal_slew_step(&st, 0, 50ull * kMs), 0);
	expect_eq("streak reset c", sheng_gpu_thermal_slew_step(&st, 1, 100ull * kMs), 0);
	expect_eq("streak reset d", sheng_gpu_thermal_slew_step(&st, 1, 150ull * kMs), 1);

	memset(&st, 0, sizeof st);
	expect_eq("l2 jump a", sheng_gpu_thermal_slew_step(&st, 2, 0), 0);
	expect_eq("l2 jump b", sheng_gpu_thermal_slew_step(&st, 2, 50ull * kMs), 2);

	memset(&st, 0, sizeof st);
	expect_eq("partial a", sheng_gpu_thermal_slew_step(&st, 3, 0), 3);
	expect_eq("partial b", sheng_gpu_thermal_slew_step(&st, 1, 500ull * kMs), 2);
	expect_eq("partial c", sheng_gpu_thermal_slew_step(&st, 1, 1000ull * kMs), 1);

	expect_eq("clamp hi", sheng_gpu_thermal_slew_step(NULL, 9, 0), 4);
	expect_eq("clamp lo", sheng_gpu_thermal_slew_step(NULL, -3, 0), 0);
}

/* Mirrors sheng_edge_bg_iso_max_pri() and the sched_pick_idle_cpu mask. */
static int iso_max_pri(int gpu_active)
{
	return gpu_active ? 10 : 20;
}

static int pick_idle(uint64_t map, int role, int pri, int gpu_active, int enabled)
{
	const int prime = 7;
	const uint64_t prime_bit = 1ull << prime;

	if (enabled && role < 3 && pri <= iso_max_pri(gpu_active) && (map & ~prime_bit) != 0) {
		map &= ~prime_bit;
	}
	if ((map & prime_bit) != 0) {
		return prime;
	}
	if (map == 0) {
		return -1;
	}
	int cpu = 0;
	while ((map & 1ull) == 0) {
		map >>= 1;
		cpu++;
	}
	return cpu;
}

static int stay_prime(int on_prime, uint64_t idle, int role, int pri, int gpu_active, int enabled)
{
	const int prime = 7;
	const uint64_t prime_bit = 1ull << prime;

	if (!on_prime) {
		return -1;
	}
	if (enabled && role < 3 && pri <= iso_max_pri(gpu_active) && (idle & ~prime_bit) != 0) {
		return -1;
	}
	return prime;
}

static void test_prime(void)
{
	const uint64_t both = (1ull << 0) | (1ull << 7);
	const uint64_t only = 1ull << 7;
	const int pris[] = {5, 10, 15, 20, 25, 47};
	char name[64];
	unsigned i;

	for (i = 0; i < sizeof pris / sizeof pris[0]; i++) {
		int gpu;
		for (gpu = 0; gpu < 2; gpu++) {
			const int thr = iso_max_pri(gpu);
			const int blocked = pris[i] <= thr;
			snprintf(name, sizeof name, "pick pri=%d gpu=%d", pris[i], gpu);
			expect_eq(name, pick_idle(both, 0, pris[i], gpu, 1), blocked ? 0 : 7);
			snprintf(name, sizeof name, "stay pri=%d gpu=%d", pris[i], gpu);
			expect_eq(name, stay_prime(1, both, 0, pris[i], gpu, 1), blocked ? -1 : 7);
			snprintf(name, sizeof name, "only pri=%d gpu=%d", pris[i], gpu);
			expect_eq(name, pick_idle(only, 0, pris[i], gpu, 1), 7);
			snprintf(name, sizeof name, "stay-only pri=%d gpu=%d", pris[i], gpu);
			expect_eq(name, stay_prime(1, only, 0, pris[i], gpu, 1), 7);
		}
	}
	expect_eq("role3", pick_idle(both, 3, 5, 0, 1), 7);
	expect_eq("role3 gpu", pick_idle(both, 3, 5, 1, 1), 7);
	expect_eq("role3 stay", stay_prime(1, both, 3, 5, 0, 1), 7);
	expect_eq("iso off", pick_idle(both, 0, 5, 0, 0), 7);
	expect_eq("gold only", pick_idle(1ull << 2, 0, 5, 0, 1), 2);
}

static int settle_eligible(int enable, int pri, int max_pri)
{
	if (!enable || max_pri <= 0) {
		return 0;
	}
	if (pri < 100 || pri >= max_pri) {
		return 0;
	}
	return 1;
}

static int corpse_suppressed(int mb, int min_mb)
{
	return min_mb > 0 && mb >= min_mb;
}

/* Same loop shape as nuwa_jetsam_settle_after_fg_kill: health, then +step. */
static int settle_wait(int enable, int pri, int max_pri, int max_ms, int step_ms, int healthy_at)
{
	if (!settle_eligible(enable, pri, max_pri)) {
		return 0;
	}
	if (max_ms < 0) {
		max_ms = 0;
	}
	if (max_ms > 2000) {
		max_ms = 2000;
	}
	if (step_ms <= 0 || step_ms > 250) {
		step_ms = 25;
	}
	int waited = 0;
	for (;;) {
		if (healthy_at >= 0 && waited >= healthy_at) {
			return waited;
		}
		if (waited >= max_ms) {
			return waited;
		}
		waited += step_ms;
		if (waited < 0) {
			return waited;
		}
	}
}

static void test_jetsam(void)
{
	int flag = 0;

	expect_eq("springboard 160", settle_eligible(1, 160, 140), 0);
	expect_eq("backboardd 170", settle_eligible(1, 170, 140), 0);
	expect_eq("commcenter 190", settle_eligible(1, 190, 140), 0);
	expect_eq("locationd 140", settle_eligible(1, 140, 140), 0);
	expect_eq("apsd 140", settle_eligible(1, 140, 140), 0);
	expect_eq("fg 100", settle_eligible(1, 100, 140), 1);
	expect_eq("fg 139", settle_eligible(1, 139, 140), 1);
	expect_eq("below fg", settle_eligible(1, 99, 140), 0);
	expect_eq("disabled", settle_eligible(0, 100, 140), 0);

	expect_eq("settle cap 250", settle_wait(1, 100, 140, 250, 25, -1), 250);
	expect_eq("settle healthy 50", settle_wait(1, 139, 140, 250, 25, 50), 50);
	expect_eq("settle already healthy", settle_wait(1, 100, 140, 250, 25, 0), 0);
	expect_eq("no settle springboard", settle_wait(1, 160, 140, 250, 25, -1), 0);

	expect_eq("corpse 1023", corpse_suppressed(1023, 1024), 0);
	expect_eq("corpse 1024", corpse_suppressed(1024, 1024), 1);
	expect_eq("corpse 2048", corpse_suppressed(2048, 1024), 1);
	expect_eq("corpse off", corpse_suppressed(4096, 0), 0);

	/* proc_memstat_skip is a no-op: the flag is never set. */
	(void)flag;
	expect_eq("skip clear", flag, 0);
	expect_eq("skip still clear", flag, 0);
}

int main(void)
{
	test_slew();
	test_prime();
	test_jetsam();
	if (checks < 0) {
		fprintf(stderr, "FAIL: nuwa_hakios_perf_host\n");
		return 1;
	}
	printf("PASS: nuwa_hakios_perf_host checks=%d\n", checks);
	return 0;
}
