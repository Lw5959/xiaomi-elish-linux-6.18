#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <pthread.h>
#include <stdalign.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <android/log.h>
#include <android/rect.h>

/* 直接使用 AOSP 稳定的 native_handle_t 与 AIMapper V5 定义 */
typedef struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[];
} native_handle_t;
typedef const native_handle_t* buffer_handle_t;

#include "elish618_gralloc.h"

/* 从 AOSP hardware/interfaces/graphics/mapper/stable-c/include/android/hardware/graphics/mapper/IMapper.h 对齐的结构体 */
typedef enum AIMapper_Version : uint32_t {
    AIMAPPER_VERSION_5 = 5,
} AIMapper_Version;

typedef enum AIMapper_Error : int32_t {
    AIMAPPER_ERROR_NONE = 0,
    AIMAPPER_ERROR_BAD_DESCRIPTOR = 1,
    AIMAPPER_ERROR_BAD_BUFFER = 2,
    AIMAPPER_ERROR_BAD_VALUE = 3,
    AIMAPPER_ERROR_NO_RESOURCES = 5,
    AIMAPPER_ERROR_UNSUPPORTED = 7,
} AIMapper_Error;

typedef struct AIMapper_MetadataType {
    const char* name;
    int64_t value;
} AIMapper_MetadataType;

typedef struct AIMapper_MetadataTypeDescription {
    AIMapper_MetadataType metadataType;
    const char* description;
    bool isGettable;
    bool isSettable;
    bool isOptional;
} AIMapper_MetadataTypeDescription;

typedef void (*AIMapper_DumpBufferCallback)(void* context, AIMapper_MetadataType metadataType,
                                            const void* value, size_t valueSize);
typedef void (*AIMapper_BeginDumpBufferCallback)(void* context);

typedef struct AIMapperV5 {
    AIMapper_Error (*importBuffer)(const native_handle_t* handle, buffer_handle_t* outBufferHandle);
    AIMapper_Error (*freeBuffer)(buffer_handle_t buffer);
    AIMapper_Error (*getTransportSize)(buffer_handle_t buffer, uint32_t* outNumFds, uint32_t* outNumInts);
    AIMapper_Error (*lock)(buffer_handle_t buffer, uint64_t cpuUsage, ARect accessRegion,
                           int acquireFence, void** outData);
    AIMapper_Error (*unlock)(buffer_handle_t buffer, int* releaseFence);
    AIMapper_Error (*flushLockedBuffer)(buffer_handle_t buffer);
    AIMapper_Error (*rereadLockedBuffer)(buffer_handle_t buffer);
    int32_t (*getMetadata)(buffer_handle_t buffer, AIMapper_MetadataType metadataType,
                           void* destBuffer, size_t destBufferSize);
    int32_t (*getStandardMetadata)(buffer_handle_t buffer, int64_t standardMetadataType,
                                   void* destBuffer, size_t destBufferSize);
    AIMapper_Error (*setMetadata)(buffer_handle_t buffer, AIMapper_MetadataType metadataType,
                                  const void* metadata, size_t metadataSize);
    AIMapper_Error (*setStandardMetadata)(buffer_handle_t buffer, int64_t standardMetadataType,
                                          const void* metadata, size_t metadataSize);
    AIMapper_Error (*listSupportedMetadataTypes)(
            const AIMapper_MetadataTypeDescription** outDescriptionList,
            size_t* outNumberOfDescriptions);
    AIMapper_Error (*dumpBuffer)(buffer_handle_t buffer,
                                 AIMapper_DumpBufferCallback dumpBufferCallback, void* context);
    AIMapper_Error (*dumpAllBuffers)(AIMapper_BeginDumpBufferCallback beginDumpCallback,
                                     AIMapper_DumpBufferCallback dumpBufferCallback, void* context);
    AIMapper_Error (*getReservedRegion)(buffer_handle_t buffer, void** outReservedRegion,
                                        uint64_t* outReservedSize);
} AIMapperV5;

typedef struct AIMapper {
    alignas(alignof(max_align_t)) AIMapper_Version version;
    AIMapperV5 v5;
} AIMapper;

#define LOG_TAG "elish618_mapper"
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)

