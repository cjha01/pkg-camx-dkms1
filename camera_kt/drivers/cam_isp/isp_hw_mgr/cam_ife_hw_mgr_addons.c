// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include "cam_isp_hw_mgr_intf.h"
#include "cam_isp_hw.h"
#include "cam_vfe_hw_intf.h"
#include "cam_ife_hw_mgr.h"
#include "cam_ife_hw_mgr_addons.h"
#include "cam_packet_util.h"
#include "cam_debug_util.h"

extern struct cam_ife_hw_mgr_sensor_grp_cfg  g_ife_sns_grp_cfg;
extern struct mutex                          g_ife_sns_grp_cfg_lock;
extern struct cam_ife_hw_mgr                 g_ife_hw_mgr;
extern uint32_t                              max_ife_out_res;

static void cam_ife_mgr_dump_sensor_grp_stream_cfg(void)
{
	uint32_t i, j, k;
	struct cam_ife_hw_mgr_stream_grp_config  *grp_cfg;

	CAM_DBG(CAM_ISP, "num_grp_cfg :%u", g_ife_sns_grp_cfg.num_grp_cfg);

	for (i = 0; i < CAM_ISP_STREAM_GROUP_CFG_MAX; i++) {
		if (!g_ife_sns_grp_cfg.grp_cfg[i])
			continue;

		grp_cfg = g_ife_sns_grp_cfg.grp_cfg[i];
		CAM_DBG(CAM_ISP,
			"grp_cfg[%u]: res_type:0x%x lane_type:%u lane_num:%u lane_cfg:0x%x feature_mask:0x%x stream_cfg_cnt:%u acquire_cnt:%u hw_ctx_cnt:%u",
			i, grp_cfg->res_type, grp_cfg->lane_type, grp_cfg->lane_num,
			grp_cfg->lane_cfg, grp_cfg->feature_mask, grp_cfg->stream_cfg_cnt,
			grp_cfg->acquire_cnt, grp_cfg->hw_ctx_cnt);

		for (j = 0; j < grp_cfg->stream_cfg_cnt; j++) {
			CAM_DBG(CAM_ISP,
				"i:%u sensor_id:%u context_id:%u vc:%u dt:%u decode_fmt:%u path_id:%u rdi:%u",
				i, grp_cfg->stream_cfg[j].sensor_id,
				grp_cfg->stream_cfg[j].context_id,
				grp_cfg->stream_cfg[j].vc, grp_cfg->stream_cfg[j].dt,
				grp_cfg->stream_cfg[j].decode_format,
				grp_cfg->stream_cfg[j].path_id,
				grp_cfg->stream_cfg[j].num_valid_vc_dt_rdi);

			for (k = 0; k < grp_cfg->stream_cfg[j].num_valid_vc_dt_rdi; k++)
				CAM_DBG(CAM_ISP, "RDI VC_DT k: %u vc:%u dt: %u", k,
					grp_cfg->stream_cfg[j].rdi_vc[k],
					grp_cfg->stream_cfg[j].rdi_dt[k]);
		}
	}
}

void cam_ife_mgr_clear_sensor_stream_cfg_grp(uint32_t grp_cfg_idx)
{
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg =
		g_ife_sns_grp_cfg.grp_cfg[grp_cfg_idx];

	if (!grp_cfg)
		return;

	/*
	 * Done here, not at the release-path call site, so that no caller can
	 * free a slot and leak its pool. res_pool itself is inline storage.
	 */
	cam_ife_hw_mgr_free_hw_ctx(grp_cfg);
	mutex_destroy(&grp_cfg->lock);
	kfree(grp_cfg->res_list_ife_out);
	kfree(grp_cfg);
	g_ife_sns_grp_cfg.grp_cfg[grp_cfg_idx] = NULL;
	g_ife_sns_grp_cfg.num_grp_cfg--;
}

static struct cam_ife_hw_mgr_stream_grp_config *cam_ife_mgr_get_free_grp_cfg(uint32_t *grp_idx)
{
	uint32_t i;

	for (i = 0; i < CAM_ISP_STREAM_GROUP_CFG_MAX; i++) {
		if (g_ife_sns_grp_cfg.grp_cfg[i])
			continue;
		g_ife_sns_grp_cfg.grp_cfg[i] = kzalloc(
			sizeof(struct cam_ife_hw_mgr_stream_grp_config), GFP_KERNEL);
		if (!g_ife_sns_grp_cfg.grp_cfg[i]) {
			CAM_ERR(CAM_ISP, "Alloc failed for grp_cfg[%d]", i);
			return ERR_PTR(-ENOMEM);
		}
		/*
		 * Counted here so num_grp_cfg always equals the number of live
		 * slots, even for a group reclaimed half-built below.
		 */
		g_ife_sns_grp_cfg.num_grp_cfg++;
		break;
	}

	if (i == CAM_ISP_STREAM_GROUP_CFG_MAX) {
		CAM_ERR(CAM_ISP, "No uninitialized g_ife_sns_grp_cfg.grp_cfg found");
		return ERR_PTR(-ENOENT);
	}

	*grp_idx = i;
	return g_ife_sns_grp_cfg.grp_cfg[i];
}

static bool cam_ife_hw_mgr_check_sensor_id(uint32_t sensor_id, uint32_t *grp_idx)
{
	uint32_t i, j;
	bool rc = false;
	struct cam_ife_hw_mgr_stream_grp_config  *grp_cfg;

	for (i = 0; i < CAM_ISP_STREAM_GROUP_CFG_MAX; i++) {
		if (!g_ife_sns_grp_cfg.grp_cfg[i])
			continue;

		grp_cfg = g_ife_sns_grp_cfg.grp_cfg[i];
		for (j = 0; j < grp_cfg->stream_cfg_cnt; j++) {
			if (sensor_id == grp_cfg->stream_cfg[j].sensor_id) {
				rc = true;
				*grp_idx = i;
				break;
			}
		}
		if (rc)
			break;
	}
	return rc;
}

static int cam_ife_hw_mgr_check_for_duplicate_grp_info(
	struct cam_isp_stream_grp_config *stream_grp_cfg)
{
	uint32_t i, grp_idx;

	for (i = 0; i < stream_grp_cfg->stream_cfg_cnt; i++) {
		if (!cam_ife_hw_mgr_check_sensor_id(
			stream_grp_cfg->stream_cfg[i].sensor_id, &grp_idx))
			continue;

		if (g_ife_sns_grp_cfg.grp_cfg[grp_idx]->acquire_cnt) {
			CAM_ERR(CAM_ISP,
				"grp_cfg[%d] is already updated with sensor_id:%d and acquired with acquire_cnt:%d",
				grp_idx, stream_grp_cfg->stream_cfg[i].sensor_id,
				g_ife_sns_grp_cfg.grp_cfg[grp_idx]->acquire_cnt);
			return -EINVAL;
		}
		cam_ife_mgr_clear_sensor_stream_cfg_grp(grp_idx);
	}
	return 0;
}

static int cam_ife_mgr_update_vc_dt_sensor_stream_cfg(
	uint32_t                 path_id,
	uint32_t                 vc,
	uint32_t                 dt,
	int                      idx,
	int                      stream_idx)
{
	int   j;
	struct cam_ife_hw_mgr_stream_grp_config  *grp_cfg;

	grp_cfg = g_ife_sns_grp_cfg.grp_cfg[idx];

	switch (path_id) {
	case CAM_ISP_VIRTUAL_RDI0_PATH:
	case CAM_ISP_VIRTUAL_RDI1_PATH:
	case CAM_ISP_VIRTUAL_RDI2_PATH:
	case CAM_ISP_VIRTUAL_RDI3_PATH:
		/*
		 * Bin on the num_valid_vc_dt_rdi cursor, not on a
		 * vc == 0 && dt == 0 test: 0 is a legitimate CSI vc and dt, so
		 * it cannot serve as an "unset" sentinel.
		 */
		j = grp_cfg->stream_cfg[stream_idx].num_valid_vc_dt_rdi;
		if (j >= CAM_ISP_VC_DT_CFG) {
			CAM_ERR(CAM_ISP, "no free vc-dt available to update");
			return -ENOSPC;
		}
		grp_cfg->stream_cfg[stream_idx].rdi_vc[j] = vc;
		grp_cfg->stream_cfg[stream_idx].rdi_dt[j] = dt;
		grp_cfg->stream_cfg[stream_idx].num_valid_vc_dt_rdi++;
		CAM_DBG(CAM_ISP,
			"Incrementing for g_ife_sns_grp_cfg.grp_cfg[%d]->stream_cfg[%d].num_valid_vc_dt_rdi: %d",
			idx, stream_idx,
			grp_cfg->stream_cfg[stream_idx].num_valid_vc_dt_rdi);
		return 0;
	default:
		CAM_ERR(CAM_ISP, "invalid path_id :%d for sensor_id :%d",
			path_id, grp_cfg->stream_cfg[stream_idx].sensor_id);
		return -EINVAL;
	}
}

