package com.elish618.facesvc;

import android.graphics.Bitmap;
import android.graphics.PointF;
import android.media.FaceDetector;

import java.util.Arrays;

/**
 * 2D 真人脸检测、虹膜/眼心亚像素精化、双线性旋转对齐与软插值多尺度特征提取引擎。
 *
 * 针对小米平板 5 Pro 横竖屏握持场景的关键优化：
 * 1. libFFTEm.so 仅提供粗粒度双眼中点且不输出平面倾角；本引擎在左右眼局部窗口内定位瞳孔/眼眶暗谷重心，
 *    消除 ±4px 对齐抖动并恢复真实头部滚转角 (roll)。
 * 2. CS-LBP 与 HOG 采用双线性空间软分箱 + 方向软插值，配合核心五官掩码，使录入与解锁对自然转头 (±18°)
 *    和平板横屏侧边前摄斜视具有连续平滑的高相似度，同时保持 1176 维特征兼容已有模板。
 */
final class FaceBiometricEngine {
    static final int WARP_W = 96;
    static final int WARP_H = 112;
    private static final int CELL_COLS = 6;
    private static final int CELL_ROWS = 7;
    private static final int CSLBP_DIM = CELL_COLS * CELL_ROWS * 16; /* 672 */
    private static final int HOG_DIM = CELL_COLS * CELL_ROWS * 8;    /* 336 */
    private static final int INTENSITY_W = 12;
    private static final int INTENSITY_H = 14;
    private static final int INTENSITY_DIM = INTENSITY_W * INTENSITY_H; /* 168 */
    static final int FEATURE_DIM = CSLBP_DIM + HOG_DIM + INTENSITY_DIM; /* 1176 */

    static final class FrameResult {
        boolean ok;
        int hintCode;
        float confidence;
        float[] descriptor;
        byte[] previewThumb16;
    }

    private int mDetectorW;
    private int mDetectorH;
    private FaceDetector mFaceDetector;
    private final FaceDetector.Face[] mFaces = new FaceDetector.Face[3];
    private Bitmap mRgb565Bitmap;
    private int[] mPixelScratch;
    private byte[] mUprightGray;
    private final PointF mMidPoint = new PointF();

    FrameResult analyze(byte[] rawY, int srcW, int srcH, int cwDeg) {
        FrameResult res = new FrameResult();
        int upW = (cwDeg == 90 || cwDeg == 270) ? srcH : srcW;
        int upH = (cwDeg == 90 || cwDeg == 270) ? srcW : srcH;

        ensureBuffers(upW, upH);
        float globalMean = rotateToUpright(rawY, srcW, srcH, cwDeg, upW, upH);

        Arrays.fill(mFaces, null);
        int count = mFaceDetector.findFaces(mRgb565Bitmap, mFaces);
        if (count <= 0 || mFaces[0] == null) {
            if (globalMean < 16.0f) res.hintCode = FaceProtocol.ACQUIRED_TOO_DARK;
            else if (globalMean > 248.0f) res.hintCode = FaceProtocol.ACQUIRED_TOO_BRIGHT;
            else res.hintCode = FaceProtocol.ACQUIRED_NOT_FOUND;
            return res;
        }

        if (count > 1 && mFaces[1] != null
                && mFaces[1].confidence() >= 0.38f
                && mFaces[1].eyesDistance() >= 26.0f) {
            res.hintCode = FaceProtocol.ACQUIRED_MULTI_FACES;
            return res;
        }

        FaceDetector.Face face = mFaces[0];
        float conf = face.confidence();
        float rawEyeDist = face.eyesDistance();
        face.getMidPoint(mMidPoint);

        if (conf < 0.32f) {
            res.hintCode = FaceProtocol.ACQUIRED_BAD_QUALITY;
            return res;
        }

        /* 适配 11 寸平板桌面/手持舒适视距 (25cm ~ 75cm) 与横屏侧边前摄自然视角 */
        float minDim = Math.min(upW, upH);
        if (rawEyeDist < 20.0f) {
            res.hintCode = FaceProtocol.ACQUIRED_TOO_SMALL;
            return res;
        }
        if (rawEyeDist > minDim * 0.58f) {
            res.hintCode = FaceProtocol.ACQUIRED_TOO_LARGE;
            return res;
        }

        float marginX = upW * 0.07f;
        float marginTop = upH * 0.07f;
        float marginBot = upH * 0.92f;
        if (mMidPoint.x < marginX) {
            res.hintCode = FaceProtocol.ACQUIRED_OFFSET_LEFT;
            return res;
        }
        if (mMidPoint.x > upW - marginX) {
            res.hintCode = FaceProtocol.ACQUIRED_OFFSET_RIGHT;
            return res;
        }
        if (mMidPoint.y < marginTop) {
            res.hintCode = FaceProtocol.ACQUIRED_OFFSET_TOP;
            return res;
        }
        if (mMidPoint.y > marginBot) {
            res.hintCode = FaceProtocol.ACQUIRED_OFFSET_BOTTOM;
            return res;
        }

        float[] roi = measureFaceRoiQuality(mUprightGray, upW, upH, mMidPoint.x, mMidPoint.y, rawEyeDist);
        if (roi[0] < 18.0f) {
            res.hintCode = FaceProtocol.ACQUIRED_TOO_DARK;
            return res;
        }
        if (roi[0] > 246.0f) {
            res.hintCode = FaceProtocol.ACQUIRED_TOO_BRIGHT;
            return res;
        }
        if (roi[1] < 2.6f) {
            res.hintCode = FaceProtocol.ACQUIRED_BLURRY;
            return res;
        }

        /* 精化左右眼瞳孔/眼睑暗谷中心，消除检测框抖动并计算真实平面倾角 */
        float[] aligned = refineEyeAlignment(mUprightGray, upW, upH, mMidPoint.x, mMidPoint.y, rawEyeDist);
        float warped[] = warpCanonicalFace(mUprightGray, upW, upH, aligned[0], aligned[1], aligned[2], aligned[3]);
        float norm[] = normalizeIllumination(warped);

        res.ok = true;
        res.confidence = conf;
        res.descriptor = extractSoftMultiScaleDescriptor(norm);
        res.previewThumb16 = downsample16x16(warped);
        return res;
    }

