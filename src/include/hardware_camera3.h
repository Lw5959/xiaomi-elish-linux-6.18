/*
 * hardware_camera3.h — Android Camera Module 2.4 & Camera HAL 3.2 标准 C ABI 定义
 *
 * 与 VNDK v30 android.hardware.camera.provider@2.4-legacy.so 及 camera.device@3.2-impl.so
 * 的 64 位结构体字段偏移严格对齐（已通过反汇编校验 sizeof(hw_module_t)=0xf8 等关键偏移）。
 */

#ifndef ELISH618_HARDWARE_CAMERA3_H
#define ELISH618_HARDWARE_CAMERA3_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- cutils/native_handle.h ---- */
typedef struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[];
} native_handle_t;

typedef const native_handle_t *buffer_handle_t;

native_handle_t *native_handle_clone(const native_handle_t *handle);
int native_handle_close(const native_handle_t *handle);
int native_handle_delete(native_handle_t *handle);

/* ---- system/camera_metadata.h (libcamera_metadata.so) ---- */
typedef struct camera_metadata camera_metadata_t;

typedef struct camera_metadata_rational {
    int32_t numerator;
    int32_t denominator;
} camera_metadata_rational_t;

typedef struct camera_metadata_ro_entry {
    size_t index;
    uint32_t tag;
    uint8_t type;
    size_t count;
    union {
        const uint8_t *u8;
        const int32_t *i32;
        const float *f;
        const int64_t *i64;
        const double *d;
        const camera_metadata_rational_t *r;
    } data;
} camera_metadata_ro_entry_t;

camera_metadata_t *allocate_camera_metadata(size_t entry_capacity, size_t data_capacity);
void free_camera_metadata(camera_metadata_t *metadata);
camera_metadata_t *clone_camera_metadata(const camera_metadata_t *src);
size_t get_camera_metadata_entry_count(const camera_metadata_t *metadata);
size_t get_camera_metadata_data_count(const camera_metadata_t *metadata);
int append_camera_metadata(camera_metadata_t *dst, const camera_metadata_t *src);
int add_camera_metadata_entry(camera_metadata_t *dst, uint32_t tag, const void *data, size_t data_count);
int update_camera_metadata_entry(camera_metadata_t *dst, size_t index, const void *data,
                                 size_t data_count, camera_metadata_ro_entry_t *updated_entry);
int find_camera_metadata_ro_entry(const camera_metadata_t *src, uint32_t tag,
                                  camera_metadata_ro_entry_t *entry);

/* ---- hardware/hardware.h ---- */
#define MAKE_TAG_CONSTANT(A, B, C, D) (((A) << 24) | ((B) << 16) | ((C) << 8) | (D))
#define HARDWARE_MODULE_TAG MAKE_TAG_CONSTANT('H', 'W', 'M', 'T')
#define HARDWARE_DEVICE_TAG MAKE_TAG_CONSTANT('H', 'W', 'D', 'T')

#define HARDWARE_MAKE_API_VERSION(maj, min) ((((maj) & 0xff) << 8) | ((min) & 0xff))
#define HARDWARE_HAL_API_VERSION HARDWARE_MAKE_API_VERSION(1, 0)
#define CAMERA_MODULE_API_VERSION_2_4 HARDWARE_MAKE_API_VERSION(2, 4)
#define CAMERA_DEVICE_API_VERSION_3_2 HARDWARE_MAKE_API_VERSION(3, 2)

#define CAMERA_HARDWARE_MODULE_ID "camera"
#define HAL_MODULE_INFO_SYM HMI

struct hw_module_t;
struct hw_device_t;

typedef struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *module, const char *id, struct hw_device_t **device);
} hw_module_methods_t;

typedef struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    struct hw_module_methods_t *methods;
    void *dso;
    uint64_t reserved[32 - 7];
} hw_module_t;

typedef struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t *module;
    uint64_t reserved[12];
    int (*close)(struct hw_device_t *device);
} hw_device_t;

/* ---- hardware/camera_common.h ---- */
#define CAMERA_FACING_BACK  0
#define CAMERA_FACING_FRONT 1