static void cam_ife_mgr_handle_sensor_grp_cfg_update_fail(
	struct cam_isp_sensor_group_config *sensor_grp_config, int sensor_grp_stream_idx)
{
	int i, j;
	uint32_t grp_idx;
	struct cam_isp_stream_grp_config *stream_grp_cfg;

	for (i = sensor_grp_stream_idx; i >= 0; i--) {
		stream_grp_cfg = &sensor_grp_config->stream_grp_cfg[i];
		for (j = 0; j < stream_grp_cfg->stream_cfg_cnt; j++) {
			if (cam_ife_hw_mgr_check_sensor_id(
				stream_grp_cfg->stream_cfg[j].sensor_id, &grp_idx))
				cam_ife_mgr_clear_sensor_stream_cfg_grp(grp_idx);
		}
	}
}

int cam_ife_mgr_update_sensor_grp_stream_cfg(void *hw_mgr_priv, void *hw_cfg_args)
{
	int rc = 0;
	int i, j;
	uint32_t grp_idx = 0;
	bool grp_cfg_taken;
	struct cam_update_sensor_stream_cfg_cmd  *cfg_cmd = hw_cfg_args;
	struct cam_ife_hw_mgr_stream_grp_config  *grp_cfg;
	struct cam_isp_sensor_group_config       *sensor_grp_config = NULL;
	struct cam_isp_stream_grp_config         *stream_grp_cfg;

	if (!cfg_cmd || cfg_cmd->size < sizeof(*cfg_cmd)) {
		CAM_ERR(CAM_ISP, "invalid cfg_cmd size:%u expected:%zu",
			cfg_cmd ? cfg_cmd->size : 0, sizeof(*cfg_cmd));
		return -EINVAL;
	}

	/*
	 * The fixed sizeof() is intentional: num_grp_cfg indexes a
	 * fixed-size array and is bounds-checked below.
	 */
	sensor_grp_config = memdup_user(u64_to_user_ptr(cfg_cmd->cfg_handle),
		sizeof(struct cam_isp_sensor_group_config));
	if (IS_ERR(sensor_grp_config)) {
		rc = PTR_ERR(sensor_grp_config);
		CAM_ERR(CAM_ISP, "failed to copy sensor group config data from user, rc:%d",
			rc);
		return rc;
	}

	if (!sensor_grp_config->num_grp_cfg ||
		sensor_grp_config->num_grp_cfg > CAM_ISP_STREAM_GROUP_CFG_MAX) {
		CAM_ERR(CAM_ISP, "invalid num_grp_cfg:%u max supported value:%u",
			sensor_grp_config->num_grp_cfg, CAM_ISP_STREAM_GROUP_CFG_MAX);
		kfree(sensor_grp_config);
		return -EINVAL;
	}

	mutex_lock(&g_ife_sns_grp_cfg_lock);

	for (i = 0; i < sensor_grp_config->num_grp_cfg; i++) {
		stream_grp_cfg = &sensor_grp_config->stream_grp_cfg[i];
		grp_cfg_taken = false;

		if (!stream_grp_cfg->stream_cfg_cnt ||
			stream_grp_cfg->stream_cfg_cnt > CAM_ISP_STREAM_CFG_MAX) {
			CAM_ERR(CAM_ISP,
				"stream config count %u exceed max supported value %u for stream_grp_cfg idx:%d",
				stream_grp_cfg->stream_cfg_cnt, CAM_ISP_STREAM_CFG_MAX, i);
			rc = -EINVAL;
			goto err;
		}

		rc = cam_ife_hw_mgr_check_for_duplicate_grp_info(stream_grp_cfg);
		if (rc) {
			CAM_ERR(CAM_ISP,
				"Invalid sensor group config data update request for stream_grp_cfg[%d]",
				i);
			goto err;
		}

		grp_cfg = cam_ife_mgr_get_free_grp_cfg(&grp_idx);
		if (IS_ERR(grp_cfg)) {
			CAM_ERR(CAM_ISP,
				"Failed to get free grp cfg for grp:%d sensor_grp_config->num_grp_cfg:%u g_ife_sns_grp_cfg.num_grp_cfg:%u",
				i, sensor_grp_config->num_grp_cfg, g_ife_sns_grp_cfg.num_grp_cfg);
			rc = PTR_ERR(grp_cfg);
			goto err;
		}
		grp_cfg_taken = true;

		/* init the group-owned resource pool */
		INIT_LIST_HEAD(&grp_cfg->free_res_list);
		INIT_LIST_HEAD(&grp_cfg->res_ife_cid_list);
		INIT_LIST_HEAD(&grp_cfg->res_ife_csid_list);
		INIT_LIST_HEAD(&grp_cfg->res_ife_src_list);
		mutex_init(&grp_cfg->lock);

		for (j = 0; j < CAM_IFE_HW_STREAM_GRP_RES_POOL_MAX; j++) {
			INIT_LIST_HEAD(&grp_cfg->res_pool[j].list);
			list_add_tail(&grp_cfg->res_pool[j].list,
				&grp_cfg->free_res_list);
		}

		grp_cfg->res_type     = stream_grp_cfg->res_type;
		grp_cfg->lane_type    = stream_grp_cfg->lane_type;
		grp_cfg->lane_num     = stream_grp_cfg->lane_num;
		grp_cfg->lane_cfg     = stream_grp_cfg->lane_cfg;
		grp_cfg->feature_mask = stream_grp_cfg->feature_mask;

		for (j = 0; j < stream_grp_cfg->stream_cfg_cnt; j++) {
			grp_cfg->stream_cfg[j].sensor_id =
				stream_grp_cfg->stream_cfg[j].sensor_id;
			grp_cfg->stream_cfg[j].context_id =
				stream_grp_cfg->stream_cfg[j].context_id;
			grp_cfg->stream_cfg[j].vc = stream_grp_cfg->stream_cfg[j].vc;
			grp_cfg->stream_cfg[j].dt = stream_grp_cfg->stream_cfg[j].dt;
			grp_cfg->stream_cfg[j].decode_format =
				stream_grp_cfg->stream_cfg[j].decode_format;
			grp_cfg->stream_cfg[j].path_id =
				stream_grp_cfg->stream_cfg[j].path_id;

			rc = cam_ife_mgr_update_vc_dt_sensor_stream_cfg(
					stream_grp_cfg->stream_cfg[j].path_id,
					stream_grp_cfg->stream_cfg[j].vc,
					stream_grp_cfg->stream_cfg[j].dt, grp_idx, j);
			if (rc) {
				CAM_ERR(CAM_ISP,
					"Invalid path_id :%u sensor_id:%u num_valid_vc_dt_rdi:%u",
					stream_grp_cfg->stream_cfg[j].path_id,
					stream_grp_cfg->stream_cfg[j].sensor_id,
					grp_cfg->stream_cfg[j].num_valid_vc_dt_rdi);
				goto err;
			}
			grp_cfg->stream_cfg_cnt++;
		}

		/*
		 * Size the group's CSID pool from what was just registered:
		 * every binned vc/dt pair needs one CID + one PATH.
		 */
		for (j = 0; j < grp_cfg->stream_cfg_cnt; j++)
			grp_cfg->rdi_stream_cfg_cnt +=
				grp_cfg->stream_cfg[j].num_valid_vc_dt_rdi;

		/*
		 * One wrapper per layer the group owns - CID, CSID PATH,
		 * VFE_IN. VFE_OUT is indexed out of res_list_ife_out.
		 */
		if (grp_cfg->rdi_stream_cfg_cnt * 3 >
			CAM_IFE_HW_STREAM_GRP_RES_POOL_MAX) {
			CAM_ERR(CAM_ISP,
				"grp_cfg[%u]: %u registered RDI streams does not fit pool size %u",
				grp_idx, grp_cfg->rdi_stream_cfg_cnt,
				CAM_IFE_HW_STREAM_GRP_RES_POOL_MAX);
			rc = -EINVAL;
			goto err;
		}

		/*
		 * VFE_OUT is addressed by res_id & 0xFF, so the group needs
		 * the same max_ife_out_res sized array a context has.
		 */
		grp_cfg->res_list_ife_out = kcalloc(max_ife_out_res,
			sizeof(struct cam_isp_hw_mgr_res), GFP_KERNEL);
		if (!grp_cfg->res_list_ife_out) {
			CAM_ERR(CAM_ISP, "Alloc failed for grp_cfg[%u] ife out res list",
				grp_idx);
			rc = -ENOMEM;
			goto err;
		}

		for (j = 0; j < max_ife_out_res; j++)
			INIT_LIST_HEAD(&grp_cfg->res_list_ife_out[j].list);

		CAM_DBG(CAM_ISP, "grp_cfg[%u]: stream_cfg_cnt:%u rdi_stream_cfg_cnt:%u",
			grp_idx, grp_cfg->stream_cfg_cnt, grp_cfg->rdi_stream_cfg_cnt);
	}

	cam_ife_mgr_dump_sensor_grp_stream_cfg();
	mutex_unlock(&g_ife_sns_grp_cfg_lock);
	kfree(sensor_grp_config);
	return 0;
err:
	/*
	 * Reclaim the half-built group, then every group committed earlier in
	 * this call: a failed ioctl must not leave a partially-registered
	 * prefix enabling per-port for some of the sensors.
	 */
	if (grp_cfg_taken)
		cam_ife_mgr_clear_sensor_stream_cfg_grp(grp_idx);
	cam_ife_mgr_handle_sensor_grp_cfg_update_fail(sensor_grp_config, i - 1);
	mutex_unlock(&g_ife_sns_grp_cfg_lock);
	kfree(sensor_grp_config);
	return rc;
}

