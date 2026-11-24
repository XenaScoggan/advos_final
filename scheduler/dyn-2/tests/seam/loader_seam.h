/* Handle on the REAL userspace loader (scheduler/dyn-2/scx_dyn2.c) compiled for the host.
 * The loader's source is included verbatim by loader_seam.c, with only main(), fopen() and usleep()
 * redirected, and libbpf / <scx/common.h> / the skeleton replaced by in-memory fakes. So the tests
 * exercise the code that actually ships, not a copy of it. */
#ifndef LOADER_SEAM_H
#define LOADER_SEAM_H
#ifdef __cplusplus
extern "C" {
#endif

    struct seam_loader_state {
        unsigned limit, cap;
        unsigned feedback_seq, feedback_p99_us, feedback_slo_us;
    };

    /* the rodata the loader set before load */
    struct seam_rodata {
        unsigned batch_on, slo_floor, slo_cap, util_hi, util_lo, calm_periods, borrow_on;
        unsigned long long batch_ns, period_ns, delay_hi_ns, delay_lo_ns, borrow_slice_ns;
    };

    /* back to a freshly started process: loader globals, fake maps and counters */
    void seam_reset(void);

    /* the loader's real main(); returns its exit code */
    int seam_main(int argc, char** argv);

    /* one iteration of the loader's loop body (feedback in, kernel decision out) / its report */
    void seam_poll(void);
    void seam_report(void);
    void seam_state_get(struct seam_loader_state *out);
    void seam_rodata_get(struct seam_rodata *out);

    /* the machine as the loader sees it */
    void seam_set_possible_cpus(int n);                       /* libbpf_num_possible_cpus() (<= 16) */
    void seam_set_online_file(const char *path);              /* stands for /sys/devices/system/cpu/online */
    void seam_set_loop_iterations(int n);                     /* main loop runs n times, then "the scheduler exits" */
    void seam_set_runnable(unsigned cls, unsigned value);     /* fake BPF maps the report reads */
    void seam_set_cpu_class(unsigned cpu, unsigned cls);
    void seam_set_stat(unsigned idx, unsigned cpu, unsigned long long value);
    void seam_set_kernel_limit(unsigned limit);               /* what the kernel controller decided */
    void seam_set_ctrl_report(unsigned long long delay_ns, unsigned util, unsigned lend,
                              unsigned long long periods);

    /* what the loader did to the (fake) kernel */
    unsigned seam_guard_p99(void);                            /* slo_guard map, written by the loader */
    unsigned seam_guard_slo(void);
    unsigned seam_guard_writes(void);
    unsigned seam_loads(void);
    unsigned seam_attaches(void);
    unsigned seam_link_destroys(void);
    unsigned seam_sleeps(void);                               /* usleep() calls (made instant) */

#ifdef __cplusplus
}
#endif
#endif