typedef struct camera_info {
    int facing;
    int orientation;
    uint32_t device_version;
    const camera_metadata_t *static_camera_characteristics;
    int resource_cost;
    char **conflicting_devices;
    size_t conflicting_devices_length;
} camera_info_t;

typedef enum camera_device_status {
    CAMERA_DEVICE_STATUS_NOT_PRESENT = 0,
    CAMERA_DEVICE_STATUS_PRESENT = 1,
    CAMERA_DEVICE_STATUS_ENUMERATING = 2
} camera_device_status_t;

typedef enum torch_mode_status {
    TORCH_MODE_STATUS_NOT_AVAILABLE = 0,
    TORCH_MODE_STATUS_AVAILABLE_OFF = 1,
    TORCH_MODE_STATUS_AVAILABLE_ON = 2
} torch_mode_status_t;

typedef struct camera_module_callbacks {
    void (*camera_device_status_change)(const struct camera_module_callbacks *,
                                        int camera_id, int new_status);
    void (*torch_mode_status_change)(const struct camera_module_callbacks *,
                                     const char *camera_id, int new_status);
} camera_module_callbacks_t;

typedef struct vendor_tag_ops {
    int (*get_tag_count)(const struct vendor_tag_ops *ops);
    void (*get_all_tags)(const struct vendor_tag_ops *ops, uint32_t *tag_array);
    const char *(*get_section_name)(const struct vendor_tag_ops *ops, uint32_t tag);
    const char *(*get_tag_name)(const struct vendor_tag_ops *ops, uint32_t tag);
    int (*get_tag_type)(const struct vendor_tag_ops *ops, uint32_t tag);
    void *reserved[8];
} vendor_tag_ops_t;

typedef struct camera_module {
    hw_module_t common;
    int (*get_number_of_cameras)(void);
    int (*get_camera_info)(int camera_id, struct camera_info *info);
    int (*set_callbacks)(const camera_module_callbacks_t *callbacks);
    void (*get_vendor_tag_ops)(vendor_tag_ops_t *ops);
    int (*open_legacy)(const struct hw_module_t *module, const char *id,
                       uint32_t halVersion, struct hw_device_t **device);
    int (*set_torch_mode)(const char *camera_id, bool enabled);
    int (*init)(void);
    void *reserved[5];
} camera_module_t;

/* ---- hardware/camera3.h (v3.2) ---- */
typedef enum camera3_stream_type {
    CAMERA3_STREAM_OUTPUT = 0,
    CAMERA3_STREAM_INPUT = 1,
    CAMERA3_STREAM_BIDIRECTIONAL = 2
} camera3_stream_type_t;

typedef enum camera3_stream_rotation {
    CAMERA3_STREAM_ROTATION_0 = 0,
    CAMERA3_STREAM_ROTATION_90 = 1,
    CAMERA3_STREAM_ROTATION_180 = 2,
    CAMERA3_STREAM_ROTATION_270 = 3
} camera3_stream_rotation_t;

typedef struct camera3_stream {
    int stream_type;
    uint32_t width;
    uint32_t height;
    int format;
    uint32_t usage;
    uint32_t max_buffers;
    void *priv;
    int32_t data_space;
    int rotation;
    void *reserved[7];
} camera3_stream_t;

typedef struct camera3_stream_configuration {
    uint32_t num_streams;
    camera3_stream_t **streams;
    uint32_t operation_mode;
} camera3_stream_configuration_t;

typedef enum camera3_buffer_status {
    CAMERA3_BUFFER_STATUS_OK = 0,
    CAMERA3_BUFFER_STATUS_ERROR = 1
} camera3_buffer_status_t;

typedef struct camera3_stream_buffer {
    camera3_stream_t *stream;
    buffer_handle_t *buffer;
    int status;
    int acquire_fence;
    int release_fence;
} camera3_stream_buffer_t;

typedef enum camera3_request_template {
    CAMERA3_TEMPLATE_PREVIEW = 1,
    CAMERA3_TEMPLATE_STILL_CAPTURE = 2,
    CAMERA3_TEMPLATE_VIDEO_RECORD = 3,
    CAMERA3_TEMPLATE_VIDEO_SNAPSHOT = 4,
    CAMERA3_TEMPLATE_ZERO_SHUTTER_LAG = 5,
    CAMERA3_TEMPLATE_MANUAL = 6,
    CAMERA3_TEMPLATE_COUNT
} camera3_request_template_t;