/* Stops a context riding another sensor's resources with an unregistered vc/dt */
static int cam_ife_mgr_hw_validate_vc_dt_stream_grp(
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg,
	struct cam_isp_in_port_generic_info *in_port)
{
	uint32_t i, j;
	bool matched;

	for (i = 0; i < in_port->num_valid_vc_dt; i++) {
		matched = false;
		for (j = 0; j < grp_cfg->stream_cfg_cnt; j++) {
			if (grp_cfg->stream_cfg[j].sensor_id == in_port->sensor_id &&
				grp_cfg->stream_cfg[j].vc == in_port->vc[i] &&
				grp_cfg->stream_cfg[j].dt == in_port->dt[i]) {
				matched = true;
				CAM_DBG(CAM_ISP,
					"vc/dt MATCH: sensor_id=%u vc=%u dt=%u matches registered stream_cfg[%u]",
					in_port->sensor_id, in_port->vc[i], in_port->dt[i], j);
				break;
			}
		}
		if (!matched) {
			CAM_ERR(CAM_ISP,
				"sensor:%u vc:%u dt:%u not registered in per-port stream group config, stream_cfg_cnt:%u",
				in_port->sensor_id, in_port->vc[i], in_port->dt[i],
				grp_cfg->stream_cfg_cnt);
			return -EINVAL;
		}
	}
	CAM_DBG(CAM_ISP, "VALIDATION PASS: all %u vc/dt pairs matched for sensor_id=%u",
		in_port->num_valid_vc_dt, in_port->sensor_id);
	return 0;
}

int cam_ife_mgr_check_per_port_enable(struct cam_ife_hw_mgr_ctx *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port)
{
	uint32_t grp_idx;
	bool     found;
	int      rc;

	in_port->per_port_en = false;

	mutex_lock(&g_ife_sns_grp_cfg_lock);
	found = cam_ife_hw_mgr_check_sensor_id(in_port->sensor_id, &grp_idx);
	if (found && (in_port->feature_flag & CAM_ISP_PARAM_DYNAMIC_RDI_EN)) {
		mutex_unlock(&g_ife_sns_grp_cfg_lock);
		CAM_ERR(CAM_ISP, "sensor:%u cannot use per-port with dynamic RDI",
			in_port->sensor_id);
		return -EINVAL;
	}

	if (found && !ife_ctx->is_offline && !in_port->usage_type) {
		/*
		 * A ctx carries one per_port_grp_index, so every in_port that
		 * resolves must resolve to the same group.
		 */
		if (ife_ctx->per_port_en &&
			ife_ctx->per_port_grp_index != grp_idx) {
			mutex_unlock(&g_ife_sns_grp_cfg_lock);
			CAM_ERR(CAM_ISP,
				"ctx:%u sensor:%u maps to grp:%u, ctx already bound to grp:%u",
				ife_ctx->ctx_index, in_port->sensor_id, grp_idx,
				ife_ctx->per_port_grp_index);
			return -EINVAL;
		}

		rc = cam_ife_mgr_hw_validate_vc_dt_stream_grp(
			g_ife_sns_grp_cfg.grp_cfg[grp_idx], in_port);
		if (rc) {
			mutex_unlock(&g_ife_sns_grp_cfg_lock);
			return rc;
		}
		in_port->per_port_en = true;

		/*
		 * One reference per ctx, not per in_port: the release path
		 * drops exactly one. Taken while the lock is still held,
		 * because a concurrent CAM_UPDATE_SENSOR_STREAM_CONFIG
		 * kfree()s an idle (acquire_cnt == 0) slot, which would leave
		 * this ctx pointing at freed memory. Dropped by
		 * cam_ife_hw_mgr_release_hw_for_ctx(), or by
		 * cam_ife_mgr_put_per_port_ref() on the acquire error paths.
		 */
		if (!ife_ctx->per_port_en) {
			ife_ctx->per_port_en = true;
			ife_ctx->per_port_grp_index = grp_idx;
			ife_ctx->virtual_rdi_mapping_cb =
				cam_ife_hw_mgr_get_virtual_mapping_out_port;
			g_ife_sns_grp_cfg.grp_cfg[grp_idx]->acquire_cnt++;
		}
	}
	mutex_unlock(&g_ife_sns_grp_cfg_lock);

	CAM_DBG(CAM_ISP, "sensor_id:%u registry:%s per_port:%u", in_port->sensor_id,
		found ? "hit" : "miss", in_port->per_port_en);
	return 0;
}

/*
 * For acquire error paths that bail out before
 * cam_ife_hw_mgr_release_hw_for_ctx() would run. Also clears the per-port ctx
 * state, so a ctx returned to free_ctx_list carries nothing stale.
 */
void cam_ife_mgr_put_per_port_ref(struct cam_ife_hw_mgr_ctx *ife_ctx)
{
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg;

	if (!ife_ctx || !ife_ctx->per_port_en)
		return;

	mutex_lock(&g_ife_sns_grp_cfg_lock);
	grp_cfg = (ife_ctx->per_port_grp_index < CAM_IFE_SENSOR_GROUP_MAX) ?
		g_ife_sns_grp_cfg.grp_cfg[ife_ctx->per_port_grp_index] : NULL;
	if (grp_cfg && grp_cfg->acquire_cnt > 0)
		grp_cfg->acquire_cnt--;
	CAM_DBG(CAM_ISP, "ctx:%d dropping per-port ref on grp_cfg[%u], acquire_cnt now=%u",
		ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
		grp_cfg ? grp_cfg->acquire_cnt : 0);
	mutex_unlock(&g_ife_sns_grp_cfg_lock);

	memset(&ife_ctx->mapping_table, 0, sizeof(ife_ctx->mapping_table));
	ife_ctx->per_port_en = false;
	ife_ctx->per_port_grp_index = 0;
	ife_ctx->per_port_hw_ctx_taken = false;
	ife_ctx->virtual_rdi_mapping_cb = NULL;
}

void cam_ife_hw_mgr_update_res_virtual_mapping_table(
	struct cam_ife_hw_mgr_ctx  *ife_ctx,
	uint32_t                    path_res_id,
	uint32_t                    out_port_res_type)
{
	int i;
	uint32_t vfe_out_res_id;

	/*
	 * Physical RDI out ports are entered too, mapping to themselves: a
	 * per-port ctx is selected by sensor_id, so nothing obliges the client
	 * to present virtual out ports, and the link path resolves every RDI
	 * out port through this table.
	 */
	if (!cam_ife_hw_mgr_is_rdi_res(out_port_res_type))
		return;

	switch (path_res_id) {
	case CAM_IFE_PIX_PATH_RES_RDI_0:
		vfe_out_res_id = CAM_ISP_IFE_OUT_RES_RDI_0;
		break;
	case CAM_IFE_PIX_PATH_RES_RDI_1:
		vfe_out_res_id = CAM_ISP_IFE_OUT_RES_RDI_1;
		break;
	case CAM_IFE_PIX_PATH_RES_RDI_2:
		vfe_out_res_id = CAM_ISP_IFE_OUT_RES_RDI_2;
		break;
	case CAM_IFE_PIX_PATH_RES_RDI_3:
		vfe_out_res_id = CAM_ISP_IFE_OUT_RES_RDI_3;
		break;
	default:
		CAM_ERR(CAM_ISP, "invalid csid path_res_id:%d for virtual rdi mapping",
			path_res_id);
		return;
	}

	for (i = 0; i < CAM_IFE_CSID_RDI_MAX; i++) {
		if (ife_ctx->mapping_table.virtual_rdi[i])
			continue;
		ife_ctx->mapping_table.virtual_rdi[i] = out_port_res_type;
		ife_ctx->mapping_table.acquired_rdi[i] = vfe_out_res_id;
		ife_ctx->mapping_table.rdi_path_count++;
		CAM_DBG(CAM_ISP,
			"ctx:%u virtual_rdi:0x%x acquired_rdi:0x%x rdi_path_count:%d",
			ife_ctx->ctx_index, out_port_res_type, vfe_out_res_id,
			ife_ctx->mapping_table.rdi_path_count);
		break;
	}

	if (i == CAM_IFE_CSID_RDI_MAX)
		CAM_ERR(CAM_ISP,
			"ctx:%u virtual rdi mapping table full, cannot map virtual_rdi:0x%x acquired_rdi:0x%x rdi_path_count:%d",
			ife_ctx->ctx_index, out_port_res_type, vfe_out_res_id,
			ife_ctx->mapping_table.rdi_path_count);
}