static const char STD_META_NAME[]   = "android.hardware.graphics.common.StandardMetadataType";
static const char STD_COMP_NAME[]   = "android.hardware.graphics.common.Compression";
static const char STD_INTL_NAME[]   = "android.hardware.graphics.common.Interlaced";
static const char STD_CHROMA_NAME[] = "android.hardware.graphics.common.ChromaSiting";
static const char STD_PLC_NAME[]    = "android.hardware.graphics.common.PlaneLayoutComponentType";

/* 标准平面分量位标志（与 PlaneLayoutComponentType.aidl 一致） */
#define PLC_Y   (1LL << 0)
#define PLC_CB  (1LL << 1)
#define PLC_CR  (1LL << 2)
#define PLC_R   (1LL << 10)
#define PLC_G   (1LL << 11)
#define PLC_B   (1LL << 12)
#define PLC_RAW (1LL << 20)
#define PLC_A   (1LL << 30)

typedef struct elish618_imported {
    elish618_native_handle_t nh; /* 必须是首成员，使 buffer_handle_t 指向有效 native_handle_t */
    uint32_t imported_magic;
    void* mapped;
    size_t mapped_size;
    int lock_count;
    pthread_mutex_t lock;
} elish618_imported_t;

#define IMPORTED_MAGIC 0x494d5036U /* 'IMP6' */

static bool is_valid_raw_handle(const native_handle_t* h) {
    if (!h) return false;
    if (h->numFds != ELISH618_NUM_FDS || h->numInts != ELISH618_NUM_INTS) return false;
    return (uint32_t)h->data[EH_MAGIC] == ELISH618_HANDLE_MAGIC;
}

static elish618_imported_t* as_imported(buffer_handle_t buf) {
    if (!is_valid_raw_handle(buf)) return NULL;
    return (elish618_imported_t*)(void*)buf;
}

/* 轻量顺序字节写入器，严格匹配 AOSP IMapperMetadataTypes.h MetadataWriter */
typedef struct meta_writer {
    uint8_t* dst;
    size_t cap;
    int32_t pos;
} meta_writer_t;

static void mw_write(meta_writer_t* w, const void* src, size_t n) {
    if (w->dst && (size_t)w->pos + n <= w->cap) {
        memcpy(w->dst + w->pos, src, n);
    }
    w->pos += (int32_t)n;
}

static void mw_i32(meta_writer_t* w, int32_t v)  { mw_write(w, &v, 4); }
static void mw_u32(meta_writer_t* w, uint32_t v) { mw_write(w, &v, 4); }
static void mw_i64(meta_writer_t* w, int64_t v)  { mw_write(w, &v, 8); }
static void mw_u64(meta_writer_t* w, uint64_t v) { mw_write(w, &v, 8); }

static void mw_str(meta_writer_t* w, const char* s) {
    int64_t len = (int64_t)strlen(s);
    mw_i64(w, len);
    if (len > 0) mw_write(w, s, (size_t)len);
}

static void mw_ext(meta_writer_t* w, const char* name, int64_t value) {
    mw_str(w, name);
    mw_i64(w, value);
}

static void mw_std_hdr(meta_writer_t* w, int64_t type) {
    mw_ext(w, STD_META_NAME, type);
}

static void mw_comp(meta_writer_t* w, int64_t comp_type, int64_t off_bits, int64_t size_bits) {
    mw_ext(w, STD_PLC_NAME, comp_type);
    mw_i64(w, off_bits);
    mw_i64(w, size_bits);
}

static void wait_and_close_fence(int fence_fd) {
    if (fence_fd < 0) return;
    struct pollfd pfd = { .fd = fence_fd, .events = POLLIN, .revents = 0 };
    int ret;
    do {
        ret = poll(&pfd, 1, 3000);
    } while (ret < 0 && errno == EINTR);
    close(fence_fd);
}

