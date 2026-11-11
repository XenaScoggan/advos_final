/* SPDX-License-Identifier: GPL-2.0 */
#ifndef LAB3_STATS_H
#define LAB3_STATS_H
/* Keep the loader's JSON fields in this order. */
enum lab3_stat {
	LAB3_STAT_LOCAL,
	LAB3_STAT_GLOBAL,
	LAB3_STAT_SELECT,
	LAB3_STAT_RUNNING,
	LAB3_STAT_STOPPING,
	LAB3_STAT_INVALID,
	LAB3_STAT_SERVICE,
	LAB3_STAT_CHARGE,
	LAB3_STAT_COUNT
};
#endif