    private void ensureBuffers(int upW, int upH) {
        if (mFaceDetector == null || mDetectorW != upW || mDetectorH != upH) {
            mDetectorW = upW;
            mDetectorH = upH;
            mFaceDetector = new FaceDetector(upW, upH, mFaces.length);
            mRgb565Bitmap = Bitmap.createBitmap(upW, upH, Bitmap.Config.RGB_565);
            mPixelScratch = new int[upW * upH];
            mUprightGray = new byte[upW * upH];
        }
    }

    private float rotateToUpright(byte[] srcY, int srcW, int srcH, int cwDeg, int upW, int upH) {
        byte[] dstGray = mUprightGray;
        int[] dstPix = mPixelScratch;
        long sum = 0;

        for (int y = 0; y < upH; y++) {
            int rowOff = y * upW;
            for (int x = 0; x < upW; x++) {
                int sx, sy;
                switch (cwDeg) {
                    case 90:  sx = y; sy = srcH - 1 - x; break;
                    case 180: sx = srcW - 1 - x; sy = srcH - 1 - y; break;
                    case 270: sx = srcW - 1 - y; sy = x; break;
                    default:  sx = x; sy = y; break;
                }
                int v = srcY[sy * srcW + sx] & 0xFF;
                dstGray[rowOff + x] = (byte) v;
                dstPix[rowOff + x] = 0xFF000000 | (v << 16) | (v << 8) | v;
                sum += v;
            }
        }
        mRgb565Bitmap.setPixels(dstPix, 0, upW, 0, 0, upW, upH);
        return (float) sum / (upW * upH);
    }

    private static float[] refineEyeAlignment(byte[] gray, int w, int h,
                                              float midX, float midY, float eyeDist) {
        float lx0 = midX - 0.5f * eyeDist;
        float rx0 = midX + 0.5f * eyeDist;
        float[] left = localizeEyeCore(gray, w, h, lx0, midY, eyeDist);
        float[] right = localizeEyeCore(gray, w, h, rx0, midY, eyeDist);

        float dx = right[0] - left[0];
        float dy = right[1] - left[1];
        float refinedDist = (float) Math.hypot(dx, dy);
        if (refinedDist < eyeDist * 0.72f || refinedDist > eyeDist * 1.28f) {
            return new float[]{midX, midY, eyeDist, 0.0f};
        }

        float finalMidX = 0.65f * (0.5f * (left[0] + right[0])) + 0.35f * midX;
        float finalMidY = 0.65f * (0.5f * (left[1] + right[1])) + 0.35f * midY;
        float finalDist = 0.60f * refinedDist + 0.40f * eyeDist;
        float rollRad = (float) Math.atan2(dy, dx);
        float maxRad = (float) Math.toRadians(28.0);
        if (rollRad < -maxRad) rollRad = -maxRad;
        else if (rollRad > maxRad) rollRad = maxRad;

        return new float[]{finalMidX, finalMidY, finalDist, rollRad};
    }

