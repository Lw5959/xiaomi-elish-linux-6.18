package com.elish618.facesvc;

import android.content.Context;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Log;
import android.view.Surface;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

/**
 * 前置 OV8856 Camera2 采集管道：支持零拷贝双流（Settings 640x480 SurfaceView + YUV_420_888 分析流）
 * 以及零 GC 复用的亮度平面提取与节流分发。
 */
final class FaceCameraPipeline {
    static final int CAM_WIDTH = 640;
    static final int CAM_HEIGHT = 480;

    interface Callback {
        void onPreviewConfigured(int seq);
        void onLumaFrame(int seq, byte[] lumaY, int width, int height);
        void onCameraError(int seq);
    }

    private final CameraManager mCameraManager;
    private final Handler mWorkerHandler;
    private final Callback mCallback;
    private final HandlerThread mCameraThread;
    private final Handler mCameraHandler;

    private String mFrontCameraId = "1";
    private int mSensorOrientation = 270;

    private CameraDevice mCameraDevice;
    private CameraCaptureSession mCaptureSession;
    private ImageReader mImageReader;

    private volatile int mActiveSeq;
    private volatile long mMinFrameIntervalMs = 80L;
    private volatile boolean mFrameBusy;
    private volatile long mLastDispatchMs;

    /* 固定复用采集缓冲，消除录入动画期间的 sticky GC 停顿 */
    private byte[] mLumaScratch = new byte[CAM_WIDTH * CAM_HEIGHT];
    private byte[] mRowScratch = new byte[CAM_WIDTH * 2];

    FaceCameraPipeline(Context context, Handler workerHandler, Callback callback) {
        mCameraManager = context.getSystemService(CameraManager.class);
        mWorkerHandler = workerHandler;
        mCallback = callback;
        mCameraThread = new HandlerThread("elish_face_cam");
        mCameraThread.start();
        mCameraHandler = new Handler(mCameraThread.getLooper());
        probeFrontCamera();
    }

    int getSensorOrientation() {
        return mSensorOrientation;
    }

    void probeFrontCamera() {
        if (mCameraManager == null) return;
        try {
            for (String id : mCameraManager.getCameraIdList()) {
                CameraCharacteristics cc = mCameraManager.getCameraCharacteristics(id);
                Integer facing = cc.get(CameraCharacteristics.LENS_FACING);
                if (facing != null && facing == CameraCharacteristics.LENS_FACING_FRONT) {
                    mFrontCameraId = id;
                    Integer orient = cc.get(CameraCharacteristics.SENSOR_ORIENTATION);
                    if (orient != null) mSensorOrientation = orient;
                    return;
                }
            }
        } catch (Throwable t) {
            Log.w(FaceProtocol.TAG, "probeFrontCamera fallback to id=1: " + t.getMessage());
        }
    }