int cam_ife_hw_mgr_get_virtual_mapping_out_port(
	void *priv, uint32_t out_port_id, bool is_virtual_rdi)
{
	int i;
	int out_port = -1;
	struct cam_ife_hw_mgr_ctx *ife_ctx = (struct cam_ife_hw_mgr_ctx *)priv;

	if (!cam_ife_hw_mgr_is_rdi_res(out_port_id)) {
		return out_port_id;
	}

	for (i = 0; i < ife_ctx->mapping_table.rdi_path_count; i++) {
		if (is_virtual_rdi) {
			if (ife_ctx->mapping_table.virtual_rdi[i] == out_port_id) {
				out_port = ife_ctx->mapping_table.acquired_rdi[i];
				CAM_DBG(CAM_ISP,
					"MATCH: virtual_rdi[%d]=0x%x -> acquired_rdi[%d]=0x%x (virtual->physical)",
					i, out_port_id, i, out_port);
				break;
			}
		} else {
			if (ife_ctx->mapping_table.acquired_rdi[i] == out_port_id) {
				out_port = ife_ctx->mapping_table.virtual_rdi[i];
				CAM_DBG(CAM_ISP,
					"MATCH: acquired_rdi[%d]=0x%x -> virtual_rdi[%d]=0x%x (physical->virtual)",
					i, out_port_id, i, out_port);
				break;
			}
		}
	}

	if (out_port < 0) {
		CAM_ERR(CAM_ISP,
			"No match found ctx:%u rdi_path_cnt:%d %s_out_port:0x%x",
			ife_ctx->ctx_index, ife_ctx->mapping_table.rdi_path_count,
			is_virtual_rdi ? "virtual" : "acquired", out_port_id);
		return -EINVAL;
	}

	return out_port;
}

/*
 * Distributes one binned vc/dt/decode_format triple onto isp_res, advancing
 * the owning stream_cfg entry's rdi_vc_dt_updated cursor. *stream_cfg_idx
 * reports which entry was advanced, for cam_ife_hw_mgr_undo_vc_dt_stream_grp();
 * the caller cannot re-derive it, since the first entry with spare capacity is
 * not necessarily the first with a non-zero cursor.
 */
int cam_ife_hw_mgr_update_vc_dt_stream_grp(struct cam_isp_hw_mgr_res *isp_res,
	int index, enum cam_ife_pix_path_res_id path_res_id, int *stream_cfg_idx)
{
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg;
	int i, j;

	*stream_cfg_idx = -1;

	if (index < 0 || index >= CAM_IFE_SENSOR_GROUP_MAX ||
		!g_ife_sns_grp_cfg.grp_cfg[index]) {
		CAM_ERR(CAM_ISP, "invalid stream_grp_index :%d", index);
		return -EINVAL;
	}
	grp_cfg = g_ife_sns_grp_cfg.grp_cfg[index];

	for (i = 0; i < grp_cfg->stream_cfg_cnt; i++) {
		j = grp_cfg->stream_cfg[i].rdi_vc_dt_updated;
		if (j < grp_cfg->stream_cfg[i].num_valid_vc_dt_rdi) {
			isp_res->per_port.vc            = grp_cfg->stream_cfg[i].rdi_vc[j];
			isp_res->per_port.dt            = grp_cfg->stream_cfg[i].rdi_dt[j];
			isp_res->per_port.decode_format =
				grp_cfg->stream_cfg[i].decode_format;
			grp_cfg->stream_cfg[i].rdi_vc_dt_updated++;
			*stream_cfg_idx = i;
			CAM_DBG(CAM_ISP,
				"distributed [i:%d][j:%d] vc=%u dt=%u decode_format=%u path_res_id=%d",
				i, j, isp_res->per_port.vc, isp_res->per_port.dt,
				isp_res->per_port.decode_format, path_res_id);
			return 0;
		}
	}
	CAM_ERR(CAM_ISP, "no valid vc-dt available, stream_grp_index :%d", index);
	return -EINVAL;
}

/*
 * Give back the slot taken by cam_ife_hw_mgr_update_vc_dt_stream_grp() when
 * the acquire fails further down. Mandatory, not tidiness: the cursor is only
 * reset wholesale at acquire_cnt == 0, which does not happen while a sibling
 * still streams, so a leaked increment burns one of CAM_ISP_STREAM_CFG_MAX
 * slots for the rest of the session.
 */
void cam_ife_hw_mgr_undo_vc_dt_stream_grp(int index, int stream_cfg_idx)
{
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg;

	if (index < 0 || index >= CAM_IFE_SENSOR_GROUP_MAX ||
		stream_cfg_idx < 0 || stream_cfg_idx >= CAM_ISP_STREAM_CFG_MAX ||
		!g_ife_sns_grp_cfg.grp_cfg[index])
		return;

	grp_cfg = g_ife_sns_grp_cfg.grp_cfg[index];

	if (stream_cfg_idx >= grp_cfg->stream_cfg_cnt ||
		!grp_cfg->stream_cfg[stream_cfg_idx].rdi_vc_dt_updated)
		return;

	grp_cfg->stream_cfg[stream_cfg_idx].rdi_vc_dt_updated--;
	CAM_DBG(CAM_ISP,
		"grp_cfg[%d] stream_cfg[%d]: returned vc/dt slot, rdi_vc_dt_updated now=%u",
		index, stream_cfg_idx,
		grp_cfg->stream_cfg[stream_cfg_idx].rdi_vc_dt_updated);
}

/*
 * Reserve the sensor group's whole CSID pool, on behalf of every per-port
 * context that will ever join it. Runs once per group, driven by the first
 * context to acquire; later siblings link instead of reserving.
 *
 * RDI-only, unlike reference camera/, which also branches on PXL/PPP/LCR:
 * cam_ife_mgr_update_vc_dt_sensor_stream_cfg() accepts no path other than
 * CAM_ISP_VIRTUAL_RDI0..3_PATH, so a group here can hold nothing else.
 */
static int cam_ife_hw_mgr_acquire_csid_res_stream_grp(
	struct cam_ife_hw_mgr_ctx           *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg)
{
	uint32_t acq_res_id = 0;
	int      rc = 0;

	if (!grp_cfg->rdi_stream_cfg_cnt) {
		CAM_ERR(CAM_ISP,
			"ctx:%u grp:%u no RDI streams registered, nothing to reserve",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index);
		return -EINVAL;
	}

	/*
	 * acq_res_id is a dummy: none of these paths belong to a context yet,
	 * so the write in cam_ife_hw_mgr_acquire_res_ife_csid_rdi() is guarded
	 * by if (!grp_cfg). The link step builds the real bitmap.
	 */
	rc = cam_ife_hw_mgr_acquire_res_ife_csid_rdi(ife_ctx, in_port,
		&acq_res_id, grp_cfg);
	if (rc) {
		CAM_ERR(CAM_ISP,
			"ctx:%u grp:%u acquire group CSID RDI pool failed rc:%d",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index, rc);
		return rc;
	}

	CAM_DBG(CAM_ISP, "ctx:%u grp:%u reserved %u RDI path(s) for the group",
		ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
		grp_cfg->rdi_stream_cfg_cnt);

	return 0;
}

/*
 * Unclaimed is part of the search, not a post-hoc check: two sensors in a
 * group may legitimately register the same vc/dt on different CSID blocks, so
 * the first entry matching the pair is not necessarily the one still free.
 */
static struct cam_isp_hw_mgr_res *cam_ife_hw_mgr_find_free_csid_rdi_res(
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg,
	uint32_t vc, uint32_t dt)
{
	struct cam_isp_hw_mgr_res *hw_mgr_res;

	list_for_each_entry(hw_mgr_res, &grp_cfg->res_ife_csid_list, list) {
		if (!hw_mgr_res->hw_res[0])
			continue;
		if (!cam_ife_hw_mgr_is_csid_rdi_path(hw_mgr_res->hw_res[0]->res_id))
			continue;
		if (hw_mgr_res->hw_res[0]->linked)
			continue;
		if (hw_mgr_res->per_port.vc == vc && hw_mgr_res->per_port.dt == dt)
			return hw_mgr_res;
	}

	return NULL;
}

