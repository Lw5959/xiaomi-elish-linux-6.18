/*
 * camera_metadata.cpp — Camera3 静态能力特征、默认请求模板、动态帧结果元数据与小米 Vendor Tag 实现
 */

#include "camera_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/system_properties.h>

namespace elish_cam {

int get_prop_int(const char *key, int def_val) {
    char buf[PROP_VALUE_MAX] = {};
    if (__system_property_get(key, buf) > 0) {
        return atoi(buf);
    }
    return def_val;
}

int get_sensor_orientation(int cam_id) {
    char key[64];
    snprintf(key, sizeof(key), "persist.elish618.cam%d.orient", cam_id);
    return get_prop_int(key, kSensorSpecs[cam_id].default_orientation);
}

void upsert_metadata(camera_metadata_t *m, uint32_t tag, const void *data, size_t count) {
    if (!m) return;
    camera_metadata_ro_entry_t ro {};
    if (find_camera_metadata_ro_entry(m, tag, &ro) == 0) {
        update_camera_metadata_entry(m, ro.index, data, count, nullptr);
    } else {
        add_camera_metadata_entry(m, tag, data, count);
    }
}

camera_metadata_t *clone_metadata_with_headroom(const camera_metadata_t *src) {
    if (!src) return nullptr;
    size_t ec = get_camera_metadata_entry_count(src) + 32;
    size_t dc = get_camera_metadata_data_count(src) + 512;
    camera_metadata_t *dst = allocate_camera_metadata(ec, dc);
    if (!dst) return nullptr;
    if (append_camera_metadata(dst, src) != 0) {
        free_camera_metadata(dst);
        return nullptr;
    }
    return dst;
}

void extract_jpeg_request_params(const camera_metadata_t *settings,
                                 int &jpeg_quality, int &jpeg_orientation) {
    jpeg_quality = 92;
    jpeg_orientation = 0;
    if (!settings) return;
    camera_metadata_ro_entry_t e {};
    if (find_camera_metadata_ro_entry(settings, ACAMERA_JPEG_QUALITY, &e) == 0 && e.count > 0) {
        jpeg_quality = e.data.u8[0];
    }
    if (find_camera_metadata_ro_entry(settings, ACAMERA_JPEG_ORIENTATION, &e) == 0 && e.count > 0) {
        jpeg_orientation = e.data.i32[0];
    }
}

camera_metadata_t *populate_capture_result_metadata(ElishCameraDevice *dev,
                                                    const camera_metadata_t *req_settings,
                                                    uint64_t ts_ns, bool got_hw_frame,
                                                    const std::vector<uint8_t> &rgb_frame,
                                                    uint32_t rgb_w, uint32_t rgb_h) {
    camera_metadata_t *res_meta = req_settings
        ? clone_metadata_with_headroom(req_settings)
        : build_default_request(dev->cam_id, CAMERA3_TEMPLATE_PREVIEW);
    if (!res_meta) return nullptr;

    int64_t ts_i64 = (int64_t)ts_ns;
    int64_t skew_ns = 16666666LL;
    uint8_t ae_state = ACAMERA_CONTROL_AE_STATE_CONVERGED;
    uint8_t awb_state = ACAMERA_CONTROL_AWB_STATE_CONVERGED;
    uint8_t af_state = (dev->cam_id == 0)
        ? (dev->af_locked ? (uint8_t)ACAMERA_CONTROL_AF_STATE_FOCUSED_LOCKED
                          : (uint8_t)ACAMERA_CONTROL_AF_STATE_PASSIVE_FOCUSED)
        : (uint8_t)ACAMERA_CONTROL_AF_STATE_INACTIVE;
    uint8_t flash_state = (dev->cam_id == 0)
        ? (uint8_t)ACAMERA_FLASH_STATE_READY
        : (uint8_t)ACAMERA_FLASH_STATE_UNAVAILABLE;
    uint8_t lens_state = ACAMERA_LENS_STATE_STATIONARY;
    uint8_t pipe_depth = 2;

    /* 相机内闪光灯常亮模式 (TORCH) 控制 */
    if (dev->cam_id == 0) {
        camera_metadata_ro_entry_t fm {};
        bool want_torch = false;
        if (find_camera_metadata_ro_entry(res_meta, ACAMERA_FLASH_MODE, &fm) == 0 &&
            fm.count > 0 && fm.data.u8[0] == ACAMERA_FLASH_MODE_TORCH) {
            want_torch = true;
        }
        if (want_torch != dev->cam_torch_on) {
            write_flash_torch_hw(want_torch);
            dev->cam_torch_on = want_torch;
        }
        if (dev->cam_torch_on) {
            flash_state = ACAMERA_FLASH_STATE_FIRED;
        }
    }

    update_contrast_af(dev, res_meta, got_hw_frame, ts_ns, rgb_frame, rgb_w, rgb_h, af_state, lens_state);

    upsert_metadata(res_meta, ACAMERA_SENSOR_TIMESTAMP, &ts_i64, 1);
    upsert_metadata(res_meta, ACAMERA_SENSOR_ROLLING_SHUTTER_SKEW, &skew_ns, 1);
    upsert_metadata(res_meta, ACAMERA_CONTROL_AE_STATE, &ae_state, 1);
    upsert_metadata(res_meta, ACAMERA_CONTROL_AWB_STATE, &awb_state, 1);
    upsert_metadata(res_meta, ACAMERA_CONTROL_AF_STATE, &af_state, 1);
    upsert_metadata(res_meta, ACAMERA_FLASH_STATE, &flash_state, 1);
    upsert_metadata(res_meta, ACAMERA_LENS_STATE, &lens_state, 1);
    upsert_metadata(res_meta, ACAMERA_REQUEST_PIPELINE_DEPTH, &pipe_depth, 1);
    return res_meta;
}

camera_metadata_t *build_static_characteristics(int cam_id) {
    const SensorSpec &spec = kSensorSpecs[cam_id];
    camera_metadata_t *m = allocate_camera_metadata(112, 8192);
    if (!m) return nullptr;

    auto add_u8 = [&](uint32_t tag, const std::vector<uint8_t> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };
    auto add_i32 = [&](uint32_t tag, const std::vector<int32_t> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };
    auto add_i64 = [&](uint32_t tag, const std::vector<int64_t> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };
    auto add_f = [&](uint32_t tag, const std::vector<float> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };

    add_u8(ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL, {ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED});
    add_u8(ACAMERA_LENS_FACING, {spec.meta_facing});
    add_i32(ACAMERA_SENSOR_ORIENTATION, {get_sensor_orientation(cam_id)});
    add_u8(ACAMERA_FLASH_INFO_AVAILABLE,
           {cam_id == 0 ? (uint8_t)ACAMERA_FLASH_INFO_AVAILABLE_TRUE
                        : (uint8_t)ACAMERA_FLASH_INFO_AVAILABLE_FALSE});

    add_u8(ACAMERA_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES,
           {ACAMERA_COLOR_CORRECTION_ABERRATION_MODE_OFF, ACAMERA_COLOR_CORRECTION_ABERRATION_MODE_FAST});
    add_u8(ACAMERA_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES,
           {ACAMERA_CONTROL_AE_ANTIBANDING_MODE_OFF, ACAMERA_CONTROL_AE_ANTIBANDING_MODE_50HZ,
            ACAMERA_CONTROL_AE_ANTIBANDING_MODE_60HZ, ACAMERA_CONTROL_AE_ANTIBANDING_MODE_AUTO});
    if (cam_id == 0) {
        add_u8(ACAMERA_CONTROL_AE_AVAILABLE_MODES,
               {ACAMERA_CONTROL_AE_MODE_OFF, ACAMERA_CONTROL_AE_MODE_ON,
                ACAMERA_CONTROL_AE_MODE_ON_AUTO_FLASH, ACAMERA_CONTROL_AE_MODE_ON_ALWAYS_FLASH});
    } else {
        add_u8(ACAMERA_CONTROL_AE_AVAILABLE_MODES,
               {ACAMERA_CONTROL_AE_MODE_OFF, ACAMERA_CONTROL_AE_MODE_ON});
    }
    add_i32(ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, {15, 30, 30, 30});
    add_i32(ACAMERA_CONTROL_AE_COMPENSATION_RANGE, {-6, 6});
    camera_metadata_rational_t comp_step {1, 2};
    add_camera_metadata_entry(m, ACAMERA_CONTROL_AE_COMPENSATION_STEP, &comp_step, 1);
    add_u8(ACAMERA_CONTROL_AE_LOCK_AVAILABLE, {ACAMERA_CONTROL_AE_LOCK_AVAILABLE_TRUE});

    if (cam_id == 0) {
        add_u8(ACAMERA_CONTROL_AF_AVAILABLE_MODES,
               {ACAMERA_CONTROL_AF_MODE_OFF, ACAMERA_CONTROL_AF_MODE_AUTO,
                ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE, ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO});
    } else {
        add_u8(ACAMERA_CONTROL_AF_AVAILABLE_MODES, {ACAMERA_CONTROL_AF_MODE_OFF});
    }

    add_u8(ACAMERA_CONTROL_AVAILABLE_EFFECTS, {ACAMERA_CONTROL_EFFECT_MODE_OFF});
    add_u8(ACAMERA_CONTROL_AVAILABLE_MODES,
           {ACAMERA_CONTROL_MODE_OFF, ACAMERA_CONTROL_MODE_AUTO});
    add_u8(ACAMERA_CONTROL_AVAILABLE_SCENE_MODES, {ACAMERA_CONTROL_SCENE_MODE_DISABLED});
    add_u8(ACAMERA_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES,
           {ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF});
    add_u8(ACAMERA_CONTROL_AWB_AVAILABLE_MODES,
           {ACAMERA_CONTROL_AWB_MODE_OFF, ACAMERA_CONTROL_AWB_MODE_AUTO});
    add_u8(ACAMERA_CONTROL_AWB_LOCK_AVAILABLE, {ACAMERA_CONTROL_AWB_LOCK_AVAILABLE_TRUE});
    /* 后置摄像头具备 VCM 反差自动对焦，向 Camera2 开放 1 个 AF 对焦区域以支持点按区域对焦 */
    add_i32(ACAMERA_CONTROL_MAX_REGIONS, {0, 0, cam_id == 0 ? 1 : 0});

    add_i32(ACAMERA_JPEG_AVAILABLE_THUMBNAIL_SIZES, {0, 0, 160, 120, 320, 240});
    add_i32(ELISH_JPEG_MAX_SIZE, {12 * 1024 * 1024});

    add_f(ACAMERA_LENS_INFO_AVAILABLE_APERTURES, {2.0f});
    add_f(ACAMERA_LENS_INFO_AVAILABLE_FILTER_DENSITIES, {0.0f});
    add_f(ACAMERA_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, {spec.focal_length});
    add_u8(ACAMERA_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION,
           {ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF});
    add_f(ACAMERA_LENS_INFO_HYPERFOCAL_DISTANCE, {0.2f});
    add_f(ACAMERA_LENS_INFO_MINIMUM_FOCUS_DISTANCE, {cam_id == 0 ? 10.0f : 0.0f});
    add_u8(ACAMERA_LENS_INFO_FOCUS_DISTANCE_CALIBRATION,
           {ACAMERA_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED});

    add_u8(ACAMERA_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES,
           {ACAMERA_NOISE_REDUCTION_MODE_OFF, ACAMERA_NOISE_REDUCTION_MODE_FAST});
    add_u8(ACAMERA_SHADING_AVAILABLE_MODES,
           {ACAMERA_SHADING_MODE_OFF, ACAMERA_SHADING_MODE_FAST});
    add_u8(ACAMERA_TONEMAP_AVAILABLE_TONE_MAP_MODES,
           {ACAMERA_TONEMAP_MODE_FAST, ACAMERA_TONEMAP_MODE_HIGH_QUALITY});

    add_u8(ACAMERA_REQUEST_AVAILABLE_CAPABILITIES,
           {ACAMERA_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE});
    add_i32(ACAMERA_REQUEST_MAX_NUM_OUTPUT_STREAMS, {0, 3, 1});
    add_i32(ELISH_REQUEST_MAX_NUM_INPUT_STREAMS, {0});
    add_u8(ACAMERA_REQUEST_PIPELINE_MAX_DEPTH, {4});
    add_i32(ACAMERA_REQUEST_PARTIAL_RESULT_COUNT, {1});

    /* 实时预览/录像流支持至 2.5K/1440p，拍照 BLOB 流完整开放后置 4208x3120 (13MP) 与前置 3280x2464 (8MP) 原生全尺寸 */
    struct Res { int32_t w, h; };
    const Res yuv_sizes[] = {
        {2560, 1440}, {1920, 1440}, {1920, 1080}, {1600, 1200}, {1440, 1080},
        {1280, 960},  {1280, 720},  {960, 720},   {640, 480},   {320, 240}
    };
    const Res rear_blob_sizes[] = {
        {4208, 3120}, {4160, 3120}, {4000, 3000}, {3840, 2160}, {3264, 2448},
        {2560, 1920}, {2560, 1440}, {1920, 1440}, {1920, 1080}, {1600, 1200},
        {1440, 1080}, {1280, 960},  {1280, 720},  {960, 720},   {640, 480}, {320, 240}
    };
    const Res front_blob_sizes[] = {
        {3280, 2464}, {3264, 2448}, {2560, 1920}, {2560, 1440}, {1920, 1440},
        {1920, 1080}, {1600, 1200}, {1440, 1080}, {1280, 960},  {1280, 720},
        {960, 720},   {640, 480},   {320, 240}
    };
    const int32_t yuv_fmts[] = {HAL_PF_IMPLEMENTATION_DEFINED, HAL_PF_YCBCR_420_888};

    std::vector<int32_t> stream_cfgs;
    std::vector<int64_t> min_durs;
    std::vector<int64_t> stall_durs;
    for (int32_t fmt : yuv_fmts) {
        for (const auto &s : yuv_sizes) {
            stream_cfgs.insert(stream_cfgs.end(),
                               {fmt, s.w, s.h, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT});
            min_durs.insert(min_durs.end(), {fmt, s.w, s.h, 33333333LL});
            stall_durs.insert(stall_durs.end(), {fmt, s.w, s.h, 0LL});
        }
    }
    const Res *blob_list = (cam_id == 0) ? rear_blob_sizes : front_blob_sizes;
    size_t blob_cnt = (cam_id == 0)
        ? (sizeof(rear_blob_sizes) / sizeof(rear_blob_sizes[0]))
        : (sizeof(front_blob_sizes) / sizeof(front_blob_sizes[0]));
    for (size_t i = 0; i < blob_cnt; ++i) {
        const auto &s = blob_list[i];
        int64_t dur = (s.w > 2560) ? 66666666LL : 33333333LL;
        stream_cfgs.insert(stream_cfgs.end(),
                           {HAL_PF_BLOB, s.w, s.h, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT});
        min_durs.insert(min_durs.end(), {HAL_PF_BLOB, s.w, s.h, dur});
        stall_durs.insert(stall_durs.end(), {HAL_PF_BLOB, s.w, s.h, dur});
    }
    add_i32(ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, stream_cfgs);
    add_i64(ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, min_durs);
    add_i64(ACAMERA_SCALER_AVAILABLE_STALL_DURATIONS, stall_durs);
    add_f(ACAMERA_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, {4.0f});
    add_u8(ACAMERA_SCALER_CROPPING_TYPE, {ACAMERA_SCALER_CROPPING_TYPE_CENTER_ONLY});

    int32_t aw = (int32_t)spec.raw_width;
    int32_t ah = (int32_t)spec.raw_height;
    add_i32(ACAMERA_SENSOR_INFO_ACTIVE_ARRAY_SIZE, {0, 0, aw, ah});
    add_i32(ACAMERA_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, {0, 0, aw, ah});
    add_i32(ACAMERA_SENSOR_INFO_PIXEL_ARRAY_SIZE, {aw, ah});
    add_f(ACAMERA_SENSOR_INFO_PHYSICAL_SIZE, {spec.phys_w_mm, spec.phys_h_mm});
    add_i32(ACAMERA_SENSOR_INFO_SENSITIVITY_RANGE, {100, 1600});
    add_i64(ACAMERA_SENSOR_INFO_EXPOSURE_TIME_RANGE, {100000LL, 100000000LL});
    add_i64(ACAMERA_SENSOR_INFO_MAX_FRAME_DURATION, {100000000LL});
    add_u8(ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT,
           {ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG});
    add_i32(ACAMERA_SENSOR_INFO_WHITE_LEVEL, {1023});
    add_i32(ACAMERA_SENSOR_BLACK_LEVEL_PATTERN, {64, 64, 64, 64});
    add_u8(ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE,
           {ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN});
    add_i32(ACAMERA_SENSOR_AVAILABLE_TEST_PATTERN_MODES,
            {ACAMERA_SENSOR_TEST_PATTERN_MODE_OFF});

    add_u8(ACAMERA_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES,
           {ACAMERA_STATISTICS_FACE_DETECT_MODE_OFF});
    add_i32(ACAMERA_STATISTICS_INFO_MAX_FACE_COUNT, {0});
    add_u8(ACAMERA_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, {0});
    add_u8(ACAMERA_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES,
           {ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE_OFF});
    add_i32(ACAMERA_SYNC_MAX_LATENCY, {ACAMERA_SYNC_MAX_LATENCY_UNKNOWN});

    /* 写入小米相机角色 ID (0 = 后置主摄, 1 = 前置相机) 及基础能力 Vendor Tag，放行 MiuiCamera 启动校验 */
    int32_t role_id = (cam_id == 0) ? 0 : 1;
    add_i32(ELISH_VTAG_ROLE_CAMERA_ID, {role_id});
    add_i32(ELISH_VTAG_ROLE_CAMERA_IDS, {role_id});
    add_u8(ELISH_VTAG_XIAOMI_VIDEO_STAB, {0});

    std::vector<int32_t> req_keys = {
        ACAMERA_COLOR_CORRECTION_ABERRATION_MODE,
        ACAMERA_CONTROL_AE_ANTIBANDING_MODE,
        ACAMERA_CONTROL_AE_EXPOSURE_COMPENSATION,
        ACAMERA_CONTROL_AE_LOCK,
        ACAMERA_CONTROL_AE_MODE,
        ACAMERA_CONTROL_AE_TARGET_FPS_RANGE,
        ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER,
        ACAMERA_CONTROL_AF_MODE,
        ACAMERA_CONTROL_AF_TRIGGER,
        ACAMERA_CONTROL_AWB_LOCK,
        ACAMERA_CONTROL_AWB_MODE,
        ACAMERA_CONTROL_CAPTURE_INTENT,
        ACAMERA_CONTROL_EFFECT_MODE,
        ACAMERA_CONTROL_MODE,
        ACAMERA_CONTROL_SCENE_MODE,
        ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE,
        ACAMERA_FLASH_MODE,
        ACAMERA_JPEG_ORIENTATION,
        ACAMERA_JPEG_QUALITY,
        ACAMERA_JPEG_THUMBNAIL_QUALITY,
        ACAMERA_JPEG_THUMBNAIL_SIZE,
        ACAMERA_LENS_APERTURE,
        ACAMERA_LENS_FOCAL_LENGTH,
        ACAMERA_LENS_OPTICAL_STABILIZATION_MODE,
        ACAMERA_NOISE_REDUCTION_MODE,
        ACAMERA_SCALER_CROP_REGION,
        ACAMERA_STATISTICS_FACE_DETECT_MODE,
        (int32_t)ELISH_VTAG_XIAOMI_ASD_ENABLED,
        (int32_t)ELISH_VTAG_XIAOMI_HDR_ENABLED,
    };
    if (cam_id == 0) {
        req_keys.push_back(ACAMERA_CONTROL_AF_REGIONS);
    }
    std::vector<int32_t> res_keys = req_keys;
    res_keys.insert(res_keys.end(), {
        ACAMERA_CONTROL_AE_STATE,
        ACAMERA_CONTROL_AF_STATE,
        ACAMERA_CONTROL_AWB_STATE,
        ACAMERA_FLASH_STATE,
        ACAMERA_LENS_STATE,
        ACAMERA_REQUEST_PIPELINE_DEPTH,
        ACAMERA_SENSOR_TIMESTAMP,
        ACAMERA_SENSOR_EXPOSURE_TIME,
        ACAMERA_SENSOR_SENSITIVITY,
        ACAMERA_SENSOR_ROLLING_SHUTTER_SKEW,
    });
    const std::vector<int32_t> char_keys = {
        ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL,
        ACAMERA_LENS_FACING,
        ACAMERA_SENSOR_ORIENTATION,
        ACAMERA_FLASH_INFO_AVAILABLE,
        ACAMERA_CONTROL_MAX_REGIONS,
        ACAMERA_REQUEST_AVAILABLE_CAPABILITIES,
        ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
        ACAMERA_SENSOR_INFO_ACTIVE_ARRAY_SIZE,
        ACAMERA_SENSOR_INFO_PHYSICAL_SIZE,
        (int32_t)ELISH_VTAG_ROLE_CAMERA_ID,
        (int32_t)ELISH_VTAG_ROLE_CAMERA_IDS,
        (int32_t)ELISH_VTAG_XIAOMI_VIDEO_STAB,
    };
    add_i32(ACAMERA_REQUEST_AVAILABLE_REQUEST_KEYS, req_keys);
    add_i32(ACAMERA_REQUEST_AVAILABLE_RESULT_KEYS, res_keys);
    add_i32(ACAMERA_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, char_keys);

    return m;
}

camera_metadata_t *build_default_request(int cam_id, int template_type) {
    const SensorSpec &spec = kSensorSpecs[cam_id];
    camera_metadata_t *m = allocate_camera_metadata(48, 1024);
    if (!m) return nullptr;

    auto add_u8 = [&](uint32_t tag, uint8_t v) { add_camera_metadata_entry(m, tag, &v, 1); };
    auto add_i32 = [&](uint32_t tag, const std::vector<int32_t> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };
    auto add_i64 = [&](uint32_t tag, int64_t v) { add_camera_metadata_entry(m, tag, &v, 1); };
    auto add_f = [&](uint32_t tag, float v) { add_camera_metadata_entry(m, tag, &v, 1); };

    uint8_t intent = ACAMERA_CONTROL_CAPTURE_INTENT_PREVIEW;
    switch (template_type) {
    case CAMERA3_TEMPLATE_STILL_CAPTURE: intent = ACAMERA_CONTROL_CAPTURE_INTENT_STILL_CAPTURE; break;
    case CAMERA3_TEMPLATE_VIDEO_RECORD: intent = ACAMERA_CONTROL_CAPTURE_INTENT_VIDEO_RECORD; break;
    case CAMERA3_TEMPLATE_VIDEO_SNAPSHOT: intent = ACAMERA_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT; break;
    case CAMERA3_TEMPLATE_ZERO_SHUTTER_LAG: intent = ACAMERA_CONTROL_CAPTURE_INTENT_ZERO_SHUTTER_LAG; break;
    case CAMERA3_TEMPLATE_MANUAL: intent = ACAMERA_CONTROL_CAPTURE_INTENT_MANUAL; break;
    default: intent = ACAMERA_CONTROL_CAPTURE_INTENT_PREVIEW; break;
    }

    add_u8(ACAMERA_CONTROL_CAPTURE_INTENT, intent);
    add_u8(ACAMERA_CONTROL_MODE, ACAMERA_CONTROL_MODE_AUTO);
    add_u8(ACAMERA_CONTROL_AE_MODE, ACAMERA_CONTROL_AE_MODE_ON);
    add_u8(ACAMERA_CONTROL_AE_ANTIBANDING_MODE, ACAMERA_CONTROL_AE_ANTIBANDING_MODE_AUTO);
    add_i32(ACAMERA_CONTROL_AE_EXPOSURE_COMPENSATION, {0});
    add_u8(ACAMERA_CONTROL_AE_LOCK, ACAMERA_CONTROL_AE_LOCK_OFF);
    add_u8(ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER, ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
    add_i32(ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, {15, 30});

    uint8_t af_mode = (cam_id == 0)
        ? ((template_type == CAMERA3_TEMPLATE_VIDEO_RECORD)
               ? ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO
               : ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE)
        : ACAMERA_CONTROL_AF_MODE_OFF;
    add_u8(ACAMERA_CONTROL_AF_MODE, af_mode);
    add_u8(ACAMERA_CONTROL_AF_TRIGGER, ACAMERA_CONTROL_AF_TRIGGER_IDLE);
    if (cam_id == 0) {
        add_i32(ACAMERA_CONTROL_AF_REGIONS, {0, 0, 0, 0, 0});
    }

    add_u8(ACAMERA_CONTROL_AWB_MODE, ACAMERA_CONTROL_AWB_MODE_AUTO);
    add_u8(ACAMERA_CONTROL_AWB_LOCK, ACAMERA_CONTROL_AWB_LOCK_OFF);
    add_u8(ACAMERA_CONTROL_EFFECT_MODE, ACAMERA_CONTROL_EFFECT_MODE_OFF);
    add_u8(ACAMERA_CONTROL_SCENE_MODE, ACAMERA_CONTROL_SCENE_MODE_DISABLED);
    add_u8(ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE, ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF);

    add_u8(ACAMERA_COLOR_CORRECTION_ABERRATION_MODE, ACAMERA_COLOR_CORRECTION_ABERRATION_MODE_FAST);
    add_u8(ACAMERA_NOISE_REDUCTION_MODE, ACAMERA_NOISE_REDUCTION_MODE_FAST);
    add_u8(ACAMERA_SHADING_MODE, ACAMERA_SHADING_MODE_FAST);
    add_u8(ACAMERA_TONEMAP_MODE, ACAMERA_TONEMAP_MODE_FAST);
    add_u8(ACAMERA_FLASH_MODE, ACAMERA_FLASH_MODE_OFF);

    add_i32(ACAMERA_JPEG_ORIENTATION, {0});
    add_u8(ACAMERA_JPEG_QUALITY, 92);
    add_u8(ACAMERA_JPEG_THUMBNAIL_QUALITY, 85);
    add_i32(ACAMERA_JPEG_THUMBNAIL_SIZE, {0, 0});

    add_f(ACAMERA_LENS_APERTURE, 2.0f);
    add_f(ACAMERA_LENS_FOCAL_LENGTH, spec.focal_length);
    add_f(ACAMERA_LENS_FOCUS_DISTANCE, 0.0f);
    add_u8(ACAMERA_LENS_OPTICAL_STABILIZATION_MODE, ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF);

    add_i32(ACAMERA_SCALER_CROP_REGION, {0, 0, (int32_t)spec.raw_width, (int32_t)spec.raw_height});
    add_i64(ACAMERA_SENSOR_EXPOSURE_TIME, 16666666LL);
    add_i64(ACAMERA_SENSOR_FRAME_DURATION, 33333333LL);
    add_i32(ACAMERA_SENSOR_SENSITIVITY, {200});
    add_u8(ACAMERA_SENSOR_TEST_PATTERN_MODE, ACAMERA_SENSOR_TEST_PATTERN_MODE_OFF);
    add_u8(ACAMERA_STATISTICS_FACE_DETECT_MODE, ACAMERA_STATISTICS_FACE_DETECT_MODE_OFF);
    add_u8(ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE, ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE_OFF);
    add_u8(ELISH_VTAG_XIAOMI_ASD_ENABLED, 0);
    add_u8(ELISH_VTAG_XIAOMI_HDR_ENABLED, 0);

    return m;
}

namespace {

struct VendorTagSpec {
    uint32_t tag;
    const char *section;
    const char *name;
    int type; /* 0 = TYPE_BYTE, 1 = TYPE_INT32 */
};

static const VendorTagSpec kVendorTags[ELISH_VTAG_COUNT] = {
    {ELISH_VTAG_ROLE_CAMERA_ID,     "com.xiaomi.cameraid.role", "cameraId",           1},
    {ELISH_VTAG_ROLE_CAMERA_IDS,    "com.xiaomi.cameraid.role", "cameraIds",          1},
    {ELISH_VTAG_XIAOMI_ASD_ENABLED, "xiaomi.ai.asd",            "enabled",            0},
    {ELISH_VTAG_XIAOMI_HDR_ENABLED, "xiaomi.hdr",               "enabled",            0},
    {ELISH_VTAG_XIAOMI_VIDEO_STAB,  "xiaomi.capabilities",      "videoStabilization", 0},
};

static int vt_get_tag_count(const vendor_tag_ops_t * /*ops*/) {
    return ELISH_VTAG_COUNT;
}

static void vt_get_all_tags(const vendor_tag_ops_t * /*ops*/, uint32_t *tag_array) {
    if (!tag_array) return;
    for (int i = 0; i < ELISH_VTAG_COUNT; ++i) {
        tag_array[i] = kVendorTags[i].tag;
    }
}

static const char *vt_get_section_name(const vendor_tag_ops_t * /*ops*/, uint32_t tag) {
    if (tag < ELISH_VTAG_BASE || tag >= ELISH_VTAG_BASE + ELISH_VTAG_COUNT) return nullptr;
    return kVendorTags[tag - ELISH_VTAG_BASE].section;
}

static const char *vt_get_tag_name(const vendor_tag_ops_t * /*ops*/, uint32_t tag) {
    if (tag < ELISH_VTAG_BASE || tag >= ELISH_VTAG_BASE + ELISH_VTAG_COUNT) return nullptr;
    return kVendorTags[tag - ELISH_VTAG_BASE].name;
}

static int vt_get_tag_type(const vendor_tag_ops_t * /*ops*/, uint32_t tag) {
    if (tag < ELISH_VTAG_BASE || tag >= ELISH_VTAG_BASE + ELISH_VTAG_COUNT) return -1;
    return kVendorTags[tag - ELISH_VTAG_BASE].type;
}

} // namespace

void mod_get_vendor_tag_ops(vendor_tag_ops_t *ops) {
    if (!ops) return;
    ops->get_tag_count = vt_get_tag_count;
    ops->get_all_tags = vt_get_all_tags;
    ops->get_section_name = vt_get_section_name;
    ops->get_tag_name = vt_get_tag_name;
    ops->get_tag_type = vt_get_tag_type;
}

} // namespace elish_cam