    private static float[] localizeEyeCore(byte[] gray, int w, int h, float cx, float cy, float eyeDist) {
        int r = Math.max(3, Math.round(eyeDist * 0.20f));
        int x0 = Math.max(2, Math.round(cx) - r);
        int x1 = Math.min(w - 3, Math.round(cx) + r);
        int y0 = Math.max(2, Math.round(cy) - r);
        int y1 = Math.min(h - 3, Math.round(cy) + r);
        if (x1 <= x0 || y1 <= y0) return new float[]{cx, cy};

        float sumI = 0f;
        int cnt = 0;
        for (int y = y0; y <= y1; y++) {
            int row = y * w;
            for (int x = x0; x <= x1; x++) {
                sumI += (gray[row + x] & 0xFF);
                cnt++;
            }
        }
        float meanI = sumI / Math.max(1, cnt);

        float wSum = 0f, wx = 0f, wy = 0f;
        for (int y = y0; y <= y1; y++) {
            int row = y * w;
            for (int x = x0; x <= x1; x++) {
                int c = gray[row + x] & 0xFF;
                int gy = Math.abs((gray[(y + 1) * w + x] & 0xFF) - (gray[(y - 1) * w + x] & 0xFF));
                float dark = Math.max(0f, meanI - c);
                float dist2 = ((x - cx) * (x - cx) + (y - cy) * (y - cy)) / (float) (r * r + 1);
                float weight = (dark + 0.35f * gy) * (float) Math.exp(-0.8f * dist2);
                if (weight > 0.1f) {
                    wSum += weight;
                    wx += weight * x;
                    wy += weight * y;
                }
            }
        }
        if (wSum < 1.0f) return new float[]{cx, cy};
        return new float[]{wx / wSum, wy / wSum};
    }

    private static float[] measureFaceRoiQuality(byte[] gray, int w, int h,
                                                 float midX, float midY, float eyeDist) {
        int x0 = Math.max(2, Math.round(midX - eyeDist * 0.85f));
        int x1 = Math.min(w - 3, Math.round(midX + eyeDist * 0.85f));
        int y0 = Math.max(2, Math.round(midY - eyeDist * 0.45f));
        int y1 = Math.min(h - 3, Math.round(midY + eyeDist * 1.15f));
        if (x1 <= x0 + 4 || y1 <= y0 + 4) return new float[]{128f, 10f};

        long sum = 0, grad = 0;
        int cnt = 0;
        for (int y = y0; y < y1; y += 2) {
            int r0 = y * w, r2 = (y + 2) * w;
            for (int x = x0; x < x1; x += 2) {
                int c = gray[r0 + x] & 0xFF;
                sum += c;
                grad += Math.abs((gray[r0 + x + 2] & 0xFF) - c) + Math.abs((gray[r2 + x] & 0xFF) - c);
                cnt++;
            }
        }
        return new float[]{(float) sum / cnt, (float) grad / cnt};
    }

    private static float[] warpCanonicalFace(byte[] gray, int w, int h,
                                             float midX, float midY, float eyeDist, float rollRad) {
        float[] out = new float[WARP_W * WARP_H];
        float scale = eyeDist / 38.0f;
        float cosA = (float) Math.cos(rollRad) * scale;
        float sinA = (float) Math.sin(rollRad) * scale;

        for (int dy = 0; dy < WARP_H; dy++) {
            float vy = dy - 38.0f;
            for (int dx = 0; dx < WARP_W; dx++) {
                float vx = dx - 48.0f;
                float sx = midX + vx * cosA - vy * sinA;
                float sy = midY + vx * sinA + vy * cosA;
                int x0 = (int) Math.floor(sx), y0 = (int) Math.floor(sy);
                float fx = sx - x0, fy = sy - y0;
                int cx0 = clamp(x0, w), cx1 = clamp(x0 + 1, w);
                int cy0 = clamp(y0, h), cy1 = clamp(y0 + 1, h);
                float top = (gray[cy0 * w + cx0] & 0xFF) * (1f - fx) + (gray[cy0 * w + cx1] & 0xFF) * fx;
                float bot = (gray[cy1 * w + cx0] & 0xFF) * (1f - fx) + (gray[cy1 * w + cx1] & 0xFF) * fx;
                out[dy * WARP_W + dx] = top + fy * (bot - top);
            }
        }
        return out;
    }

