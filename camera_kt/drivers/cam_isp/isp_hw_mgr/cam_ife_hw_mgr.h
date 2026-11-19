/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2017-2020, The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#ifndef _CAM_IFE_HW_MGR_H_
#define _CAM_IFE_HW_MGR_H_

#include <linux/completion.h>
#include <linux/time.h>
#include "cam_isp_hw_mgr.h"
#include "cam_vfe_hw_intf.h"
#include "cam_ife_csid_hw_intf.h"
#include "cam_top_tpg_hw_intf.h"
#include "cam_tasklet_util.h"
#include "cam_cdm_intf_api.h"

/* IFE resource constants */
#define CAM_IFE_HW_IN_RES_MAX            (CAM_ISP_IFE_IN_RES_MAX & 0xFF)
#define CAM_IFE_HW_RES_POOL_MAX          64
#define CAM_IFE_HW_STREAM_GRP_RES_POOL_MAX    32

/* layout of the acquired-resource bitmap reported back to user space */
#define ACQUIRED_HW_PATH_SIZE       16
#define BITS_PER_RDI_CHANNEL        2
#define ACQUIRED_IFE_RES_SHIFT(path) (ACQUIRED_HW_PATH_SIZE + (path) * BITS_PER_RDI_CHANNEL)

/* IFE_HW_MGR custom config */
#define CAM_IFE_CUSTOM_CFG_FRAME_HEADER_TS   BIT(0)
#define CAM_IFE_CUSTOM_CFG_SW_SYNC_ON        BIT(1)

#define CAM_IFE_SENSOR_GROUP_MAX CAM_ISP_STREAM_GROUP_CFG_MAX

/**
 * struct cam_ife_hw_mgr_sensor_stream_config
 *
 * @num_valid_vc_dt_rdi:  number of valid entries in rdi_vc/rdi_dt, filled in
 *                       at CAM_UPDATE_SENSOR_STREAM_CONFIG registration time
 * @rdi_vc:              per-path_id vc values binned at registration
 * @rdi_dt:              per-path_id dt values binned at registration
 * @rdi_vc_dt_updated:   distribution cursor into rdi_vc/rdi_dt, consumed one
 *                       entry at a time as each RDI path is acquired; reset
 *                       to 0 when the owning group's acquire_cnt reaches 0
 */
struct cam_ife_hw_mgr_sensor_stream_config {
	uint32_t sensor_id;
	uint32_t context_id;
	uint32_t vc;
	uint32_t dt;
	uint32_t decode_format;
	uint32_t path_id;
	uint32_t num_valid_vc_dt_rdi;
	uint32_t rdi_vc[CAM_ISP_VC_DT_CFG];
	uint32_t rdi_dt[CAM_ISP_VC_DT_CFG];
	uint32_t rdi_vc_dt_updated;
};

/**
 * struct cam_ife_hw_mgr_stream_grp_config
 *
 * The sensor group owns the CSID/VFE resource pool for every per-port context
 * in it. The first context to acquire reserves the whole pool, sized by what
 * user space registered through CAM_UPDATE_SENSOR_STREAM_CONFIG rather than by
 * that context's own out_port list; every later sibling only looks up a
 * matching pool entry by vc/dt and links to it (see
 * cam_ife_hw_mgr_acquire_res_stream_grp()). Resource lifetime is therefore
 * group-scoped: a context release unlinks its claims, and the nodes are only
 * handed back to the HW layer when the group's last context goes away
 * (cam_ife_hw_mgr_free_hw_ctx()). This matches reference camera/.
 *
 * @feature_mask:      per-port feature bits as registered by user space.
 *                     Copied and logged but not yet consulted by any
 *                     decision here. Kept rather than dropped: it is part of
 *                     the registered UAPI payload, and reference camera/
 *                     gates optional per-port behaviour on these bits, so
 *                     the plumbing is in place when those are ported.
 *
 * @rdi_stream_cfg_cnt: number of RDI streams user space registered across
 *                     the whole group. This, not any one context's
 *                     in_port->num_out_res, is what sizes the group's CSID
 *                     pool - invariant 1 of group ownership.
 *
 * @lock:              per-group lock, guards the acquire-vs-link decision and
 *                     the pool lists below; distinct from the registry-wide
 *                     g_ife_sns_grp_cfg_lock, which only guards grp_cfg[]
 *                     slot allocation/lookup
 * @res_ife_cid_list:  group-owned pool of CSID CID resource nodes. No
 *                     equivalent exists in reference camera/, whose CSID
 *                     generation has no separate CID resource; on this
 *                     generation a PATH needs a CID on the same physical
 *                     CSID block, so the group has to own both. Unlike the
 *                     paths, a CID here may be linked into several siblings at
 *                     once: it is what drives the shared CSI2 RX, which every
 *                     sibling needs up and which refcounts itself.
 * @res_ife_csid_list: group-owned pool of CSID PATH resource nodes,
 *                     shared across every context in this sensor group. A
 *                     node on this list may or may not be linked to a
 *                     context yet; hw_res[0]->linked says which.
 * @res_ife_src_list:  group-owned pool of VFE_IN resource nodes
 * @res_list_ife_out:  group-owned pool of VFE_OUT resource nodes, kzalloc'd
 *                     (sized by the runtime max_ife_out_res count) when the
 *                     group's pool is first reserved
 * @free_res_list:     free list backing res_pool, used to hand out
 *                     cam_isp_hw_mgr_res wrappers for the pool lists above
 * @res_pool:          backing storage for free_res_list
 */