/*
 * Give @ife_ctx its own wrapper for the group CID that @cid_id names.
 *
 * Not bookkeeping: cam_ife_hw_mgr_init_hw() reaches the CSI2 RX only by
 * walking res_list_ife_cid, so a context that links only PATH nodes leaves
 * the RX unprogrammed and its IRQ disabled - an SOF freeze on all the group's
 * links at once, with no acquire-time failure.
 *
 * No claim bit, unlike paths: enable_csi2()/disable_csi2() refcount through
 * csi2_cfg_cnt and cid_data->init_cnt, so linking one node into several
 * siblings is safe as long as there is one wrapper per claimed path.
 *
 * Caller must hold grp_cfg->lock.
 */
static int cam_ife_hw_mgr_link_csid_cid_res(
	struct cam_ife_hw_mgr_ctx               *ife_ctx,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg,
	uint32_t                                 cid_id)
{
	struct cam_isp_hw_mgr_res *hw_mgr_res;
	struct cam_isp_hw_mgr_res *cid_res = NULL;
	int                        rc;

	list_for_each_entry(hw_mgr_res, &grp_cfg->res_ife_cid_list, list) {
		if (!hw_mgr_res->hw_res[0] ||
			hw_mgr_res->hw_res[0]->res_id != cid_id)
			continue;

		rc = cam_ife_hw_mgr_get_res(&ife_ctx->free_res_list, &cid_res);
		if (rc) {
			CAM_ERR(CAM_ISP, "ctx:%u no free res for CSID CID:%u",
				ife_ctx->ctx_index, cid_id);
			return rc;
		}

		/* Aliases the group's node, like the path wrappers do. */
		*cid_res = *hw_mgr_res;
		INIT_LIST_HEAD(&cid_res->list);
		cam_ife_hw_mgr_put_res(&ife_ctx->res_list_ife_cid, &cid_res);

		CAM_DBG(CAM_ISP, "ctx:%u grp:%u linked CSID:%u CID:%u",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			hw_mgr_res->hw_res[0]->hw_intf->hw_idx, cid_id);

		return 0;
	}

	CAM_ERR(CAM_ISP, "ctx:%u grp:%u CID:%u not in the group pool",
		ife_ctx->ctx_index, ife_ctx->per_port_grp_index, cid_id);

	return -ENODEV;
}

/*
 * Replace the placeholder data left by whichever context reserved the pool.
 * See cam_ife_csid_update_res_data().
 */
static int cam_ife_hw_mgr_update_csid_res_data(
	struct cam_ife_hw_mgr_ctx            *ife_ctx,
	struct cam_isp_in_port_generic_info  *in_port,
	struct cam_isp_out_port_generic_info *out_port,
	struct cam_isp_hw_mgr_res            *hw_mgr_res)
{
	struct cam_csid_hw_reserve_resource_args  csid_acquire = {0};
	struct cam_csid_resource_update           res_update;
	struct cam_isp_resource_node             *res = hw_mgr_res->hw_res[0];
	struct cam_hw_intf                       *hw_intf = res->hw_intf;

	csid_acquire.res_type     = CAM_ISP_RESOURCE_PIX_PATH;
	csid_acquire.res_id       = res->res_id;
	csid_acquire.in_port      = in_port;
	csid_acquire.out_port     = out_port;
	csid_acquire.sync_mode    = CAM_ISP_HW_SYNC_NONE;
	csid_acquire.node_res     = res;
	csid_acquire.event_cb     = cam_ife_hw_mgr_event_handler;
	csid_acquire.priv         = ife_ctx;
	csid_acquire.crop_enable  = true;
	csid_acquire.drop_enable  = false;

	/*
	 * per_port_acquire stays set, unlike reference camera/. On this CSID
	 * generation the path's vc/dt must keep agreeing with the CID the
	 * group bound it to, and per_port_acquire is what selects the pool
	 * entry's pair over in_port->vc[0] in cam_ife_csid_fill_path_data().
	 */
	csid_acquire.per_port_acquire   = true;
	csid_acquire.per_port_grp_index = ife_ctx->per_port_grp_index;
	csid_acquire.vc                 = hw_mgr_res->per_port.vc;
	csid_acquire.dt                 = hw_mgr_res->per_port.dt;
	csid_acquire.decode_format      = hw_mgr_res->per_port.decode_format;

	res_update.res          = res;
	res_update.csid_acquire = &csid_acquire;

	if (!hw_intf->hw_ops.process_cmd) {
		CAM_ERR(CAM_ISP, "ctx:%u CSID:%u has no process_cmd",
			ife_ctx->ctx_index, hw_intf->hw_idx);
		return -ENODEV;
	}

	return hw_intf->hw_ops.process_cmd(hw_intf->hw_priv,
		CAM_ISP_HW_CMD_UPDATE_CSID_RES_DATA, &res_update,
		sizeof(res_update));
}

/*
 * Claim one group-owned CSID RDI path per RDI out_port of @ife_ctx.
 *
 * The out_port -> vc/dt pairing is positional, as on the non-per-port path,
 * and is the only convention available: nothing in the UAPI ties an out_port
 * to a particular vc/dt. Reference camera/ instead claims the first pool entry
 * matching *any* of the context's pairs, which silently swaps two streams'
 * buffers when a context presents more than one.
 */
static int cam_ife_hw_mgr_link_csid_rdi_resources(
	struct cam_ife_hw_mgr_ctx           *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port,
	uint32_t                            *acq_res_id,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg)
{
	struct cam_isp_hw_mgr_res            *hw_mgr_res;
	struct cam_isp_hw_mgr_res            *csid_res = NULL;
	struct cam_isp_out_port_generic_info *out_port;
	enum cam_ife_pix_path_res_id          path_res_id;
	enum cam_ife_pix_path_res_id          org_path_res_id;
	uint32_t                              i, vc_dt_idx = 0;
	int                                   rc = 0;

	for (i = 0; i < in_port->num_out_res; i++) {
		out_port = &in_port->data[i];

		org_path_res_id = cam_ife_hw_mgr_get_ife_csid_rdi_res_type(
			out_port->res_type);
		if (org_path_res_id == CAM_IFE_PIX_PATH_RES_MAX)
			continue;

		if (vc_dt_idx >= in_port->num_valid_vc_dt) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u out_port:0x%x is RDI #%u but only %u vc/dt pair(s) presented",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				out_port->res_type, vc_dt_idx,
				in_port->num_valid_vc_dt);
			return -EINVAL;
		}

		hw_mgr_res = cam_ife_hw_mgr_find_free_csid_rdi_res(grp_cfg,
			in_port->vc[vc_dt_idx], in_port->dt[vc_dt_idx]);
		if (!hw_mgr_res) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u no free CSID RDI path for vc:%u dt:%u out_port:0x%x",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				in_port->vc[vc_dt_idx], in_port->dt[vc_dt_idx],
				out_port->res_type);
			return -ENODEV;
		}

		path_res_id = hw_mgr_res->hw_res[0]->res_id;

		rc = cam_ife_hw_mgr_update_csid_res_data(ife_ctx, in_port,
			out_port, hw_mgr_res);
		if (rc) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u re-dress of CSID path:%d failed rc:%d",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				path_res_id, rc);
			return rc;
		}

		/*
		 * Claim only once the re-dress succeeded, so a failure above
		 * leaves the entry available to the next attempt.
		 */
		hw_mgr_res->hw_res[0]->linked = true;
		hw_mgr_res->is_secure = out_port->secure_mode;

		rc = cam_ife_hw_mgr_get_res(&ife_ctx->free_res_list, &csid_res);
		if (rc) {
			CAM_ERR(CAM_ISP, "ctx:%u no free res for CSID path:%d",
				ife_ctx->ctx_index, path_res_id);
			hw_mgr_res->hw_res[0]->linked = false;
			return rc;
		}

		/*
		 * hw_res[] aliases the group's pool, which is why the release
		 * path must unlink rather than free these wrappers.
		 */
		*csid_res = *hw_mgr_res;
		INIT_LIST_HEAD(&csid_res->list);
		cam_ife_hw_mgr_put_res(&ife_ctx->res_list_ife_csid, &csid_res);

		/* The CID is what brings up the CSI2 RX for this context */
		rc = cam_ife_hw_mgr_link_csid_cid_res(ife_ctx, grp_cfg,
			hw_mgr_res->per_port.cid);
		if (rc)
			return rc;

		/*
		 * As on the non-per-port path: indexed by the virtual RDI user
		 * space asked for, holding the physical RDI it got.
		 */
		*acq_res_id |= ((uint32_t)path_res_id) <<
			ACQUIRED_IFE_RES_SHIFT(org_path_res_id);

		cam_ife_hw_mgr_update_res_virtual_mapping_table(ife_ctx,
			path_res_id, out_port->res_type);

		CAM_DBG(CAM_ISP,
			"ctx:%u grp:%u linked CSID:%u path:%d vc:%u dt:%u to out_port:0x%x",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			hw_mgr_res->hw_res[0]->hw_intf->hw_idx, path_res_id,
			hw_mgr_res->per_port.vc, hw_mgr_res->per_port.dt,
			out_port->res_type);

		vc_dt_idx++;
	}

	if (!vc_dt_idx) {
		CAM_ERR(CAM_ISP, "ctx:%u grp:%u no RDI out_port to link",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index);
		return -EINVAL;
	}

	return 0;
}