    private static float[] normalizeIllumination(float[] warped) {
        float[] means = new float[CELL_COLS * CELL_ROWS];
        float[] stds = new float[CELL_COLS * CELL_ROWS];
        for (int cy = 0; cy < CELL_ROWS; cy++) {
            for (int cx = 0; cx < CELL_COLS; cx++) {
                float s = 0f, sq = 0f;
                for (int y = 0; y < 16; y++) {
                    int off = (cy * 16 + y) * WARP_W + cx * 16;
                    for (int x = 0; x < 16; x++) {
                        float v = warped[off + x];
                        s += v;
                        sq += v * v;
                    }
                }
                float m = s / 256f;
                means[cy * CELL_COLS + cx] = m;
                stds[cy * CELL_COLS + cx] = Math.max(8.0f, (float) Math.sqrt(Math.max(0f, sq / 256f - m * m)));
            }
        }

        float[] norm = new float[WARP_W * WARP_H];
        for (int y = 0; y < WARP_H; y++) {
            float gy = ((y + 0.5f) / 16f) - 0.5f;
            int cy0 = clamp((int) Math.floor(gy), CELL_ROWS), cy1 = clamp(cy0 + 1, CELL_ROWS);
            float fy = Math.max(0f, Math.min(1f, gy - cy0));
            for (int x = 0; x < WARP_W; x++) {
                float gx = ((x + 0.5f) / 16f) - 0.5f;
                int cx0 = clamp((int) Math.floor(gx), CELL_COLS), cx1 = clamp(cx0 + 1, CELL_COLS);
                float fx = Math.max(0f, Math.min(1f, gx - cx0));
                float m = bilerp(means, CELL_COLS, cx0, cx1, cy0, cy1, fx, fy);
                float sd = bilerp(stds, CELL_COLS, cx0, cx1, cy0, cy1, fx, fy);
                float z = (warped[y * WARP_W + x] - m) / sd;
                norm[y * WARP_W + x] = Math.max(-3f, Math.min(3f, z));
            }
        }
        return norm;
    }

    private static float[] extractSoftMultiScaleDescriptor(float[] norm) {
        float[] feat = new float[FEATURE_DIM];
        final int[] dx = {2, 2, 0, -2};
        final int[] dy = {0, 2, 2, 2};

        /* 1 & 2: 双线性空间软投票 CS-LBP (672 维) + 软方向插值 HOG (336 维) */
        for (int y = 2; y < WARP_H - 2; y++) {
            float gyCell = ((y + 0.5f) / 16f) - 0.5f;
            int cy0 = clamp((int) Math.floor(gyCell), CELL_ROWS);
            int cy1 = clamp(cy0 + 1, CELL_ROWS);
            float wy1 = Math.max(0f, Math.min(1f, gyCell - cy0));
            float wy0 = 1f - wy1;
            int row = y * WARP_W;

            for (int x = 2; x < WARP_W - 2; x++) {
                float maskW = pixelFacialWeight(x, y);
                float gxCell = ((x + 0.5f) / 16f) - 0.5f;
                int cx0 = clamp((int) Math.floor(gxCell), CELL_COLS);
                int cx1 = clamp(cx0 + 1, CELL_COLS);
                float wx1 = Math.max(0f, Math.min(1f, gxCell - cx0));
                float wx0 = 1f - wx1;

                int code = 0;
                for (int k = 0; k < 4; k++) {
                    if (norm[(y + dy[k]) * WARP_W + (x + dx[k])]
                            - norm[(y - dy[k]) * WARP_W + (x - dx[k])] > 0.07f) {
                        code |= (1 << k);
                    }
                }
                addSpatialVote(feat, 0, 16, cx0, cx1, cy0, cy1, wx0, wx1, wy0, wy1, code, maskW);

                float gx = norm[row + x + 1] - norm[row + x - 1];
                float gy = norm[(y + 1) * WARP_W + x] - norm[(y - 1) * WARP_W + x];
                float mag = (float) Math.hypot(gx, gy) * maskW;
                if (mag > 1e-4f) {
                    double ang = Math.atan2(gy, gx);
                    if (ang < 0) ang += Math.PI * 2.0;
                    float fbin = (float) ((ang / (Math.PI * 2.0)) * 8.0);
                    int b0 = ((int) Math.floor(fbin)) & 7;
                    int b1 = (b0 + 1) & 7;
                    float fb = fbin - (float) Math.floor(fbin);
                    addSpatialVote(feat, CSLBP_DIM, 8, cx0, cx1, cy0, cy1, wx0, wx1, wy0, wy1, b0, mag * (1f - fb));
                    addSpatialVote(feat, CSLBP_DIM, 8, cx0, cx1, cy0, cy1, wx0, wx1, wy0, wy1, b1, mag * fb);
                }
            }
        }
        l2NormalizeSlice(feat, 0, CSLBP_DIM, 0.48f);
        l2NormalizeSlice(feat, CSLBP_DIM, HOG_DIM, 0.34f);

        /* 3: 12x14 低频五官结构模板 (168 维) */
        int intOff = CSLBP_DIM + HOG_DIM;
        for (int iy = 0; iy < INTENSITY_H; iy++) {
            for (int ix = 0; ix < INTENSITY_W; ix++) {
                float sum = 0f;
                for (int py = 0; py < 8; py++) {
                    int r = (iy * 8 + py) * WARP_W + ix * 8;
                    for (int px = 0; px < 8; px++) sum += norm[r + px];
                }
                feat[intOff + iy * INTENSITY_W + ix] = (sum / 64f) * pixelFacialWeight(ix * 8 + 4, iy * 8 + 4);
            }
        }
        l2NormalizeSlice(feat, intOff, INTENSITY_DIM, 0.22f);
        l2NormalizeSlice(feat, 0, FEATURE_DIM, 1.0f);
        return feat;
    }