typedef enum camera3_msg_type {
    CAMERA3_MSG_ERROR = 1,
    CAMERA3_MSG_SHUTTER = 2
} camera3_msg_type_t;

typedef enum camera3_error_msg_code {
    CAMERA3_MSG_ERROR_DEVICE = 1,
    CAMERA3_MSG_ERROR_REQUEST = 2,
    CAMERA3_MSG_ERROR_RESULT = 3,
    CAMERA3_MSG_ERROR_BUFFER = 4
} camera3_error_msg_code_t;

typedef struct camera3_error_msg {
    uint32_t frame_number;
    camera3_stream_t *error_stream;
    int error_code;
} camera3_error_msg_t;

typedef struct camera3_shutter_msg {
    uint32_t frame_number;
    uint64_t timestamp;
} camera3_shutter_msg_t;

typedef struct camera3_notify_msg {
    int type;
    union {
        camera3_error_msg_t error;
        camera3_shutter_msg_t shutter;
        uint8_t generic[32];
    } message;
} camera3_notify_msg_t;

typedef struct camera3_capture_request {
    uint32_t frame_number;
    const camera_metadata_t *settings;
    camera3_stream_buffer_t *input_buffer;
    uint32_t num_output_buffers;
    const camera3_stream_buffer_t *output_buffers;
} camera3_capture_request_t;

typedef struct camera3_capture_result {
    uint32_t frame_number;
    const camera_metadata_t *result;
    uint32_t num_output_buffers;
    const camera3_stream_buffer_t *output_buffers;
    const camera3_stream_buffer_t *input_buffer;
    uint32_t partial_result;
} camera3_capture_result_t;

typedef struct camera3_callback_ops {
    void (*process_capture_result)(const struct camera3_callback_ops *,
                                   const camera3_capture_result_t *result);
    void (*notify)(const struct camera3_callback_ops *,
                   const camera3_notify_msg_t *msg);
    void *reserved[8];
} camera3_callback_ops_t;

typedef struct camera3_device_ops {
    int (*initialize)(const struct camera3_device *,
                      const camera3_callback_ops_t *callback_ops);
    int (*configure_streams)(const struct camera3_device *,
                             camera3_stream_configuration_t *stream_list);
    int (*register_stream_buffers)(const struct camera3_device *,
                                   const void *buffer_set);
    const camera_metadata_t *(*construct_default_request_settings)(
        const struct camera3_device *, int type);
    int (*process_capture_request)(const struct camera3_device *,
                                   camera3_capture_request_t *request);
    void (*get_metadata_vendor_tag_ops)(const struct camera3_device *,
                                        vendor_tag_ops_t *ops);
    void (*dump)(const struct camera3_device *, int fd);
    int (*flush)(const struct camera3_device *);
    void *reserved[8];
} camera3_device_ops_t;

typedef struct camera3_device {
    hw_device_t common;
    camera3_device_ops_t *ops;
    void *priv;
} camera3_device_t;

enum {
    CAMERA3_JPEG_BLOB_ID = 0x00FF
};

typedef struct camera3_jpeg_blob {
    uint16_t jpeg_blob_id;
    uint32_t jpeg_size;
} camera3_jpeg_blob_t;

/* Static assertions verifying 64-bit ABI layout */
#ifdef __cplusplus
static_assert(sizeof(hw_module_t) == 0xf8, "hw_module_t size mismatch");
static_assert(offsetof(camera_module_t, get_number_of_cameras) == 0xf8, "get_number_of_cameras offset mismatch");
static_assert(offsetof(camera_module_t, get_camera_info) == 0x100, "get_camera_info offset mismatch");
static_assert(offsetof(camera_module_t, init) == 0x128, "init offset mismatch");
#endif

#ifdef __cplusplus
}
#endif

#endif /* ELISH618_HARDWARE_CAMERA3_H */