static AIMapper_Error e6_import_buffer(const native_handle_t* handle,
                                       buffer_handle_t* outBufferHandle) {
    if (!outBufferHandle || !is_valid_raw_handle(handle)) {
        return AIMAPPER_ERROR_BAD_BUFFER;
    }
    int fd = dup(handle->data[EH_FD]);
    if (fd < 0) {
        ALOGE("importBuffer: dup(fd=%d) failed: %s", handle->data[EH_FD], strerror(errno));
        return AIMAPPER_ERROR_NO_RESOURCES;
    }
    elish618_imported_t* imp = calloc(1, sizeof(*imp));
    if (!imp) {
        close(fd);
        return AIMAPPER_ERROR_NO_RESOURCES;
    }
    memcpy(&imp->nh, handle, sizeof(imp->nh));
    imp->nh.version = sizeof(native_handle_t);
    imp->nh.numFds  = ELISH618_NUM_FDS;
    imp->nh.numInts = ELISH618_NUM_INTS;
    imp->nh.data[EH_FD] = fd;
    imp->imported_magic = IMPORTED_MAGIC;
    pthread_mutex_init(&imp->lock, NULL);

    *outBufferHandle = (buffer_handle_t)&imp->nh;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_free_buffer(buffer_handle_t buffer) {
    elish618_imported_t* imp = as_imported(buffer);
    if (!imp) return AIMAPPER_ERROR_BAD_BUFFER;

    if (imp->imported_magic == IMPORTED_MAGIC) {
        pthread_mutex_lock(&imp->lock);
        if (imp->mapped) {
            munmap(imp->mapped, imp->mapped_size);
            imp->mapped = NULL;
            imp->mapped_size = 0;
        }
        pthread_mutex_unlock(&imp->lock);
        pthread_mutex_destroy(&imp->lock);
        if (imp->nh.data[EH_FD] >= 0) close(imp->nh.data[EH_FD]);
        imp->imported_magic = 0;
        free(imp);
    }
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_get_transport_size(buffer_handle_t buffer,
                                            uint32_t* outNumFds, uint32_t* outNumInts) {
    if (!is_valid_raw_handle(buffer) || !outNumFds || !outNumInts) {
        return AIMAPPER_ERROR_BAD_BUFFER;
    }
    *outNumFds = ELISH618_NUM_FDS;
    *outNumInts = ELISH618_NUM_INTS;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_lock(buffer_handle_t buffer, uint64_t cpuUsage,
                              ARect accessRegion, int acquireFence, void** outData) {
    (void)accessRegion;
    wait_and_close_fence(acquireFence);
    if (!outData) return AIMAPPER_ERROR_BAD_VALUE;
    elish618_imported_t* imp = as_imported(buffer);
    if (!imp) return AIMAPPER_ERROR_BAD_BUFFER;

    size_t sz = (size_t)e6_u64_from_pair(imp->nh.data[EH_SIZE_LO], imp->nh.data[EH_SIZE_HI]);
    if (sz == 0) return AIMAPPER_ERROR_BAD_BUFFER;

    int fd = imp->nh.data[EH_FD];
    pthread_mutex_lock(&imp->lock);
    if (!imp->mapped) {
        void* p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED) {
            ALOGE("lock: mmap(fd=%d, sz=%zu) failed: %s", fd, sz, strerror(errno));
            pthread_mutex_unlock(&imp->lock);
            return AIMAPPER_ERROR_NO_RESOURCES;
        }
        imp->mapped = p;
        imp->mapped_size = sz;
    }
    imp->lock_count++;
    *outData = imp->mapped;
    pthread_mutex_unlock(&imp->lock);

    struct dma_buf_sync sync = { .flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW };
    if ((cpuUsage & 0xF0ULL) == 0 && (cpuUsage & 0x0FULL) != 0) {
        sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ;
    }
    (void)ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_unlock(buffer_handle_t buffer, int* releaseFence) {
    if (releaseFence) *releaseFence = -1;
    elish618_imported_t* imp = as_imported(buffer);
    if (!imp) return AIMAPPER_ERROR_BAD_BUFFER;

    struct dma_buf_sync sync = { .flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW };
    (void)ioctl(imp->nh.data[EH_FD], DMA_BUF_IOCTL_SYNC, &sync);

    pthread_mutex_lock(&imp->lock);
    if (imp->lock_count > 0) imp->lock_count--;
    pthread_mutex_unlock(&imp->lock);
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_flush_locked(buffer_handle_t buffer) {
    elish618_imported_t* imp = as_imported(buffer);
    if (!imp) return AIMAPPER_ERROR_BAD_BUFFER;
    struct dma_buf_sync sync = { .flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE };
    (void)ioctl(imp->nh.data[EH_FD], DMA_BUF_IOCTL_SYNC, &sync);
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_reread_locked(buffer_handle_t buffer) {
    elish618_imported_t* imp = as_imported(buffer);
    if (!imp) return AIMAPPER_ERROR_BAD_BUFFER;
    struct dma_buf_sync sync = { .flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
    (void)ioctl(imp->nh.data[EH_FD], DMA_BUF_IOCTL_SYNC, &sync);
    return AIMAPPER_ERROR_NONE;
}

static void encode_plane_layouts(meta_writer_t* w, const native_handle_t* h) {
    int32_t fmt     = h->data[EH_FORMAT];
    int64_t width   = (uint32_t)h->data[EH_WIDTH];
    int64_t height  = (uint32_t)h->data[EH_HEIGHT];
    int64_t strideB = (uint32_t)h->data[EH_STRIDE_BYTES];
    int64_t bpp     = (uint32_t)h->data[EH_BPP];
    int64_t uv_off  = (uint32_t)h->data[EH_UV_OFFSET];
    int64_t uv_str  = (uint32_t)h->data[EH_UV_STRIDE];
    int64_t v_off   = (uint32_t)h->data[EH_V_OFFSET];
    uint64_t total  = e6_u64_from_pair(h->data[EH_SIZE_LO], h->data[EH_SIZE_HI]);

    if (fmt == HAL_PF_YCBCR_420_888 || fmt == HAL_PF_YCRCB_420_SP) {
        /* 2 平面：Y + 交错 CbCr (NV12) 或 CrCb (NV21) */
        mw_i64(w, 2);
        /* Plane 0: Y */
        mw_i64(w, 1);
        mw_comp(w, PLC_Y, 0, 8);
        mw_i64(w, 0);
        mw_i64(w, 8);
        mw_i64(w, strideB);
        mw_i64(w, width);
        mw_i64(w, height);
        mw_i64(w, uv_off);
        mw_i64(w, 1);
        mw_i64(w, 1);
        /* Plane 1: UV */
        mw_i64(w, 2);
        if (fmt == HAL_PF_YCRCB_420_SP) {
            mw_comp(w, PLC_CR, 0, 8);
            mw_comp(w, PLC_CB, 8, 8);
        } else {
            mw_comp(w, PLC_CB, 0, 8);
            mw_comp(w, PLC_CR, 8, 8);
        }
        mw_i64(w, uv_off);
        mw_i64(w, 16);
        mw_i64(w, uv_str);
        mw_i64(w, (width + 1) / 2);
        mw_i64(w, (height + 1) / 2);
        mw_i64(w, (int64_t)(total - (uint64_t)uv_off));
        mw_i64(w, 2);
        mw_i64(w, 2);
        return;
    }

    if (fmt == HAL_PF_YV12) {
        mw_i64(w, 3);
        /* Y */
        mw_i64(w, 1); mw_comp(w, PLC_Y, 0, 8);
        mw_i64(w, 0); mw_i64(w, 8); mw_i64(w, strideB);
        mw_i64(w, width); mw_i64(w, height); mw_i64(w, uv_off); mw_i64(w, 1); mw_i64(w, 1);
        /* Cr */
        mw_i64(w, 1); mw_comp(w, PLC_CR, 0, 8);
        mw_i64(w, uv_off); mw_i64(w, 8); mw_i64(w, uv_str);
        mw_i64(w, (width + 1) / 2); mw_i64(w, (height + 1) / 2); mw_i64(w, v_off - uv_off);
        mw_i64(w, 2); mw_i64(w, 2);
        /* Cb */
        mw_i64(w, 1); mw_comp(w, PLC_CB, 0, 8);
        mw_i64(w, v_off); mw_i64(w, 8); mw_i64(w, uv_str);
        mw_i64(w, (width + 1) / 2); mw_i64(w, (height + 1) / 2);
        mw_i64(w, (int64_t)(total - (uint64_t)v_off));
        mw_i64(w, 2); mw_i64(w, 2);
        return;
    }

    /* 单平面 RGB / BLOB / Y8 */
    mw_i64(w, 1);
    switch (fmt) {
    case HAL_PF_RGBA_8888:
        mw_i64(w, 4);
        mw_comp(w, PLC_R, 0, 8); mw_comp(w, PLC_G, 8, 8);
        mw_comp(w, PLC_B, 16, 8); mw_comp(w, PLC_A, 24, 8);
        break;
    case HAL_PF_RGBX_8888:
        mw_i64(w, 3);
        mw_comp(w, PLC_R, 0, 8); mw_comp(w, PLC_G, 8, 8); mw_comp(w, PLC_B, 16, 8);
        break;
    case HAL_PF_BGRA_8888:
        mw_i64(w, 4);
        mw_comp(w, PLC_B, 0, 8); mw_comp(w, PLC_G, 8, 8);
        mw_comp(w, PLC_R, 16, 8); mw_comp(w, PLC_A, 24, 8);
        break;
    case HAL_PF_RGB_888:
        mw_i64(w, 3);
        mw_comp(w, PLC_R, 0, 8); mw_comp(w, PLC_G, 8, 8); mw_comp(w, PLC_B, 16, 8);
        break;
    case HAL_PF_RGB_565:
        mw_i64(w, 3);
        mw_comp(w, PLC_B, 0, 5); mw_comp(w, PLC_G, 5, 6); mw_comp(w, PLC_R, 11, 5);
        break;
    case HAL_PF_RGBA_1010102:
        mw_i64(w, 4);
        mw_comp(w, PLC_R, 0, 10); mw_comp(w, PLC_G, 10, 10);
        mw_comp(w, PLC_B, 20, 10); mw_comp(w, PLC_A, 30, 2);
        break;
    case HAL_PF_RGBA_FP16:
        mw_i64(w, 4);
        mw_comp(w, PLC_R, 0, 16); mw_comp(w, PLC_G, 16, 16);
        mw_comp(w, PLC_B, 32, 16); mw_comp(w, PLC_A, 48, 16);
        break;
    default:
        mw_i64(w, 1);
        mw_comp(w, PLC_RAW, 0, bpp * 8);
        break;
    }
    mw_i64(w, 0);              /* offsetInBytes */
    mw_i64(w, bpp * 8);        /* sampleIncrementInBits */
    mw_i64(w, strideB);        /* strideInBytes */
    mw_i64(w, width);          /* widthInSamples */
    mw_i64(w, height);         /* heightInSamples */
    mw_i64(w, (int64_t)total); /* totalSizeInBytes */
    mw_i64(w, 1);              /* horizontalSubsampling */
    mw_i64(w, 1);              /* verticalSubsampling */
}

static int32_t e6_get_standard_metadata(buffer_handle_t buffer, int64_t type,
                                        void* destBuffer, size_t destBufferSize) {
    if (!is_valid_raw_handle(buffer)) return -AIMAPPER_ERROR_BAD_BUFFER;
    meta_writer_t w = { .dst = (uint8_t*)destBuffer, .cap = destBufferSize, .pos = 0 };

    switch (type) {
    case 1: /* BUFFER_ID */
        mw_std_hdr(&w, type);
        mw_u64(&w, e6_u64_from_pair(buffer->data[EH_ID_LO], buffer->data[EH_ID_HI]));
        return w.pos;
    case 2: /* NAME */
        mw_std_hdr(&w, type);
        mw_str(&w, "elish618");
        return w.pos;
    case 3: /* WIDTH */
        mw_std_hdr(&w, type);
        mw_u64(&w, (uint32_t)buffer->data[EH_WIDTH]);
        return w.pos;
    case 4: /* HEIGHT */
        mw_std_hdr(&w, type);
        mw_u64(&w, (uint32_t)buffer->data[EH_HEIGHT]);
        return w.pos;
    case 5: /* LAYER_COUNT */
        mw_std_hdr(&w, type);
        mw_u64(&w, (uint32_t)buffer->data[EH_LAYERS]);
        return w.pos;
    case 6: /* PIXEL_FORMAT_REQUESTED */
        mw_std_hdr(&w, type);
        mw_i32(&w, buffer->data[EH_FORMAT]);
        return w.pos;
    case 7: /* PIXEL_FORMAT_FOURCC */
        mw_std_hdr(&w, type);
        mw_u32(&w, (uint32_t)buffer->data[EH_FOURCC]);
        return w.pos;
    case 8: /* PIXEL_FORMAT_MODIFIER */
        mw_std_hdr(&w, type);
        mw_u64(&w, e6_u64_from_pair(buffer->data[EH_MOD_LO], buffer->data[EH_MOD_HI]));
        return w.pos;
    case 9: /* USAGE */
        mw_std_hdr(&w, type);
        mw_u64(&w, e6_u64_from_pair(buffer->data[EH_USAGE_LO], buffer->data[EH_USAGE_HI]));
        return w.pos;
    case 10: /* ALLOCATION_SIZE */
        mw_std_hdr(&w, type);
        mw_u64(&w, e6_u64_from_pair(buffer->data[EH_SIZE_LO], buffer->data[EH_SIZE_HI]));
        return w.pos;
    case 11: /* PROTECTED_CONTENT */
        mw_std_hdr(&w, type);
        mw_u64(&w, 0);
        return w.pos;
    case 12: /* COMPRESSION = NONE */
        mw_std_hdr(&w, type);
        mw_ext(&w, STD_COMP_NAME, 0);
        return w.pos;
    case 13: /* INTERLACED = NONE */
        mw_std_hdr(&w, type);
        mw_ext(&w, STD_INTL_NAME, 0);
        return w.pos;
    case 14: /* CHROMA_SITING = NONE */
        mw_std_hdr(&w, type);
        mw_ext(&w, STD_CHROMA_NAME, 0);
        return w.pos;
    case 15: /* PLANE_LAYOUTS */
        mw_std_hdr(&w, type);
        encode_plane_layouts(&w, buffer);
        return w.pos;
    case 16: /* CROP */
        mw_std_hdr(&w, type);
        mw_i64(&w, 1);
        mw_i32(&w, 0);
        mw_i32(&w, 0);
        mw_i32(&w, buffer->data[EH_WIDTH]);
        mw_i32(&w, buffer->data[EH_HEIGHT]);
        return w.pos;
    case 17: /* DATASPACE */
        mw_std_hdr(&w, type);
        mw_i32(&w, buffer->data[EH_DATASPACE]);
        return w.pos;
    case 18: /* BLEND_MODE */
        mw_std_hdr(&w, type);
        mw_i32(&w, buffer->data[EH_BLEND_MODE]);
        return w.pos;
    case 19: /* SMPTE2086 (optional empty) */
    case 20: /* CTA861_3 (optional empty) */
    case 21: /* SMPTE2094_40 (optional empty) */
    case 22: /* SMPTE2094_10 (optional empty) */
        return 0;
    case 23: /* STRIDE */
        mw_std_hdr(&w, type);
        mw_u32(&w, (uint32_t)buffer->data[EH_STRIDE_PX]);
        return w.pos;
    default:
        return -AIMAPPER_ERROR_UNSUPPORTED;
    }
}

static int32_t e6_get_metadata(buffer_handle_t buffer, AIMapper_MetadataType metadataType,
                               void* destBuffer, size_t destBufferSize) {
    if (metadataType.name && strcmp(metadataType.name, STD_META_NAME) == 0) {
        return e6_get_standard_metadata(buffer, metadataType.value, destBuffer, destBufferSize);
    }
    return -AIMAPPER_ERROR_UNSUPPORTED;
}

static AIMapper_Error e6_set_standard_metadata(buffer_handle_t buffer, int64_t type,
                                               const void* metadata, size_t metadataSize) {
    elish618_imported_t* imp = as_imported(buffer);
    if (!imp) return AIMAPPER_ERROR_BAD_BUFFER;
    /* 跳过 Header (8 + 53 + 8 = 69 字节) 读取 int32 值 */
    const size_t hdr_len = 8 + (sizeof(STD_META_NAME) - 1) + 8;
    if (type == 17 && metadata && metadataSize >= hdr_len + 4) {
        int32_t v = 0;
        memcpy(&v, (const uint8_t*)metadata + hdr_len, 4);
        imp->nh.data[EH_DATASPACE] = v;
        return AIMAPPER_ERROR_NONE;
    }
    if (type == 18 && metadata && metadataSize >= hdr_len + 4) {
        int32_t v = 0;
        memcpy(&v, (const uint8_t*)metadata + hdr_len, 4);
        imp->nh.data[EH_BLEND_MODE] = v;
        return AIMAPPER_ERROR_NONE;
    }
    if (type >= 19 && type <= 22) {
        return AIMAPPER_ERROR_NONE;
    }
    return AIMAPPER_ERROR_UNSUPPORTED;
}

static AIMapper_Error e6_set_metadata(buffer_handle_t buffer, AIMapper_MetadataType metadataType,
                                      const void* metadata, size_t metadataSize) {
    if (metadataType.name && strcmp(metadataType.name, STD_META_NAME) == 0) {
        return e6_set_standard_metadata(buffer, metadataType.value, metadata, metadataSize);
    }
    return AIMAPPER_ERROR_UNSUPPORTED;
}

static const AIMapper_MetadataTypeDescription kSupportedMeta[] = {
    { { STD_META_NAME, 1  }, "BUFFER_ID",              true, false, false },
    { { STD_META_NAME, 2  }, "NAME",                   true, false, false },
    { { STD_META_NAME, 3  }, "WIDTH",                  true, false, false },
    { { STD_META_NAME, 4  }, "HEIGHT",                 true, false, false },
    { { STD_META_NAME, 5  }, "LAYER_COUNT",            true, false, false },
    { { STD_META_NAME, 6  }, "PIXEL_FORMAT_REQUESTED", true, false, false },
    { { STD_META_NAME, 7  }, "PIXEL_FORMAT_FOURCC",    true, false, false },
    { { STD_META_NAME, 8  }, "PIXEL_FORMAT_MODIFIER",  true, false, false },
    { { STD_META_NAME, 9  }, "USAGE",                  true, false, false },
    { { STD_META_NAME, 10 }, "ALLOCATION_SIZE",        true, false, false },
    { { STD_META_NAME, 11 }, "PROTECTED_CONTENT",      true, false, false },
    { { STD_META_NAME, 12 }, "COMPRESSION",            true, false, false },
    { { STD_META_NAME, 13 }, "INTERLACED",             true, false, false },
    { { STD_META_NAME, 14 }, "CHROMA_SITING",          true, false, false },
    { { STD_META_NAME, 15 }, "PLANE_LAYOUTS",          true, false, false },
    { { STD_META_NAME, 16 }, "CROP",                   true, false, false },
    { { STD_META_NAME, 17 }, "DATASPACE",              true, true,  false },
    { { STD_META_NAME, 18 }, "BLEND_MODE",             true, true,  false },
    { { STD_META_NAME, 19 }, "SMPTE2086",              true, true,  false },
    { { STD_META_NAME, 20 }, "CTA861_3",               true, true,  false },
    { { STD_META_NAME, 21 }, "SMPTE2094_40",           true, true,  false },
    { { STD_META_NAME, 22 }, "SMPTE2094_10",           true, true,  false },
    { { STD_META_NAME, 23 }, "STRIDE",                 true, false, false },
};

static AIMapper_Error e6_list_metadata(const AIMapper_MetadataTypeDescription** outList,
                                       size_t* outCount) {
    if (!outList || !outCount) return AIMAPPER_ERROR_BAD_VALUE;
    *outList = kSupportedMeta;
    *outCount = sizeof(kSupportedMeta) / sizeof(kSupportedMeta[0]);
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_dump_buffer(buffer_handle_t buffer,
                                     AIMapper_DumpBufferCallback cb, void* ctx) {
    (void)buffer; (void)cb; (void)ctx;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_dump_all(AIMapper_BeginDumpBufferCallback beginCb,
                                  AIMapper_DumpBufferCallback cb, void* ctx) {
    (void)beginCb; (void)cb; (void)ctx;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error e6_get_reserved_region(buffer_handle_t buffer,
                                             void** outReservedRegion, uint64_t* outReservedSize) {
    (void)buffer; (void)outReservedRegion; (void)outReservedSize;
    return AIMAPPER_ERROR_UNSUPPORTED;
}

static AIMapper gMapper = {
    .version = AIMAPPER_VERSION_5,
    .v5 = {
        .importBuffer = e6_import_buffer,
        .freeBuffer = e6_free_buffer,
        .getTransportSize = e6_get_transport_size,
        .lock = e6_lock,
        .unlock = e6_unlock,
        .flushLockedBuffer = e6_flush_locked,
        .rereadLockedBuffer = e6_reread_locked,
        .getMetadata = e6_get_metadata,
        .getStandardMetadata = e6_get_standard_metadata,
        .setMetadata = e6_set_metadata,
        .setStandardMetadata = e6_set_standard_metadata,
        .listSupportedMetadataTypes = e6_list_metadata,
        .dumpBuffer = e6_dump_buffer,
        .dumpAllBuffers = e6_dump_all,
        .getReservedRegion = e6_get_reserved_region,
    },
};

__attribute__((visibility("default")))
AIMapper_Error AIMapper_loadIMapper(AIMapper** outImplementation) {
    if (!outImplementation) return AIMAPPER_ERROR_BAD_VALUE;
    *outImplementation = &gMapper;
    return AIMAPPER_ERROR_NONE;
}