/* CSID RDI path -> the VFE_IN mux the group reserved to drive it */
static uint32_t cam_ife_hw_mgr_get_per_port_vfe_in_res_id(uint32_t path_res_id)
{
	switch (path_res_id) {
	case CAM_IFE_PIX_PATH_RES_RDI_0:
		return CAM_ISP_HW_VFE_IN_RDI0;
	case CAM_IFE_PIX_PATH_RES_RDI_1:
		return CAM_ISP_HW_VFE_IN_RDI1;
	case CAM_IFE_PIX_PATH_RES_RDI_2:
		return CAM_ISP_HW_VFE_IN_RDI2;
	case CAM_IFE_PIX_PATH_RES_RDI_3:
		return CAM_ISP_HW_VFE_IN_RDI3;
	default:
		return CAM_ISP_HW_VFE_IN_MAX;
	}
}

/*
 * VFE_IN RDI mux -> the VFE_OUT/WM it writes through. -EINVAL for anything
 * else, there being no IFE_OUT "max" in the UAPI to return.
 */
static int cam_ife_hw_mgr_get_per_port_vfe_out_res_id(uint32_t vfe_in_res_id)
{
	switch (vfe_in_res_id) {
	case CAM_ISP_HW_VFE_IN_RDI0:
		return CAM_ISP_IFE_OUT_RES_RDI_0;
	case CAM_ISP_HW_VFE_IN_RDI1:
		return CAM_ISP_IFE_OUT_RES_RDI_1;
	case CAM_ISP_HW_VFE_IN_RDI2:
		return CAM_ISP_IFE_OUT_RES_RDI_2;
	case CAM_ISP_HW_VFE_IN_RDI3:
		return CAM_ISP_IFE_OUT_RES_RDI_3;
	default:
		return -EINVAL;
	}
}

/*
 * @cmd_type picks the layer: CAM_ISP_HW_CMD_UPDATE_VFE_SRC_RES_DATA for a
 * VFE_IN mux, CAM_ISP_HW_CMD_UPDATE_VFE_OUT_RES_DATA for a VFE_OUT. Both
 * replay the ordinary acquire body over an already-reserved node, which is
 * sound only because neither writes a register.
 */
static int cam_ife_hw_mgr_update_vfe_res_data(
	struct cam_ife_hw_mgr_ctx   *ife_ctx,
	struct cam_isp_hw_mgr_res   *hw_mgr_res,
	struct cam_vfe_acquire_args *vfe_acquire,
	uint32_t                     cmd_type)
{
	struct cam_vfe_resource_update  res_update;
	struct cam_hw_intf             *hw_intf = hw_mgr_res->hw_res[0]->hw_intf;

	if (!hw_intf->hw_ops.process_cmd) {
		CAM_ERR(CAM_ISP, "ctx:%u VFE:%u has no process_cmd",
			ife_ctx->ctx_index, hw_intf->hw_idx);
		return -ENODEV;
	}

	res_update.priv        = ife_ctx;
	res_update.res         = hw_mgr_res;
	res_update.vfe_acquire = vfe_acquire;

	return hw_intf->hw_ops.process_cmd(hw_intf->hw_priv, cmd_type,
		&res_update, sizeof(res_update));
}

/*
 * Claim one group-owned VFE_IN mux per CSID path this context has just linked.
 * Keyed on res_id, not on a vc/dt search as the CSID link is: the group
 * reserved exactly one VFE_IN per path, so the path already decides the mux.
 *
 * Walks the context's own res_list_ife_csid, so it must run after
 * cam_ife_hw_mgr_link_csid_rdi_resources(). Caller must hold grp_cfg->lock.
 */
static int cam_ife_hw_mgr_link_ife_src_resources(
	struct cam_ife_hw_mgr_ctx               *ife_ctx,
	struct cam_isp_in_port_generic_info     *in_port,
	uint32_t                                *acquired_hw_id,
	uint32_t                                *acquired_hw_path,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg)
{
	struct cam_isp_hw_mgr_res   *csid_res;
	struct cam_isp_hw_mgr_res   *hw_mgr_res;
	struct cam_isp_hw_mgr_res   *ife_src_res = NULL;
	struct cam_vfe_acquire_args  vfe_acquire = {0};
	struct cam_hw_intf          *hw_intf;
	uint32_t                     vfe_in_res_id;
	bool                         found;
	int                          rc;

	list_for_each_entry(csid_res, &ife_ctx->res_list_ife_csid, list) {
		vfe_in_res_id = cam_ife_hw_mgr_get_per_port_vfe_in_res_id(
			csid_res->res_id);
		if (vfe_in_res_id == CAM_ISP_HW_VFE_IN_MAX) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u CSID path:%u is not an RDI path",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				csid_res->res_id);
			return -EINVAL;
		}

		found = false;
		list_for_each_entry(hw_mgr_res, &grp_cfg->res_ife_src_list, list) {
			if (!hw_mgr_res->hw_res[0])
				continue;
			if (hw_mgr_res->hw_res[0]->res_id != vfe_in_res_id)
				continue;
			if (hw_mgr_res->hw_res[0]->linked)
				continue;
			found = true;
			break;
		}

		if (!found) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u no free VFE_IN:%u for CSID path:%u",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				vfe_in_res_id, csid_res->res_id);
			return -ENODEV;
		}

		hw_intf = hw_mgr_res->hw_res[0]->hw_intf;

		/* the same fields cam_ife_hw_mgr_acquire_res_ife_src() fills */
		vfe_acquire.rsrc_type            = CAM_ISP_RESOURCE_VFE_IN;
		vfe_acquire.tasklet              = ife_ctx->common.tasklet_info;
		vfe_acquire.priv                 = ife_ctx;
		vfe_acquire.event_cb             = cam_ife_hw_mgr_event_handler;
		vfe_acquire.vfe_in.cdm_ops       = ife_ctx->cdm_ops;
		vfe_acquire.vfe_in.in_port       = in_port;
		vfe_acquire.vfe_in.is_fe_enabled = ife_ctx->is_fe_enabled;
		vfe_acquire.vfe_in.is_offline    = ife_ctx->is_offline;
		vfe_acquire.vfe_in.res_id        = vfe_in_res_id;
		vfe_acquire.vfe_in.sync_mode     = CAM_ISP_HW_SYNC_NONE;
		vfe_acquire.vfe_in.is_dual       = csid_res->is_dual_isp;

		rc = cam_ife_hw_mgr_update_vfe_res_data(ife_ctx, hw_mgr_res,
			&vfe_acquire, CAM_ISP_HW_CMD_UPDATE_VFE_SRC_RES_DATA);
		if (rc) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u re-dress of VFE:%u in:%u failed rc:%d",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				hw_intf->hw_idx, vfe_in_res_id, rc);
			return rc;
		}

		/* claimed only once the re-dress succeeded - see the CSID link */
		hw_mgr_res->hw_res[0]->linked = true;

		rc = cam_ife_hw_mgr_get_res(&ife_ctx->free_res_list, &ife_src_res);
		if (rc) {
			CAM_ERR(CAM_ISP, "ctx:%u no free res for VFE_IN:%u",
				ife_ctx->ctx_index, vfe_in_res_id);
			hw_mgr_res->hw_res[0]->linked = false;
			return rc;
		}

		/* aliases the group's node, as the CSID wrappers do */
		*ife_src_res = *hw_mgr_res;
		INIT_LIST_HEAD(&ife_src_res->list);
		cam_ife_hw_mgr_put_res(&ife_ctx->res_list_ife_src, &ife_src_res);

		*acquired_hw_id |= cam_convert_hw_idx_to_ife_hw_num(
			hw_intf->hw_idx);
		acquired_hw_path[CAM_ISP_HW_SPLIT_LEFT] |=
			cam_convert_res_id_to_hw_path(vfe_in_res_id);

		csid_res->num_children++;

		CAM_DBG(CAM_ISP,
			"ctx:%u grp:%u linked VFE:%u in:%u to CSID path:%u",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			hw_intf->hw_idx, vfe_in_res_id, csid_res->res_id);
	}

	return 0;
}

