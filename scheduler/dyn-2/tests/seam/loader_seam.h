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
        unsigned limit, cap, floor, half;
        unsigned feedback_seq, feedback_p99_us, feedback_slo_us;
        unsigned window[1], window_len;
    };

    /* back to a freshly started process: loader globals, fake maps and counters */
    void seam_reset(void);

    /* the loader's real main(); returns its exit code */
    int seam_main(int argc, char** argv);

    /* the loader's real read_feedback(skel) / report(skel) */
    void seam_read_feedback(void);                            /* one 100 ms tick of the fake clock, then read_feedback() */
    unsigned long long seam_now_ms(void);                     /* fake CLOCK_MONOTONIC, in ms */
    void seam_report(void);
    void seam_state_get(struct seam_loader_state *out);
    
    /* the machine as the loader sees it */
    void seam_set_possible_cpus(int n);                       /* libbpf_num_possible_cpus() (<= 16) */
    void seam_set_online_file(const char *path);              /* stands for /sys/devices/system/cpu/online */
    void seam_set_loop_iterations(int n);                     /* main loop runs n times, then "the scheduler exits" */
    void seam_set_runnable(unsigned cls, unsigned value);     /* fake BPF maps the report reads */
    void seam_set_cpu_class(unsigned cpu, unsigned cls);
    void seam_set_stat(unsigned idx, unsigned cpu, unsigned long long value);
    
    /* what the loader did to the (fake) kernel */
    unsigned seam_limit_map(void);
    unsigned seam_floor_map(void);
    unsigned seam_limit_writes(void);
    unsigned seam_floor_writes(void);
    unsigned seam_loads(void);
    unsigned seam_attaches(void);
    unsigned seam_link_destroys(void);
    unsigned seam_sleeps(void);                               /* usleep() calls (made instant) */

#ifdef __cplusplus
}
#endif
#endif