struct cam_ife_hw_mgr_stream_grp_config {
	uint32_t res_type;
	uint32_t lane_type;
	uint32_t lane_num;
	uint32_t lane_cfg;
	uint32_t feature_mask;
	uint32_t stream_cfg_cnt;
	uint32_t acquire_cnt;
	uint32_t hw_ctx_cnt;
	struct cam_ife_hw_mgr_sensor_stream_config stream_cfg[CAM_ISP_STREAM_CFG_MAX];
	uint32_t rdi_stream_cfg_cnt;
	struct mutex                lock;
	struct list_head            res_ife_cid_list;
	struct list_head            res_ife_csid_list;
	struct list_head            res_ife_src_list;
	struct cam_isp_hw_mgr_res  *res_list_ife_out;
	struct list_head            free_res_list;
	struct cam_isp_hw_mgr_res   res_pool[CAM_IFE_HW_STREAM_GRP_RES_POOL_MAX];
};

struct cam_ife_hw_mgr_sensor_grp_cfg {
	uint32_t num_grp_cfg;
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg[CAM_IFE_SENSOR_GROUP_MAX];
};

/**
 * struct cam_ife_virtual_rdi_mapping - per-ctx virtual RDI to physical
 *                                      RDI translation table
 *
 * @rdi_path_count: number of valid entries in virtual_rdi/acquired_rdi
 * @virtual_rdi:    virtual RDI out_port res_type as sent by user space
 * @acquired_rdi:   physical CAM_ISP_IFE_OUT_RES_RDI_N actually acquired
 */
struct cam_ife_virtual_rdi_mapping {
	uint32_t   rdi_path_count;
	uint32_t   virtual_rdi[CAM_IFE_CSID_RDI_MAX];
	uint32_t   acquired_rdi[CAM_IFE_CSID_RDI_MAX];
};

/**
 * struct cam_ife_hw_mgr_debug - contain the debug information
 *
 * @dentry:                    Debugfs entry
 * @csid_debug:                csid debug information
 * @enable_recovery:           enable recovery
 * @enable_csid_recovery:      enable csid recovery
 * @enable_diag_sensor_status: enable sensor diagnosis status
 * @enable_req_dump:           Enable request dump on HW errors
 * @per_req_reg_dump:          Enable per request reg dump
 * @disable_ubwc_comp:         Disable UBWC compression
 * @enable_cdr_sweep_debug:    Relay CSID CSI2 RX status to CSIPHY for CDR sweep
 *
 */
struct cam_ife_hw_mgr_debug {
	struct dentry  *dentry;
	uint64_t       csid_debug;
	uint32_t       enable_recovery;
	uint32_t       enable_csid_recovery;
	uint32_t       camif_debug;
	bool           enable_req_dump;
	bool           per_req_reg_dump;
	bool           disable_ubwc_comp;
	bool           enable_cdr_sweep_debug;
};