/*
 * An index lookup rather than a list walk: res_list_ife_out is addressed by
 * res_id & 0xFF on both sides. Caller must hold grp_cfg->lock.
 */
static int cam_ife_hw_mgr_link_res_ife_out_rdi(
	struct cam_ife_hw_mgr_ctx               *ife_ctx,
	struct cam_isp_hw_mgr_res               *ife_src_res,
	struct cam_isp_in_port_generic_info     *in_port,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg)
{
	struct cam_isp_out_port_generic_info     *out_port = NULL;
	struct cam_isp_out_port_generic_info      link_out_port;
	struct cam_isp_hw_mgr_res                *grp_out_res;
	struct cam_isp_hw_mgr_res                *ife_out_res;
	struct cam_vfe_acquire_args               vfe_acquire = {0};
	uint32_t                                  i;
	int                                       vfe_out_res_id;
	int                                       resolved_res_type = -EINVAL;
	int                                       rc;

	vfe_out_res_id = cam_ife_hw_mgr_get_per_port_vfe_out_res_id(
		ife_src_res->hw_res[0]->res_id);
	if (vfe_out_res_id < 0) {
		CAM_ERR(CAM_ISP, "ctx:%u grp:%u VFE_IN:%u is not an RDI mux",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			ife_src_res->hw_res[0]->res_id);
		return -EINVAL;
	}

	/*
	 * The virtual mapping table, filled by the CSID link, decides which of
	 * this context's out ports belongs on this VFE_OUT. It is keyed on
	 * whatever the client presented, virtual or physical.
	 */
	for (i = 0; i < in_port->num_out_res; i++) {
		out_port = &in_port->data[i];

		if (!cam_ife_hw_mgr_is_rdi_res(out_port->res_type))
			continue;

		resolved_res_type = cam_ife_hw_mgr_get_virtual_mapping_out_port(
			ife_ctx, out_port->res_type, true);
		if (resolved_res_type < 0) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u cannot resolve out_port:0x%x rc:%d",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				out_port->res_type, resolved_res_type);
			return resolved_res_type;
		}

		if (resolved_res_type == vfe_out_res_id)
			break;
	}

	if (i == in_port->num_out_res) {
		CAM_ERR(CAM_ISP,
			"ctx:%u grp:%u no out_port maps to out:0x%x num_out_res:%u",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			vfe_out_res_id, in_port->num_out_res);
		return -EINVAL;
	}

	grp_out_res = &grp_cfg->res_list_ife_out[vfe_out_res_id & 0xFF];
	if (!grp_out_res->hw_res[0]) {
		CAM_ERR(CAM_ISP, "ctx:%u grp:%u out:0x%x not in the group pool",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			vfe_out_res_id);
		return -ENODEV;
	}

	if (grp_out_res->hw_res[0]->linked) {
		CAM_ERR(CAM_ISP, "ctx:%u grp:%u out:0x%x already claimed",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			vfe_out_res_id);
		return -EBUSY;
	}

	/*
	 * Re-dress against the physical out res_type, which is what names the
	 * WM in the bus layer. On a copy: the virtual res_type the client
	 * presented has to survive in its in_port, because the buffer-update
	 * path translates it through ife_ctx->virtual_rdi_mapping_cb.
	 */
	link_out_port = *out_port;
	link_out_port.res_type = vfe_out_res_id;

	/* the same fields cam_ife_hw_mgr_acquire_res_ife_out_rdi() fills */
	vfe_acquire.rsrc_type                 = CAM_ISP_RESOURCE_VFE_OUT;
	vfe_acquire.tasklet                   = ife_ctx->common.tasklet_info;
	vfe_acquire.priv                      = ife_ctx;
	vfe_acquire.event_cb                  = cam_ife_hw_mgr_event_handler;
	vfe_acquire.vfe_out.cdm_ops           = ife_ctx->cdm_ops;
	vfe_acquire.vfe_out.out_port_info     = &link_out_port;
	vfe_acquire.vfe_out.split_id          = CAM_ISP_HW_SPLIT_LEFT;
	vfe_acquire.vfe_out.unique_id         = ife_ctx->ctx_index;
	vfe_acquire.vfe_out.is_dual           = 0;
	vfe_acquire.vfe_out.disable_ubwc_comp =
		g_ife_hw_mgr.debug_cfg.disable_ubwc_comp;

	rc = cam_ife_hw_mgr_update_vfe_res_data(ife_ctx, grp_out_res,
		&vfe_acquire, CAM_ISP_HW_CMD_UPDATE_VFE_OUT_RES_DATA);
	if (rc) {
		CAM_ERR(CAM_ISP,
			"ctx:%u grp:%u re-dress of out:0x%x failed rc:%d",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			vfe_out_res_id, rc);
		return rc;
	}

	grp_out_res->hw_res[0]->linked = true;

	/* Inline storage, not off free_res_list: no wrapper to take here */
	ife_out_res = &ife_ctx->res_list_ife_out[vfe_out_res_id & 0xFF];
	ife_out_res->hw_res[0]  = grp_out_res->hw_res[0];
	ife_out_res->is_dual_isp = 0;
	ife_out_res->res_id     = vfe_out_res_id;
	ife_out_res->res_type   = CAM_ISP_RESOURCE_VFE_OUT;

	ife_src_res->num_children++;

	CAM_DBG(CAM_ISP,
		"ctx:%u grp:%u linked VFE:%u out:0x%x to out_port:0x%x",
		ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
		grp_out_res->hw_res[0]->hw_intf->hw_idx, vfe_out_res_id,
		out_port->res_type);

	return 0;
}

/*
 * Walks the context's own res_list_ife_src, so it must run after
 * cam_ife_hw_mgr_link_ife_src_resources(). Caller must hold grp_cfg->lock.
 */
static int cam_ife_hw_mgr_link_ife_out_resources(
	struct cam_ife_hw_mgr_ctx               *ife_ctx,
	struct cam_isp_in_port_generic_info     *in_port,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg)
{
	struct cam_isp_hw_mgr_res *ife_src_res;
	int                        rc;

	list_for_each_entry(ife_src_res, &ife_ctx->res_list_ife_src, list) {
		if (ife_src_res->num_children)
			continue;

		switch (ife_src_res->res_id) {
		case CAM_ISP_HW_VFE_IN_RDI0:
		case CAM_ISP_HW_VFE_IN_RDI1:
		case CAM_ISP_HW_VFE_IN_RDI2:
		case CAM_ISP_HW_VFE_IN_RDI3:
			rc = cam_ife_hw_mgr_link_res_ife_out_rdi(ife_ctx,
				ife_src_res, in_port, grp_cfg);
			break;
		default:
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u VFE_IN:%u is not an RDI mux; per port is RDI-only",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				ife_src_res->res_id);
			rc = -EINVAL;
			break;
		}

		if (rc)
			return rc;
	}

	return 0;
}

/*
 * Release this context's claims without touching the nodes - a sibling may be
 * streaming on them. Also the unwind for a half-done link, so it is idempotent
 * and tolerant of a context that never linked.
 *
 * Needs no grp_cfg, reaching the nodes through this context's aliasing
 * wrappers, but the caller must still hold grp_cfg->lock while the group is
 * registered: clearing @linked races with the pool search in
 * cam_ife_hw_mgr_find_free_csid_rdi_res() on a sibling's acquire.
 */
