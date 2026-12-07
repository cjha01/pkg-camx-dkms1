/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#ifndef _CAM_IFE_HW_MGR_ADDONS_H_
#define _CAM_IFE_HW_MGR_ADDONS_H_

#include "cam_ife_hw_mgr.h"

int cam_ife_mgr_update_sensor_grp_stream_cfg(void *hw_mgr_priv, void *hw_cfg_args);

void cam_ife_mgr_clear_sensor_stream_cfg_grp(uint32_t grp_cfg_idx);

int cam_ife_mgr_check_per_port_enable(struct cam_ife_hw_mgr_ctx *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port);

void cam_ife_mgr_put_per_port_ref(struct cam_ife_hw_mgr_ctx *ife_ctx);

void cam_ife_hw_mgr_update_res_virtual_mapping_table(
	struct cam_ife_hw_mgr_ctx *ife_ctx, uint32_t path_res_id,
	uint32_t out_port_res_type);

int cam_ife_hw_mgr_get_virtual_mapping_out_port(void *priv, uint32_t out_port_id,
	bool is_virtual_rdi);

int cam_ife_hw_mgr_update_vc_dt_stream_grp(struct cam_isp_hw_mgr_res *isp_res,
	int index, enum cam_ife_pix_path_res_id path_res_id, int *stream_cfg_idx);

void cam_ife_hw_mgr_undo_vc_dt_stream_grp(int index, int stream_cfg_idx);

/*
 * Per-port acquire for one context: reserve the sensor group's CSID/CID,
 * VFE_IN and VFE_OUT pool if this is the first context in the group to get
 * here, then link this context's share of it either way. Replaces every
 * per-context acquire for a per-port context.
 *
 * @acq_res_id, @acquired_hw_id and @acquired_hw_path carry the same meaning as
 * on the per-context path and are filled by the link step.
 */
int cam_ife_hw_mgr_acquire_res_stream_grp(struct cam_ife_hw_mgr_ctx *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port, uint32_t *acq_res_id,
	uint32_t *acquired_hw_id, uint32_t *acquired_hw_path);

void cam_ife_hw_mgr_unlink_hw_res(struct cam_ife_hw_mgr_ctx *ife_ctx);

void cam_ife_hw_mgr_free_hw_ctx(struct cam_ife_hw_mgr_stream_grp_config *grp_cfg);

#endif /* _CAM_IFE_HW_MGR_ADDONS_H_ */
