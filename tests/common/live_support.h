#ifndef LIVE_SUPPORT_H
#define LIVE_SUPPORT_H
#include <gtest/gtest.h>
#include <unistd.h>
#include "live_harness.h"

#define REQUIRE_SCHED_EXT()                                                             \
    do {                                                                                \
        if (geteuid() != 0) GTEST_SKIP() << "live test needs root";                     \
        if (access("/sys/kernel/sched_ext", F_OK) != 0)                                 \
            GTEST_SKIP() << "kernel without sched_ext (/sys/kernel/sched_ext missing)"; \
    } while(0)                                                                          \

#endif