    private static void addSpatialVote(float[] feat, int base, int bins,
                                       int cx0, int cx1, int cy0, int cy1,
                                       float wx0, float wx1, float wy0, float wy1,
                                       int bin, float val) {
        feat[base + (cy0 * CELL_COLS + cx0) * bins + bin] += val * wx0 * wy0;
        feat[base + (cy0 * CELL_COLS + cx1) * bins + bin] += val * wx1 * wy0;
        feat[base + (cy1 * CELL_COLS + cx0) * bins + bin] += val * wx0 * wy1;
        feat[base + (cy1 * CELL_COLS + cx1) * bins + bin] += val * wx1 * wy1;
    }

    private static float pixelFacialWeight(int x, int y) {
        float nx = (x - 48.0f) / 42.0f;
        float ny = (y - 52.0f) / 48.0f;
        float r2 = nx * nx + ny * ny;
        if (r2 > 1.05f) return 0.20f;
        if (r2 < 0.55f) return 1.35f;
        return 0.85f;
    }

    private static float bilerp(float[] g, int cols, int x0, int x1, int y0, int y1, float fx, float fy) {
        float t = g[y0 * cols + x0] * (1f - fx) + g[y0 * cols + x1] * fx;
        float b = g[y1 * cols + x0] * (1f - fx) + g[y1 * cols + x1] * fx;
        return t + fy * (b - t);
    }

    static void l2NormalizeSlice(float[] v, int off, int len, float norm) {
        double sq = 0.0;
        for (int i = 0; i < len; i++) sq += (double) v[off + i] * v[off + i];
        float inv = (sq > 1e-10) ? (float) (norm / Math.sqrt(sq)) : 0f;
        for (int i = 0; i < len; i++) v[off + i] *= inv;
    }

    static float cosineSimilarity(float[] a, float[] b) {
        if (a == null || b == null || a.length != b.length) return 0f;
        float dot = 0f;
        for (int i = 0; i < a.length; i++) dot += a[i] * b[i];
        return dot;
    }

    static float meanAbsDiff(byte[] a, byte[] b) {
        int s = 0;
        for (int i = 0; i < a.length; i++) s += Math.abs((a[i] & 0xFF) - (b[i] & 0xFF));
        return (float) s / a.length;
    }

    private static byte[] downsample16x16(float[] warped) {
        byte[] ds = new byte[256];
        for (int y = 0; y < 16; y++) {
            int sy = (y * WARP_H) / 16;
            for (int x = 0; x < 16; x++) {
                int sx = (x * WARP_W) / 16;
                ds[y * 16 + x] = (byte) Math.max(0, Math.min(255, Math.round(warped[sy * WARP_W + sx])));
            }
        }
        return ds;
    }

    private static int clamp(int i, int limit) {
        return (i < 0) ? 0 : Math.min(i, limit - 1);
    }
}