/**
 * struct cam_vfe_hw_mgr_ctx - IFE HW manager Context object
 *
 * @list:                   used by the ctx list.
 * @common:                 common acquired context data
 * @ctx_index:              acquired context id.
 * @master_hw_idx:          hw index for master core
 * @slave_hw_idx:           hw index for slave core
 * @hw_mgr:                 IFE hw mgr which owns this context
 * @ctx_in_use:             flag to tell whether context is active
 * @res_list_tpg:           TPG resource list
 * @res_list_ife_in:        Starting resource(TPG,PHY0, PHY1...) Can only be
 *                          one.
 * @res_list_csid:          CSID resource list
 * @res_list_ife_src:       IFE input resource list
 * @res_list_ife_in_rd      IFE input resource list for read path
 * @res_list_ife_out:       IFE output resoruces array
 * @free_res_list:          Free resources list for the branch node
 * @res_pool:               memory storage for the free resource list
 * @irq_status0_mask:       irq_status0_mask for the context
 * @irq_status1_mask:       irq_status1_mask for the context
 * @base                    device base index array contain the all IFE HW
 *                          instance associated with this context.
 * @num_base                number of valid base data in the base array
 * @cdm_handle              cdm hw acquire handle
 * @cdm_ops                 cdm util operation pointer for building
 *                          cdm commands
 * @cdm_cmd                 cdm base and length request pointer
 * @cdm_id                  cdm id of the acquired cdm
 * @sof_cnt                 sof count value per core, used for dual VFE
 * @epoch_cnt               epoch count value per core, used for dual VFE
 * @eof_cnt                 eof count value per core, used for dual VFE
 * @overflow_pending        flat to specify the overflow is pending for the
 *                          context
 * @cdm_done                flag to indicate cdm has finished writing shadow
 *                          registers
 * @last_cdm_done_req:      Last cdm done request
 * @is_rdi_only_context     flag to specify the context has only rdi resource
 * @config_done_complete    indicator for configuration complete
 * @reg_dump_buf_desc:      cmd buffer descriptors for reg dump
 * @num_reg_dump_buf:       Count of descriptors in reg_dump_buf_desc
 * @applied_req_id:         Last request id to be applied
 * @last_dump_flush_req_id  Last req id for which reg dump on flush was called
 * @last_dump_err_req_id    Last req id for which reg dump on error was called
 * @init_done               indicate whether init hw is done
 * @is_fe_enabled           Indicate whether fetch engine\read path is enabled
 * @is_dual                 indicate whether context is in dual VFE mode
 * @custom_enabled          update the flag if context is connected to custom HW
 * @custom_config           ife ctx config if custom is enabled [bit field]
 * @ts                      captured timestamp when the ctx is acquired
 * @is_tpg                  indicate whether context is using PHY TPG
 * @is_offline              Indicate whether context is for offline IFE
 * @dsp_enabled             Indicate whether dsp is enabled in this context
 * @hw_enabled              Array to indicate active HW
 * @internal_cdm            Indicate whether context uses internal CDM
 * @pf_mid_found            in page fault, mid found for this ctx.
 * dynamic_rdi_alloc:       is dynamic rdi allocation enabled
 * dynamic_rdi_mask:        dynamic allocated resources mask*
 * @per_port_hw_ctx_taken:  true once this context has incremented the group's
 *                          hw_ctx_cnt in cam_ife_mgr_acquire_hw_for_ctx().
 *                          Needed because the two group refcounts are taken
 *                          at DIFFERENT points: acquire_cnt in
 *                          cam_ife_mgr_check_per_port_enable() (early),
 *                          hw_ctx_cnt only after every resource is acquired
 *                          (late). An acquire failure between those two points
 *                          unwinds through cam_ife_hw_mgr_release_hw_for_ctx(),
 *                          which must drop acquire_cnt but must NOT drop a
 *                          hw_ctx_cnt it never took - doing so consumes a
 *                          SIBLING's reference, leaving the group counters
 *                          describing a context that never got that far.
 */
struct cam_ife_hw_mgr_ctx {
	struct list_head                list;
	struct cam_isp_hw_mgr_ctx       common;

	uint32_t                        ctx_index;
	uint32_t                        master_hw_idx;
	uint32_t                        slave_hw_idx;
	struct cam_ife_hw_mgr          *hw_mgr;
	uint32_t                        ctx_in_use;

	struct cam_isp_hw_mgr_res       res_list_ife_in;
	struct cam_isp_hw_mgr_res       res_list_tpg;
	struct list_head                res_list_ife_cid;
	struct list_head                res_list_ife_csid;
	struct list_head                res_list_ife_src;
	struct list_head                res_list_ife_in_rd;
	struct cam_isp_hw_mgr_res      *res_list_ife_out;
	struct list_head                free_res_list;
	struct cam_isp_hw_mgr_res       res_pool[CAM_IFE_HW_RES_POOL_MAX];