void cam_ife_hw_mgr_unlink_hw_res(struct cam_ife_hw_mgr_ctx *ife_ctx)
{
	struct cam_isp_hw_mgr_res *hw_mgr_res, *hw_mgr_res_temp;
	uint32_t                   i;

	list_for_each_entry_safe(hw_mgr_res, hw_mgr_res_temp,
		&ife_ctx->res_list_ife_csid, list) {
		if (hw_mgr_res->hw_res[0]) {
			CAM_DBG(CAM_ISP, "ctx:%u grp:%u unlink CSID path:%d",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				hw_mgr_res->hw_res[0]->res_id);
			hw_mgr_res->hw_res[0]->linked = false;
			/*
			 * Reference camera/ leaves this clear and so refuses
			 * the next claim with -EBUSY. The group outlives any
			 * one context, so a sibling acquiring after this one
			 * released must be able to claim what it gave back.
			 */
			hw_mgr_res->hw_res[0]->is_per_port_acquire = true;
		}
		/*
		 * By hand, not through cam_ife_hw_mgr_free_hw_res(): that
		 * would hw_ops.release() a node the group still owns.
		 */
		list_del_init(&hw_mgr_res->list);
		memset(hw_mgr_res, 0, sizeof(*hw_mgr_res));
		INIT_LIST_HEAD(&hw_mgr_res->list);
		cam_ife_hw_mgr_put_res(&ife_ctx->free_res_list, &hw_mgr_res);
	}

	/* The VFE_IN muxes those paths feed, same treatment */
	list_for_each_entry_safe(hw_mgr_res, hw_mgr_res_temp,
		&ife_ctx->res_list_ife_src, list) {
		if (hw_mgr_res->hw_res[0]) {
			CAM_DBG(CAM_ISP, "ctx:%u grp:%u unlink VFE_IN:%d",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				hw_mgr_res->hw_res[0]->res_id);
			hw_mgr_res->hw_res[0]->linked = false;
			hw_mgr_res->hw_res[0]->is_per_port_acquire = true;
		}
		list_del_init(&hw_mgr_res->list);
		memset(hw_mgr_res, 0, sizeof(*hw_mgr_res));
		INIT_LIST_HEAD(&hw_mgr_res->list);
		cam_ife_hw_mgr_put_res(&ife_ctx->free_res_list, &hw_mgr_res);
	}

	/*
	 * And the VFE_OUTs, inline entries rather than wrappers, so only
	 * blanked - but cam_ife_hw_mgr_release_hw_for_ctx() walks the whole
	 * array and would otherwise release a node the group still owns.
	 */
	for (i = 0; i < max_ife_out_res; i++) {
		hw_mgr_res = &ife_ctx->res_list_ife_out[i];
		if (!hw_mgr_res->hw_res[0])
			continue;

		CAM_DBG(CAM_ISP, "ctx:%u grp:%u unlink VFE_OUT:0x%x",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
			hw_mgr_res->res_id);
		hw_mgr_res->hw_res[0]->linked = false;
		hw_mgr_res->hw_res[0]->is_per_port_acquire = true;
		memset(hw_mgr_res, 0, sizeof(*hw_mgr_res));
		INIT_LIST_HEAD(&hw_mgr_res->list);
	}

	/*
	 * Same for the CIDs. No claim bit to clear - they are shareable
	 * between siblings - but the wrappers must still go back, or
	 * cam_ife_hw_mgr_release_hw_for_ctx() would release a CID a sibling
	 * is still receiving on.
	 */
	list_for_each_entry_safe(hw_mgr_res, hw_mgr_res_temp,
		&ife_ctx->res_list_ife_cid, list) {
		if (hw_mgr_res->hw_res[0])
			CAM_DBG(CAM_ISP, "ctx:%u grp:%u unlink CSID CID:%d",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				hw_mgr_res->hw_res[0]->res_id);
		list_del_init(&hw_mgr_res->list);
		memset(hw_mgr_res, 0, sizeof(*hw_mgr_res));
		INIT_LIST_HEAD(&hw_mgr_res->list);
		cam_ife_hw_mgr_put_res(&ife_ctx->free_res_list, &hw_mgr_res);
	}
}

/*
 * Resource lifetime is group-scoped, so this runs once, when the group's last
 * context releases - never on an individual context release. Safe on a group
 * that never acquired: the lists are then empty.
 */
void cam_ife_hw_mgr_free_hw_ctx(struct cam_ife_hw_mgr_stream_grp_config *grp_cfg)
{
	struct cam_isp_hw_mgr_res *hw_mgr_res, *hw_mgr_res_temp;
	uint32_t                   i;

	/*
	 * VFE_OUT, then VFE_IN, then CSID: a WM must not outlive the mux
	 * feeding it. res_list_ife_out is NULL if registration failed early.
	 */
	for (i = 0; grp_cfg->res_list_ife_out && i < max_ife_out_res; i++)
		cam_ife_hw_mgr_free_hw_res(&grp_cfg->res_list_ife_out[i]);

	list_for_each_entry_safe(hw_mgr_res, hw_mgr_res_temp,
		&grp_cfg->res_ife_src_list, list) {
		cam_ife_hw_mgr_free_hw_res(hw_mgr_res);
		cam_ife_hw_mgr_put_res(&grp_cfg->free_res_list, &hw_mgr_res);
	}

	list_for_each_entry_safe(hw_mgr_res, hw_mgr_res_temp,
		&grp_cfg->res_ife_csid_list, list) {
		cam_ife_hw_mgr_free_hw_res(hw_mgr_res);
		cam_ife_hw_mgr_put_res(&grp_cfg->free_res_list, &hw_mgr_res);
	}

	list_for_each_entry_safe(hw_mgr_res, hw_mgr_res_temp,
		&grp_cfg->res_ife_cid_list, list) {
		cam_ife_hw_mgr_free_hw_res(hw_mgr_res);
		cam_ife_hw_mgr_put_res(&grp_cfg->free_res_list, &hw_mgr_res);
	}
}

/*
 * Both paths end in a link, as in reference camera/: the context that reserves
 * the pool goes on to claim its own entries out of it, so no resource is left
 * carrying the placeholder in_port it was reserved with.
 */
int cam_ife_hw_mgr_acquire_res_stream_grp(
	struct cam_ife_hw_mgr_ctx           *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port,
	uint32_t                            *acq_res_id,
	uint32_t                            *acquired_hw_id,
	uint32_t                            *acquired_hw_path)
{
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg;
	bool reserve_pool;
	int  rc;

	mutex_lock(&g_ife_sns_grp_cfg_lock);
	grp_cfg = (ife_ctx->per_port_grp_index < CAM_IFE_SENSOR_GROUP_MAX) ?
		g_ife_sns_grp_cfg.grp_cfg[ife_ctx->per_port_grp_index] : NULL;
	mutex_unlock(&g_ife_sns_grp_cfg_lock);

	if (!grp_cfg) {
		CAM_ERR(CAM_ISP, "ctx:%u invalid per-port grp index:%u",
			ife_ctx->ctx_index, ife_ctx->per_port_grp_index);
		return -EINVAL;
	}

	mutex_lock(&grp_cfg->lock);

	/*
	 * The pool being empty, not acquire_cnt, decides who reserves:
	 * cam_ife_mgr_check_per_port_enable() has already taken the
	 * registry-slot reference, so acquire_cnt reads 1 even for the first
	 * acquirer, and testing it here would need a silent off-by-one.
	 */
	reserve_pool = list_empty(&grp_cfg->res_ife_csid_list);

	CAM_DBG(CAM_ISP, "ctx:%u grp:%u %s the group pool (acquire_cnt:%u)",
		ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
		reserve_pool ? "reserving" : "linking to",
		grp_cfg->acquire_cnt);

	if (reserve_pool) {
		rc = cam_ife_hw_mgr_acquire_csid_res_stream_grp(ife_ctx, in_port,
			grp_cfg);
		if (rc)
			goto reserve_fail;

		/*
		 * in_port serves only as a geometry template - every claim
		 * below re-dresses what it takes. acquired_hw_id /
		 * acquired_hw_path are deliberately not passed: they describe
		 * one context's acquire, and the link fills them.
		 */
		rc = cam_ife_hw_mgr_acquire_res_ife_src(ife_ctx, in_port, false,
			NULL, NULL, grp_cfg);
		if (rc) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u acquire group VFE_IN pool failed rc:%d",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				rc);
			goto reserve_fail;
		}

		rc = cam_ife_hw_mgr_acquire_res_ife_out(ife_ctx, in_port,
			grp_cfg);
		if (rc) {
			CAM_ERR(CAM_ISP,
				"ctx:%u grp:%u acquire group VFE_OUT pool failed rc:%d",
				ife_ctx->ctx_index, ife_ctx->per_port_grp_index,
				rc);
			goto reserve_fail;
		}
	}

	rc = cam_ife_hw_mgr_link_csid_rdi_resources(ife_ctx, in_port,
		acq_res_id, grp_cfg);
	if (rc)
		goto unlink;

	rc = cam_ife_hw_mgr_link_ife_src_resources(ife_ctx, in_port,
		acquired_hw_id, acquired_hw_path, grp_cfg);
	if (rc)
		goto unlink;

	rc = cam_ife_hw_mgr_link_ife_out_resources(ife_ctx, in_port, grp_cfg);
	if (rc)
		goto unlink;

	mutex_unlock(&grp_cfg->lock);
	return 0;

reserve_fail:
	/*
	 * Unwind the half-built pool. reserve_pool is decided by the CSID list
	 * being empty, so a partial pool left behind is indistinguishable from
	 * a complete one: the next sibling would skip reservation and link
	 * against it. Dropping it lets that sibling reserve from scratch.
	 */
	cam_ife_hw_mgr_free_hw_ctx(grp_cfg);
	mutex_unlock(&grp_cfg->lock);
	return rc;

unlink:
	/*
	 * Give back whatever this context claimed. The pool itself stays, to
	 * be freed by cam_ife_hw_mgr_free_hw_ctx() on the group's last release.
	 */
	cam_ife_hw_mgr_unlink_hw_res(ife_ctx);
	mutex_unlock(&grp_cfg->lock);
	return rc;
}