    void start(final int seq, final Surface previewSurface, final long minIntervalMs) {
        stop();
        probeFrontCamera();
        mActiveSeq = seq;
        mMinFrameIntervalMs = minIntervalMs;
        mFrameBusy = false;
        mLastDispatchMs = 0L;

        if (mCameraManager == null) {
            mCallback.onCameraError(seq);
            return;
        }

        mImageReader = ImageReader.newInstance(CAM_WIDTH, CAM_HEIGHT, ImageFormat.YUV_420_888, 3);
        mImageReader.setOnImageAvailableListener(reader -> {
            Image img = null;
            try {
                img = reader.acquireLatestImage();
                if (img == null) return;
                long now = SystemClock.uptimeMillis();
                if (mFrameBusy || seq != mActiveSeq || (now - mLastDispatchMs) < mMinFrameIntervalMs) {
                    img.close();
                    return;
                }
                final int w = img.getWidth();
                final int h = img.getHeight();
                if (!extractLumaIntoScratch(img, w, h)) {
                    img.close();
                    return;
                }
                img.close();
                img = null;
                mFrameBusy = true;
                mLastDispatchMs = now;
                mWorkerHandler.post(() -> {
                    try {
                        mCallback.onLumaFrame(seq, mLumaScratch, w, h);
                    } finally {
                        mFrameBusy = false;
                    }
                });
            } catch (Throwable t) {
                if (img != null) {
                    try { img.close(); } catch (Throwable ignored) {}
                }
                mFrameBusy = false;
            }
        }, mCameraHandler);

        try {
            mCameraManager.openCamera(mFrontCameraId, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice camera) {
                    mWorkerHandler.post(() -> {
                        if (seq != mActiveSeq) {
                            camera.close();
                            return;
                        }
                        mCameraDevice = camera;
                        configureSession(seq, previewSurface, true);
                    });
                }

                @Override
                public void onDisconnected(CameraDevice camera) {
                    camera.close();
                    mWorkerHandler.post(() -> {
                        if (seq == mActiveSeq) mCallback.onCameraError(seq);
                    });
                }

                @Override
                public void onError(CameraDevice camera, int error) {
                    camera.close();
                    Log.e(FaceProtocol.TAG, "CameraDevice onError=" + error);
                    mWorkerHandler.post(() -> {
                        if (seq == mActiveSeq) mCallback.onCameraError(seq);
                    });
                }
            }, mCameraHandler);
        } catch (Throwable t) {
            Log.e(FaceProtocol.TAG, "openCamera(" + mFrontCameraId + ") failed", t);
            mCallback.onCameraError(seq);
        }
    }

    void stop() {
        mActiveSeq = -1;
        mFrameBusy = false;
        if (mCaptureSession != null) {
            try { mCaptureSession.stopRepeating(); } catch (Throwable ignored) {}
            try { mCaptureSession.close(); } catch (Throwable ignored) {}
            mCaptureSession = null;
        }
        if (mCameraDevice != null) {
            try { mCameraDevice.close(); } catch (Throwable ignored) {}
            mCameraDevice = null;
        }
        if (mImageReader != null) {
            try { mImageReader.close(); } catch (Throwable ignored) {}
            mImageReader = null;
        }
    }

    private void configureSession(final int seq, final Surface previewSurface, final boolean tryDual) {
        if (mCameraDevice == null || mImageReader == null) return;
        final List<Surface> outputs = new ArrayList<>(2);
        final boolean useDual = tryDual && previewSurface != null && previewSurface.isValid();
        if (useDual) {
            outputs.add(previewSurface);
        }
        outputs.add(mImageReader.getSurface());

        try {
            mCameraDevice.createCaptureSession(outputs, new CameraCaptureSession.StateCallback() {
                @Override
                public void onConfigured(CameraCaptureSession session) {
                    mWorkerHandler.post(() -> {
                        if (seq != mActiveSeq || mCameraDevice == null) {
                            try { session.close(); } catch (Throwable ignored) {}
                            return;
                        }
                        mCaptureSession = session;
                        try {
                            CaptureRequest.Builder req = mCameraDevice.createCaptureRequest(
                                    CameraDevice.TEMPLATE_PREVIEW);
                            for (Surface s : outputs) req.addTarget(s);
                            req.set(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_AUTO);
                            req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON);
                            req.set(CaptureRequest.CONTROL_AWB_MODE, CaptureRequest.CONTROL_AWB_MODE_AUTO);
                            session.setRepeatingRequest(req.build(), null, mCameraHandler);
                            mCallback.onPreviewConfigured(seq);
                        } catch (Throwable t) {
                            Log.w(FaceProtocol.TAG, "setRepeatingRequest failed (dual=" + useDual + ")", t);
                            if (useDual) configureSession(seq, previewSurface, false);
                            else mCallback.onCameraError(seq);
                        }
                    });
                }

                @Override
                public void onConfigureFailed(CameraCaptureSession session) {
                    mWorkerHandler.post(() -> {
                        if (seq != mActiveSeq) return;
                        if (useDual) configureSession(seq, previewSurface, false);
                        else mCallback.onCameraError(seq);
                    });
                }
            }, mCameraHandler);
        } catch (Throwable t) {
            if (useDual) configureSession(seq, previewSurface, false);
            else mCallback.onCameraError(seq);
        }
    }

    private boolean extractLumaIntoScratch(Image img, int w, int h) {
        Image.Plane[] planes = img.getPlanes();
        if (planes == null || planes.length == 0) return false;
        if (mLumaScratch.length < w * h) {
            mLumaScratch = new byte[w * h];
        }
        Image.Plane yPlane = planes[0];
        ByteBuffer buf = yPlane.getBuffer();
        int rowStride = yPlane.getRowStride();
        int pixStride = yPlane.getPixelStride();

        if (pixStride == 1 && rowStride == w) {
            buf.rewind();
            buf.get(mLumaScratch, 0, w * h);
            return true;
        }
        if (mRowScratch.length < rowStride) {
            mRowScratch = new byte[rowStride];
        }
        for (int y = 0; y < h; y++) {
            buf.position(y * rowStride);
            int n = Math.min(rowStride, buf.remaining());
            buf.get(mRowScratch, 0, n);
            int dstOff = y * w;
            if (pixStride == 1) {
                System.arraycopy(mRowScratch, 0, mLumaScratch, dstOff, w);
            } else {
                for (int x = 0; x < w; x++) {
                    mLumaScratch[dstOff + x] = mRowScratch[x * pixStride];
                }
            }
        }
        return true;
    }
}