	uint32_t                        irq_status0_mask[CAM_IFE_HW_NUM_MAX];
	uint32_t                        irq_status1_mask[CAM_IFE_HW_NUM_MAX];
	struct cam_isp_ctx_base_info    base[CAM_IFE_HW_NUM_MAX];
	uint32_t                        num_base;
	uint32_t                        cdm_handle;
	struct cam_cdm_utils_ops       *cdm_ops;
	struct cam_cdm_bl_request      *cdm_cmd;
	enum cam_cdm_id                 cdm_id;
	uint32_t                        sof_cnt[CAM_IFE_HW_NUM_MAX];
	uint32_t                        epoch_cnt[CAM_IFE_HW_NUM_MAX];
	uint32_t                        eof_cnt[CAM_IFE_HW_NUM_MAX];
	atomic_t                        overflow_pending;
	atomic_t                        cdm_done;
	uint64_t                        last_cdm_done_req;
	uint32_t                        is_rdi_only_context;
	struct completion               config_done_complete;
	uint32_t                        hw_version;
	struct cam_cmd_buf_desc         reg_dump_buf_desc[
						CAM_REG_DUMP_MAX_BUF_ENTRIES];
	uint32_t                        num_reg_dump_buf;
	uint64_t                        applied_req_id;
	uint64_t                        last_dump_flush_req_id;
	uint64_t                        last_dump_err_req_id;
	bool                            init_done;
	bool                            is_fe_enabled;
	bool                            is_dual;
	bool                            custom_enabled;
	uint32_t                        custom_config;
	struct timespec64               ts;
	bool                            is_tpg;
	bool                            is_offline;
	bool                            dsp_enabled;
	bool                            internal_cdm;
	bool                            pf_mid_found;
	bool                            dynamic_rdi_alloc;
	uint32_t                        dynamic_rdi_mask;
	uint32_t                        per_port_grp_index;
	bool                            per_port_en;
	bool                            per_port_hw_ctx_taken;
	struct cam_ife_virtual_rdi_mapping  mapping_table;
	cam_hw_get_virtual_rdi_mapping_cb_func  virtual_rdi_mapping_cb;
};

/**
 * struct cam_ife_hw_mgr - IFE HW Manager
 *
 * @mgr_common:            common data for all HW managers
 * @csid_devices;          csid device instances array. This will be filled by
 *                         HW manager during the initialization.
 * @ife_devices:           IFE device instances array. This will be filled by
 *                         HW layer during initialization
 * @wm_cfg_mutex:          mutex for updating the wm configuration in CDM
 * @ctx_mutex:             mutex for the hw context pool
 * @free_ctx_list:         free hw context list
 * @used_ctx_list:         used hw context list
 * @ctx_pool:              context storage
 * @ife_csid_dev_caps      csid device capability stored per core
 * @ife_dev_caps           ife device capability per core
 * @work q                 work queue for IFE hw manager
 * @debug_cfg              debug configuration
 * @ctx_lock               context lock
 * @support_consumed_addr  indicate whether hw supports last consumed address
 * @hw_pid_support         hw pid support for this target
 * @max_vfe_out_res_type   max ife out res type value from hw
 */
struct cam_ife_hw_mgr {
	struct cam_isp_hw_mgr          mgr_common;
	struct cam_hw_intf            *tpg_devices[CAM_TOP_TPG_HW_NUM_MAX];
	struct cam_hw_intf            *csid_devices[CAM_IFE_CSID_HW_NUM_MAX];
	struct cam_isp_hw_intf_data   *ife_devices[CAM_IFE_HW_NUM_MAX];
	struct cam_soc_reg_map        *cdm_reg_map[CAM_IFE_HW_NUM_MAX];
	struct mutex                   wm_cfg_mutex[CAM_IFE_HW_NUM_MAX];

	struct mutex                   ctx_mutex;
	atomic_t                       active_ctx_cnt;
	struct list_head               free_ctx_list;
	struct list_head               used_ctx_list;
	struct cam_ife_hw_mgr_ctx      ctx_pool[CAM_IFE_CTX_MAX];

	struct cam_ife_csid_hw_caps    ife_csid_dev_caps[
						CAM_IFE_CSID_HW_NUM_MAX];
	struct cam_vfe_hw_get_hw_cap   ife_dev_caps[CAM_IFE_HW_NUM_MAX];
	struct cam_req_mgr_core_workq *workq;
	struct cam_ife_hw_mgr_debug    debug_cfg;
	spinlock_t                     ctx_lock;
	bool                           support_consumed_addr;
	bool                           hw_pid_support;
	uint32_t                       max_vfe_out_res_type;
};

