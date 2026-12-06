/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_SOC_MEDIATEK_MTK_SCPSYS_H
#define _LINUX_SOC_MEDIATEK_MTK_SCPSYS_H

#include <linux/types.h>

#define MTK_SCPSYS_DISP_ACK_MASK 0x00000008U

enum mtk_scpsys_disp_ack_state {
	MTK_SCPSYS_DISP_ACK_UNKNOWN = 0,
	MTK_SCPSYS_DISP_ACK_OFF,
	MTK_SCPSYS_DISP_ACK_ON,
};

enum mtk_scpsys_disp_ack_stage {
	MTK_SCPSYS_DISP_ACK_STAGE_NONE = 0,
	MTK_SCPSYS_DISP_ACK_STAGE_PROBE_START,
	MTK_SCPSYS_DISP_ACK_STAGE_PROBE_READ_ERROR,
	MTK_SCPSYS_DISP_ACK_STAGE_PROBE_SNAPSHOT,
};

/* Historical provider-owned observation; it is not a live status read. */
struct mtk_scpsys_disp_ack {
	u32 status1;
	u32 status2;
	unsigned long observed_jiffies;
	enum mtk_scpsys_disp_ack_stage stage;
	enum mtk_scpsys_disp_ack_state state;
	bool valid;
	bool safe;
};

int mtk_scpsys_get_last_disp_ack(struct mtk_scpsys_disp_ack *ack);

#endif /* _LINUX_SOC_MEDIATEK_MTK_SCPSYS_H */