/**
 * struct cam_ife_hw_event_recovery_data - Payload for the recovery procedure
 *
 * @error_type:               Error type that causes the recovery
 * @affected_core:            Array of the hardware cores that are affected
 * @affected_ctx:             Array of the hardware contexts that are affected
 * @no_of_context:            Actual number of the affected context
 *
 */
struct cam_ife_hw_event_recovery_data {
	uint32_t                   error_type;
	uint32_t                   affected_core[CAM_ISP_HW_NUM_MAX];
	struct cam_ife_hw_mgr_ctx *affected_ctx[CAM_IFE_CTX_MAX];
	uint32_t                   no_of_context;
};

/**
 * cam_ife_hw_mgr_init()
 *
 * @brief:              Initialize the IFE hardware manger. This is the
 *                      etnry functinon for the IFE HW manager.
 *
 * @hw_mgr_intf:        IFE hardware manager object returned
 * @iommu_hdl:          Iommu handle to be returned
 *
 */
/* CAM_ISP_IFEn_HW bit for a VFE core index, as reported to user space */
int cam_convert_hw_idx_to_ife_hw_num(int hw_idx);

/* CAM_ISP_xxx_PATH bit for a VFE_IN res id, as reported to user space */
int cam_convert_res_id_to_hw_path(int res_id);

int cam_ife_hw_mgr_is_rdi_res(uint32_t res_id);
bool cam_ife_hw_mgr_is_virtual_rdi_out_res(uint32_t res_id);
bool cam_ife_hw_mgr_is_csid_rdi_path(uint32_t res_id);

int cam_ife_hw_mgr_get_res(struct list_head *src_list, struct cam_isp_hw_mgr_res **res);

int cam_ife_hw_mgr_put_res(struct list_head *src_list, struct cam_isp_hw_mgr_res **res);

/*
 * Hand a resource node back to its HW layer and blank the wrapper. Only ever
 * correct on a node this wrapper owns: a per-port context's wrapper is a copy
 * whose hw_res[] aliases its sensor group's pool, so the context release path
 * must unlink such a wrapper instead of freeing it. The group's own pool is
 * freed through here once, by cam_ife_hw_mgr_free_hw_ctx().
 */
int cam_ife_hw_mgr_free_hw_res(struct cam_isp_hw_mgr_res *isp_hw_res);

enum cam_ife_pix_path_res_id cam_ife_hw_mgr_get_ife_csid_rdi_res_type(
	uint32_t out_port_type);

int cam_ife_hw_mgr_event_handler(void *priv, uint32_t evt_id, void *evt_info);

/*
 * Reserve the CSID RDI paths. Called with @grp_cfg non-NULL from
 * cam_ife_hw_mgr_acquire_csid_res_stream_grp() to populate a sensor group's
 * pool, and with NULL from the ordinary per-context acquire path.
 */
int cam_ife_hw_mgr_acquire_res_ife_csid_rdi(struct cam_ife_hw_mgr_ctx *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port, uint32_t *acq_res_id,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg);

/*
 * Reserve the VFE_IN muxes, one per CSID path on @csid_res_list_head. Called
 * with @grp_cfg non-NULL from cam_ife_hw_mgr_acquire_ife_src_stream_grp() to
 * populate a sensor group's pool - in which case @acquired_hw_id and
 * @acquired_hw_path are not written, since they describe a single context's
 * acquire and are filled when a context links to the group's nodes.
 */
int cam_ife_hw_mgr_acquire_res_ife_src(struct cam_ife_hw_mgr_ctx *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port,
	bool acquire_lcr, uint32_t *acquired_hw_id,
	uint32_t *acquired_hw_path,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg);

/*
 * Reserve the VFE_OUT ports for every VFE_IN on the source list. Called with
 * @grp_cfg non-NULL from cam_ife_hw_mgr_acquire_res_ife_out_stream_grp() to
 * populate a sensor group's pool, and with NULL from the ordinary per-context
 * acquire path.
 */
int cam_ife_hw_mgr_acquire_res_ife_out(struct cam_ife_hw_mgr_ctx *ife_ctx,
	struct cam_isp_in_port_generic_info *in_port,
	struct cam_ife_hw_mgr_stream_grp_config *grp_cfg);

int cam_ife_hw_mgr_init(struct cam_hw_mgr_intf *hw_mgr_intf, int *iommu_hdl);
void cam_ife_hw_mgr_deinit(void);

#endif /* _CAM_IFE_HW_MGR_H_ */
